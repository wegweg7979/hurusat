#include "satengine.h"

#include <QByteArray>
#include <QProcessEnvironment>

#include <cmath>
#include <cstring>

#include "hurusat_dsp.h"
#include "hurusat_shared.h"

namespace {

constexpr int kFs = 48000;
constexpr int kBlock = 1024;
constexpr int kCh = 2;

struct Pink {
    float b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;

    float next(float white)
    {
        b0 = 0.99886f * b0 + white * 0.0555179f;
        b1 = 0.99332f * b1 + white * 0.0750759f;
        b2 = 0.96900f * b2 + white * 0.1538520f;
        b3 = 0.86650f * b3 + white * 0.3104856f;
        b4 = 0.55000f * b4 + white * 0.5329522f;
        b5 = -0.7616f * b5 - white * 0.0168980f;
        float out = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362f) * 0.11f;
        b6 = white * 0.115926f;
        return out;
    }
};

float rms_db(const float *mono, int frames)
{
    double e = 0.0;
    for (int i = 0; i < frames; ++i) e += (double)mono[i] * mono[i];
    e /= (double)frames;
    return (float)(10.0 * log10(e + 1e-20));
}

}  // namespace

SatEngine::SatEngine(QObject *parent) : QThread(parent) {}

SatEngine::~SatEngine() { stopEngine(); }

void SatEngine::stopEngine()
{
    m_stop = true;
    if (isRunning()) {
        wait(2000);
        if (isRunning()) terminate();
    }
}

void SatEngine::run()
{
    m_stop = false;
    char path[512];
    HsShared *sh = nullptr;
    if (hs_shared_default_path(path, sizeof(path)) == 0)
        sh = hs_shared_open(path, 1);

    HsState st;
    hs_init(&st, kFs, kCh);
    HsPreset cur;
    hs_preset_default(&cur);
    unsigned lastSeq = 0;
    if (sh && hs_shared_initialised(sh)) {
        if (hs_shared_read_params(sh, &cur)) {
            hs_apply(&st, &cur);
            lastSeq = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
        }
    }

    const bool useFile = !m_source.isEmpty();

    // Source: ffmpeg decode pipe (looped) or generated pink noise.
    QProcess dec;
    if (useFile) {
        dec.start(QStringLiteral("ffmpeg"),
                  QStringList{QStringLiteral("-v"), QStringLiteral("error"),
                              QStringLiteral("-nostdin"), QStringLiteral("-stream_loop"),
                              QStringLiteral("-1"), QStringLiteral("-i"), m_source,
                              QStringLiteral("-f"), QStringLiteral("f32le"),
                              QStringLiteral("-acodec"), QStringLiteral("pcm_f32le"),
                              QStringLiteral("-ac"), QStringLiteral("2"),
                              QStringLiteral("-ar"), QString::number(kFs), QStringLiteral("-")});
        if (!dec.waitForStarted(3000)) {
            if (sh) hs_shared_close(sh);
            return;
        }
    }

    // Output: paplay raw, or discarded in "null" test mode.
    const QString playerEnv = QProcessEnvironment::systemEnvironment().value(
        QStringLiteral("HURUSAT_PLAYER"));
    const bool nullOut = playerEnv == QLatin1String("null");
    QProcess play;
    if (!nullOut) {
        QString prog = QStringLiteral("paplay");
        QStringList args{QStringLiteral("--raw"), QStringLiteral("--format=float32le"),
                         QStringLiteral("--rate=%1").arg(kFs),
                         QStringLiteral("--channels=2"),
                         QStringLiteral("--latency-msec=80"),
                         QStringLiteral("--stream-name=hurusat-gui"),
                         QStringLiteral("-")};
        if (!playerEnv.isEmpty()) { /* test hook: a custom writer, no arguments */
            prog = playerEnv;
            args.clear();
        }
        play.start(prog, args);
        play.waitForStarted(3000);
    }

    HsSpec specIn, specOut;
    hs_spec_init(&specIn, kFs);
    hs_spec_init(&specOut, kFs);
    float inBins[HS_BINS], outBins[HS_BINS];
    for (int b = 0; b < HS_BINS; ++b) { inBins[b] = -120.0f; outBins[b] = -120.0f; }

    float block[kBlock * kCh];
    float inMono[kBlock], outMono[kBlock];
    float lvlIn = -120.0f, lvlOut = -120.0f;
    unsigned long long totalFrames = 0;
    Pink pink[2];
    unsigned rng = 0x1234567u;
    QByteArray pending;
    int blockPos = 0;

    auto readBlockFromDecoder = [&]() -> bool {
        blockPos = 0;
        while (blockPos < kBlock) {
            const int needBytes = (kBlock - blockPos) * kCh * (int)sizeof(float);
            if (pending.size() < needBytes) {
                QByteArray chunk = dec.read((qint64)needBytes);
                if (chunk.isEmpty()) {
                    if (dec.state() == QProcess::NotRunning && pending.isEmpty())
                        return false;
                    if (!dec.waitForReadyRead(1000) && dec.state() == QProcess::NotRunning)
                        return false;
                    chunk = dec.read((qint64)needBytes);
                    if (chunk.isEmpty()) continue;
                }
                pending.append(chunk);
            }
            const int take = (kBlock - blockPos) * kCh * (int)sizeof(float);
            std::memcpy(reinterpret_cast<float *>(block) + blockPos * kCh,
                        pending.constData(), (size_t)take);
            pending.remove(0, take);
            blockPos = kBlock;
        }
        return true;
    };

    while (!m_stop) {
        // ---- params from the shared file ----
        if (sh) {
            unsigned s = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
            if (s != lastSeq && hs_shared_read_params(sh, &cur)) {
                hs_apply(&st, &cur);
                lastSeq = s;
            }
        }

        // ---- source block ----
        if (useFile) {
            if (!readBlockFromDecoder()) break;
        } else {
            for (int i = 0; i < kBlock * kCh; ++i) {
                rng = rng * 1664525u + 1013904223u;
                float white = ((rng >> 8) * (1.0f / 16777216.0f)) * 2.0f - 1.0f;
                block[i] = pink[i & 1].next(white) * 0.45f;
            }
        }
        for (int i = 0; i < kBlock; ++i) inMono[i] = 0.5f * (block[2 * i] + block[2 * i + 1]);
        lvlIn = rms_db(inMono, kBlock);

        // ---- process ----
        hs_process(&st, block, kBlock);
        for (int i = 0; i < kBlock; ++i) outMono[i] = 0.5f * (block[2 * i] + block[2 * i + 1]);
        lvlOut = rms_db(outMono, kBlock);
        totalFrames += (unsigned long long)kBlock;

        hs_spec_push(&specIn, inMono, kBlock, inBins);
        hs_spec_push(&specOut, outMono, kBlock, outBins);

        // ---- publish spectrum/levels ----
        if (sh) {
            unsigned ps = __atomic_load_n(&sh->pseq, __ATOMIC_RELAXED);
            __atomic_store_n(&sh->pseq, ps + 1, __ATOMIC_RELEASE);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            sh->running = 1;
            sh->frames = totalFrames;
            sh->in_level_db = lvlIn;
            sh->out_level_db = lvlOut;
            for (int b = 0; b < HS_BINS; ++b) {
                sh->in_bins_db[b] = inBins[b];
                sh->out_bins_db[b] = outBins[b];
            }
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            __atomic_store_n(&sh->pseq, ps + 2, __ATOMIC_RELEASE);
        }

        // ---- output (blocking write paces the loop) ----
        if (!nullOut) {
            if (play.state() != QProcess::Running) break;
            play.write(reinterpret_cast<const char *>(block), (qint64)kBlock * kCh * 4);
            play.waitForBytesWritten(200);
        }
    }

    if (useFile) {
        dec.kill();
        dec.waitForFinished(500);
    }
    if (!nullOut) {
        play.closeWriteChannel();
        if (!play.waitForFinished(500)) play.kill();
    }
    if (sh) {
        unsigned ps = __atomic_load_n(&sh->pseq, __ATOMIC_RELAXED);
        __atomic_store_n(&sh->pseq, ps + 1, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        sh->running = 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        __atomic_store_n(&sh->pseq, ps + 2, __ATOMIC_RELEASE);
        hs_shared_close(sh);
    }
}
