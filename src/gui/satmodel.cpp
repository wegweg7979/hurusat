#include "satmodel.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>
#include <QTextStream>

#include <cmath>
#include <cstring>

#include "satengine.h"

namespace {

QVariantMap bandToMap(const HsPreset &p, int b)
{
    const HsBandParam &bp = p.band[b];
    float lo = b == 0 ? 20.0f : p.cross_hz[b - 1];
    float hi = b == p.bands - 1 ? 20000.0f : p.cross_hz[b];
    QVariantMap m;
    m.insert(QStringLiteral("index"), b);
    m.insert(QStringLiteral("style"), bp.style);
    m.insert(QStringLiteral("styleName"), QString::fromLatin1(hs_style_name(bp.style)));
    m.insert(QStringLiteral("drive"), (double)bp.drive_db);
    m.insert(QStringLiteral("mix"), (double)bp.mix);
    m.insert(QStringLiteral("bass"), (double)bp.bass_db);
    m.insert(QStringLiteral("mid"), (double)bp.mid_db);
    m.insert(QStringLiteral("treble"), (double)bp.treble_db);
    m.insert(QStringLiteral("presence"), (double)bp.pres_db);
    m.insert(QStringLiteral("level"), (double)bp.level_db);
    m.insert(QStringLiteral("feedback"), (double)bp.feedback);
    m.insert(QStringLiteral("fb_freq"), (double)bp.fb_freq_hz);
    m.insert(QStringLiteral("dyn"), (double)bp.dyn);
    m.insert(QStringLiteral("dyn_thresh"), (double)bp.dyn_thresh_db);
    m.insert(QStringLiteral("dyn_att"), (double)bp.dyn_attack_ms);
    m.insert(QStringLiteral("dyn_rel"), (double)bp.dyn_release_ms);
    m.insert(QStringLiteral("lfo"), (double)bp.lfo);
    m.insert(QStringLiteral("ef"), (double)bp.ef);
    m.insert(QStringLiteral("lfo_mix"), (double)bp.lfo_mix);
    m.insert(QStringLiteral("ef_mix"), (double)bp.ef_mix);
    m.insert(QStringLiteral("lo"), (double)lo);
    m.insert(QStringLiteral("hi"), (double)hi);
    return m;
}

}  // namespace

SatModel::SatModel(QObject *parent) : QObject(parent)
{
    hs_preset_default(&m_p);

    char path[512];
    if (hs_shared_default_path(path, sizeof(path)) == 0) {
        m_sharedPath = QString::fromLocal8Bit(path);
        m_sh = hs_shared_open(path, 1);
        if (m_sh) hs_shared_write_params(m_sh, &m_p);
    }

    m_engine = new SatEngine(this);
    m_poll.setInterval(33);
    connect(&m_poll, &QTimer::timeout, this, &SatModel::poll);
    m_poll.start();

    // Start from the repo's "warm" preset when it is next to the model.
    if (hs_preset_path("warm", path, sizeof(path)) == 0) {
        HsPreset p;
        char err[128];
        if (hs_preset_parse_file(path, &p, err, sizeof(err)) == 0) {
            m_p = p;
            m_loadedPreset = QStringLiteral("warm");
        } else {
            hs_preset_default(&m_p);
        }
    }
    m_selected = 0;
    writeShared();

    // PipeWire chain state: poll `hurusat-ctl status` so the chain button matches
    // whether the chain is installed (the ctl script owns that state).
    m_chainPoll.setInterval(3000);
    connect(&m_chainPoll, &QTimer::timeout, this, &SatModel::refreshChain);
    m_chainPoll.start();
    QTimer::singleShot(0, this, &SatModel::refreshChain);
    refreshDevices();
}

SatModel::~SatModel()
{
    for (QProcess **slot : { &m_ctlProc, &m_devProc }) {
        QProcess *proc = *slot;
        if (!proc) continue;
        *slot = nullptr;
        proc->disconnect(this);
        proc->kill();
        proc->waitForFinished(500);
        delete proc;
    }
    if (m_engine) m_engine->stopEngine();
    if (m_sh) hs_shared_close(m_sh);
}

void SatModel::setStatus(const QString &s)
{
    if (m_status == s) return;
    m_status = s;
    emit statusChanged();
}

void SatModel::setSelected(int index)
{
    if (index < 0) index = 0;
    if (index >= m_p.bands) index = m_p.bands - 1;
    if (index == m_selected) return;
    m_selected = index;
    emit selectedChanged();
}

QVariantMap SatModel::selectedBand() const
{
    if (m_selected < 0 || m_selected >= m_p.bands) return {};
    return bandToMap(m_p, m_selected);
}

QVariantList SatModel::bands() const
{
    QVariantList out;
    for (int b = 0; b < m_p.bands; ++b) out.append(bandToMap(m_p, b));
    return out;
}

QVariantList SatModel::cross() const
{
    QVariantList out;
    for (int i = 0; i < HS_MAX_SPLITS; ++i) out.append((double)m_p.cross_hz[i]);
    return out;
}

QStringList SatModel::styleNames() const
{
    QStringList out;
    for (int i = 0; i < HS_STYLE_COUNT; ++i)
        out << QString::fromLatin1(hs_style_name(i));
    return out;
}

QString SatModel::descriptor(int style) const
{
    return QString::fromLatin1(hs_style_desc(style));
}

QString SatModel::presetsDir(bool create) const
{
    QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.config");
    const QString dir = base + QStringLiteral("/hurusat/presets");
    if (create) QDir().mkpath(dir);
    return dir;
}

QStringList SatModel::presets() const
{
    QStringList out;
    const QStringList dirs = {
        QStringLiteral(HURUSAT_SOURCE_DIR "/presets"),
        presetsDir(false),
    };
    for (const QString &d : dirs) {
        const QFileInfoList files = QDir(d).entryInfoList(QStringList{QStringLiteral("*.sat")}, QDir::Files);
        for (const QFileInfo &fi : files) {
            if (!out.contains(fi.completeBaseName())) out << fi.completeBaseName();
        }
    }
    out.sort();
    return out;
}

QString SatModel::sourceLabel() const
{
    if (m_source.isEmpty()) return QStringLiteral("test noise");
    return QFileInfo(m_source).fileName();
}

QString SatModel::sourceFile() const { return m_source; }

void SatModel::snap()
{
    if (!m_editing) m_editBase = m_p;
}

void SatModel::writeShared()
{
    if (m_sh) hs_shared_write_params(m_sh, &m_p);
}

void SatModel::commit(bool history)
{
    if (history && !m_editing) {
        m_undo.push_back(m_editBase);
        m_redo.clear();
        emit historyChanged();
    }
    hs_preset_clamp(&m_p);
    if (m_selected >= m_p.bands) m_selected = m_p.bands - 1;
    if (m_selected < 0) m_selected = 0;
    writeShared();
    emit paramsChanged();
    emit selectedChanged();
}

void SatModel::setRawPreset(const HsPreset &p, const QString &name)
{
    m_undo.clear();
    m_redo.clear();
    m_p = p;
    hs_preset_clamp(&m_p);
    m_loadedPreset = name;
    m_selected = 0;
    writeShared();
    emit paramsChanged();
    emit selectedChanged();
    emit historyChanged();
}

void SatModel::beginEdit()
{
    if (m_editing) return;
    m_editing = true;
    m_editBase = m_p;
}

void SatModel::endEdit()
{
    if (!m_editing) return;
    m_editing = false;
    if (std::memcmp(&m_editBase, &m_p, sizeof(HsPreset)) != 0) {
        m_undo.push_back(m_editBase);
        m_redo.clear();
        emit historyChanged();
    }
}

void SatModel::undo()
{
    if (m_undo.empty()) return;
    m_redo.push_back(m_p);
    m_p = m_undo.back();
    m_undo.pop_back();
    hs_preset_clamp(&m_p);
    if (m_selected >= m_p.bands) m_selected = m_p.bands - 1;
    writeShared();
    emit paramsChanged();
    emit selectedChanged();
    emit historyChanged();
}

void SatModel::redo()
{
    if (m_redo.empty()) return;
    m_undo.push_back(m_p);
    m_p = m_redo.back();
    m_redo.pop_back();
    hs_preset_clamp(&m_p);
    if (m_selected >= m_p.bands) m_selected = m_p.bands - 1;
    writeShared();
    emit paramsChanged();
    emit selectedChanged();
    emit historyChanged();
}

void SatModel::addBand()
{
    if (m_p.bands >= HS_MAX_BANDS) return;
    snap();
    const int n = m_p.bands;
    m_p.band[n] = m_p.band[n - 1]; /* new band copies the last one */
    if (n == 1) {
        m_p.cross_hz[0] = 600.0f;
    } else {
        /* place the new split an octave above the previous one (inside range) */
        float f = m_p.cross_hz[n - 2] * 2.5f;
        if (f > 12000.0f) f = m_p.cross_hz[n - 2] + (12000.0f - m_p.cross_hz[n - 2]) * 0.5f;
        m_p.cross_hz[n - 1] = f;
    }
    m_p.bands = n + 1;
    m_selected = n;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::removeBand(int index)
{
    if (m_p.bands <= 1 || index < 0 || index >= m_p.bands) return;
    snap();
    for (int b = index; b < m_p.bands - 1; ++b) m_p.band[b] = m_p.band[b + 1];
    for (int s = index; s < HS_MAX_SPLITS - 1; ++s) m_p.cross_hz[s] = m_p.cross_hz[s + 1];
    m_p.bands--;
    if (m_selected >= m_p.bands) m_selected = m_p.bands - 1;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setBandValue(int index, const QString &key, double value)
{
    if (index < 0 || index >= m_p.bands) return;
    snap();
    HsBandParam &bp = m_p.band[index];
    if (key == QLatin1String("drive")) bp.drive_db = (float)value;
    else if (key == QLatin1String("mix")) bp.mix = (float)value;
    else if (key == QLatin1String("bass")) bp.bass_db = (float)value;
    else if (key == QLatin1String("mid")) bp.mid_db = (float)value;
    else if (key == QLatin1String("treble")) bp.treble_db = (float)value;
    else if (key == QLatin1String("presence")) bp.pres_db = (float)value;
    else if (key == QLatin1String("level")) bp.level_db = (float)value;
    else if (key == QLatin1String("feedback")) bp.feedback = (float)value;
    else if (key == QLatin1String("fb_freq")) bp.fb_freq_hz = (float)value;
    else if (key == QLatin1String("dyn")) bp.dyn = (float)value;
    else if (key == QLatin1String("dyn_thresh")) bp.dyn_thresh_db = (float)value;
    else if (key == QLatin1String("dyn_att")) bp.dyn_attack_ms = (float)value;
    else if (key == QLatin1String("dyn_rel")) bp.dyn_release_ms = (float)value;
    else if (key == QLatin1String("lfo")) bp.lfo = (float)value;
    else if (key == QLatin1String("ef")) bp.ef = (float)value;
    else if (key == QLatin1String("lfo_mix")) bp.lfo_mix = (float)value;
    else if (key == QLatin1String("ef_mix")) bp.ef_mix = (float)value;
    else return;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setStyle(int index, int style)
{
    if (index < 0 || index >= m_p.bands) return;
    if (style < 0 || style >= HS_STYLE_COUNT) return;
    snap();
    m_p.band[index].style = style;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setCross(int index, double hz)
{
    if (index < 0 || index >= m_p.bands - 1) return;
    snap();
    float lo = index == 0 ? 20.0f : m_p.cross_hz[index - 1] * 1.05f;
    float hi = index == m_p.bands - 2 ? 20000.0f : m_p.cross_hz[index + 1] / 1.05f;
    float f = (float)hz;
    if (f < lo) f = lo;
    if (f > hi) f = hi;
    m_p.cross_hz[index] = f;
    m_loadedPreset.clear();
    commit(!m_editing);
}

void SatModel::toggleSolo(int index)
{
    snap();
    m_p.solo = (m_p.solo == index) ? -1 : index;
    commit(true);
}

void SatModel::setOversample(int os)
{
    snap();
    m_p.oversample = os;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setOutput(double db)
{
    snap();
    m_p.output_db = (float)db;
    m_loadedPreset.clear();
    commit(true);
}

/* ---- modulation globals (the window's MOD panel) -------------------------
 * Same snap/commit pattern as the other controls: the clamp in commit()
 * applies the ranges (lfo_rate 0.05..20 Hz, ef attack 0.5..100 ms, release
 * 1..2000 ms, shape sine..square). Out-of-range values are dropped here
 * rather than clamped, so a bad call never writes a different preset. */

void SatModel::setLfoRate(double hz)
{
    if (!std::isfinite(hz) || (float)hz == m_p.lfo_rate) return;
    snap();
    m_p.lfo_rate = (float)hz;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setLfoShape(int shape)
{
    if (shape < HS_LFO_SINE || shape > HS_LFO_SQUARE) return;
    if (m_p.lfo_shape == shape) return;
    snap();
    m_p.lfo_shape = shape;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setEfAttackMs(double ms)
{
    if (!std::isfinite(ms) || (float)ms == m_p.ef_attack_ms) return;
    snap();
    m_p.ef_attack_ms = (float)ms;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::setEfReleaseMs(double ms)
{
    if (!std::isfinite(ms) || (float)ms == m_p.ef_release_ms) return;
    snap();
    m_p.ef_release_ms = (float)ms;
    m_loadedPreset.clear();
    commit(true);
}

void SatModel::loadPreset(const QString &name)
{
    char path[600];
    HsPreset p;
    char err[256] = "";
    if (hs_preset_path(name.toLocal8Bit().constData(), path, sizeof(path)) != 0) {
        setStatus(QStringLiteral("preset '%1' not found").arg(name));
        return;
    }
    if (hs_preset_parse_file(path, &p, err, sizeof(err)) != 0) {
        setStatus(QString::fromLocal8Bit(err));
        return;
    }
    snap();
    m_p = p;
    m_loadedPreset = name;
    m_selected = 0;
    commit(true);
    setStatus(QStringLiteral("loaded preset '%1'").arg(name));
}

void SatModel::savePreset(const QString &name)
{
    QString clean = name.trimmed();
    if (clean.isEmpty()) return;
    clean.replace(QLatin1Char('/'), QLatin1Char('_'));
    const QString path = presetsDir(true) + QLatin1Char('/') + clean + QStringLiteral(".sat");
    if (hs_preset_save_file(path.toLocal8Bit().constData(), &m_p) == 0) {
        m_loadedPreset = clean;
        emit paramsChanged();
        emit presetsChanged();
        setStatus(QStringLiteral("saved %1").arg(path));
    } else {
        setStatus(QStringLiteral("could not write %1").arg(path));
    }
}

void SatModel::reloadPresets() { emit presetsChanged(); }

void SatModel::play()
{
    if (m_playing) return;
    if (m_chainOn) {
        setStatus(QStringLiteral("chain is on: audio already runs through hurusat.sink — turn the chain off to use the standalone preview"));
        return;
    }
    m_engine->stopEngine();
    m_engine->setSourceFile(m_source);
    m_playing = true;
    m_engine->start();
    emit playingChanged();
    setStatus(m_source.isEmpty() ? QStringLiteral("playing test noise")
                                 : QStringLiteral("playing %1").arg(sourceLabel()));
}

void SatModel::stop()
{
    if (!m_playing) return;
    m_engine->stopEngine();
    m_playing = false;
    emit playingChanged();
    setStatus(QStringLiteral("stopped"));
}

void SatModel::togglePlay()
{
    if (m_playing) stop();
    else play();
}

void SatModel::setSourceFile(const QString &pathIn)
{
    QString path = pathIn;
    if (path.startsWith(QStringLiteral("file://")))
        path = QUrl(path).toLocalFile();
    if (path == m_source) return;
    m_source = path;
    emit sourceChanged();
    if (m_playing) {
        stop();
        play();
    }
}

void SatModel::demoSeed()
{
    // A 3-band "crunch" look for --shot without an audio device.
    HsPreset p;
    char err[128];
    char path[600];
    hs_preset_default(&p);
    if (hs_preset_path("crunch", path, sizeof(path)) == 0 &&
        hs_preset_parse_file(path, &p, err, sizeof(err)) == 0) {
        m_p = p;
        m_loadedPreset = QStringLiteral("crunch");
    }
    hs_preset_clamp(&m_p);
    m_selected = 1;
    m_demo = true;
    // Drop any host device query the constructor already started: the pickers
    // are part of the window, and an offscreen demo render must not depend on
    // this machine's session (nor let a late host list overwrite the seed).
    if (m_devProc) {
        m_devProc->disconnect(this);
        m_devProc->kill();
        m_devProc->deleteLater();
        m_devProc = nullptr;
    }
    makeDemoSpectrum();
    writeShared();
    emit paramsChanged();
    emit selectedChanged();
    seedDemoDevices();
}

void SatModel::makeDemoSpectrum()
{
    m_specIn.clear();
    m_specOut.clear();
    for (int b = 0; b < HS_BINS; ++b) {
        const double f = hs_bin_freq(b);
        const double in = -18.0 - 6.0 * log10(f / 100.0) * (f > 100 ? 1 : 0.2)
                        - 3.0 * sin(b * 0.7);
        const double outv = in + 6.0 * exp(-pow(log10(f / 1200.0), 2.0) / 0.3) - 1.0;
        m_specIn.append(in);
        m_specOut.append(outv);
    }
    m_levelIn = -16.0;
    m_levelOut = -15.2;
    m_running = true;
    emit spectrumChanged();
}

void SatModel::refreshChain()
{
    if (m_demo) return;  // a demo render must not query the host session
    if (m_ctlProc || m_chainBusy) return;
    // Stage 1: rack membership, so the pickers can lock while this saturator
    // is a hururack slot. rc 0 with a slot number = racked; anything else
    // (label absent, hururack not installed) = standalone. The status read
    // below then follows the matching ctl, exactly as the toggles do.
    m_chainStage = 1;
    QProcess *probe = new QProcess(this);
    m_ctlProc = probe;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    probe->setProcessEnvironment(env);
    connect(probe, &QProcess::errorOccurred, this, [this, probe](QProcess::ProcessError) {
        if (m_ctlProc != probe) { probe->deleteLater(); return; }
        m_ctlProc = nullptr;
        const bool was = m_racked;
        m_racked = false;
        m_rackSlot = -1;
        m_chainStage = 0;
        if (was) emit chainChanged();
        refreshChainStatus();
    });
    connect(probe, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, probe](int rc, QProcess::ExitStatus status) {
        if (m_ctlProc != probe) { probe->deleteLater(); return; }
        m_ctlProc = nullptr;
        bool racked = false;
        int slot = -1;
        if (status == QProcess::NormalExit && rc == 0) {
            bool ok = false;
            const int v = QString::fromLocal8Bit(probe->readAllStandardOutput()).trimmed().toInt(&ok);
            if (ok && v >= 0) { racked = true; slot = v; }
        }
        probe->deleteLater();
        if (racked != m_racked || slot != m_rackSlot) {
            m_racked = racked;
            m_rackSlot = slot;
            emit chainChanged();
        }
        m_chainStage = 0;
        refreshChainStatus();
    });
    probe->start(QStringLiteral("hururack"),
                 QStringList{QStringLiteral("--slot-of"), QStringLiteral("hurusat_sat")});
}

void SatModel::refreshChainStatus()
{
    if (m_demo) return;  // a demo render must not query the host session
    if (m_ctlProc || m_chainBusy) return;
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    p->setProcessEnvironment(env);
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError) {
        if (m_ctlProc == p) m_ctlProc = nullptr;
        if (m_chainOn) { m_chainOn = false; emit chainChanged(); }
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p](int, QProcess::ExitStatus) {
        bool on = false;
        bool byp = false;
        QString inp;
        QString tgt;
        const QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
        for (const QString &line : out.split(QLatin1Char('\n'))) {
            if (line.startsWith(QLatin1String("conf:")) &&
                !line.contains(QLatin1String("(none)")))
                on = true;
            if (line.startsWith(QLatin1String("bypassed:")))
                byp = line.contains(QLatin1String("yes"));
            if (line.startsWith(QLatin1String("input:")))
                inp = line.mid(6).trimmed();
            if (line.startsWith(QLatin1String("target:")))
                tgt = line.mid(7).trimmed();
        }
        if (m_ctlProc != p) { p->deleteLater(); return; } /* superseded by a toggle */
        m_ctlProc = nullptr;
        if (m_chainOn != on) { m_chainOn = on; emit chainChanged(); }
        if (m_chainBypassed != byp) { m_chainBypassed = byp; emit chainChanged(); }
        bool devChanged = false;
        if (!inp.isEmpty() && inp != QStringLiteral("(unset)") && m_inputRaw != inp) { m_inputRaw = inp; devChanged = true; }
        if (m_outputRaw != tgt) { m_outputRaw = tgt; devChanged = true; }
        if (devChanged) emit devicesChanged();

        p->deleteLater();
    });
    // While racked the rack chain owns the state, so read it from
    // hururack-ctl; otherwise our own ctl, as before.
    p->start(m_racked ? QStringLiteral("hururack-ctl") : QStringLiteral("hurusat-ctl"),
             QStringList{QStringLiteral("status")});
}

void SatModel::toggleChain()
{
    if (m_chainBusy) return;
    m_chainBusy = true;
    emit chainChanged();
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    // While racked this button drives the rack chain (hururack-ctl), as
    // the sibling windows do; standalone it drives our own chain.
    const QString prog = m_racked ? QStringLiteral("hururack-ctl") : QStringLiteral("hurusat-ctl");
    const QString action = m_chainOn ? QStringLiteral("off") : QStringLiteral("on");
    setStatus(action == QLatin1String("on")
                  ? QStringLiteral("enabling the hurusat chain — PipeWire restarts, audio drops ~2 s…")
                  : QStringLiteral("disabling the hurusat chain — PipeWire restarts, audio drops ~2 s…"));
    connect(p, &QProcess::errorOccurred, this, [this, p, prog](QProcess::ProcessError) {
        if (m_ctlProc == p) m_ctlProc = nullptr;
        m_chainBusy = false;
        emit chainChanged();
        setStatus(QStringLiteral("%1 is not available (install it with 'make install')").arg(prog));
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, action, prog](int rc, QProcess::ExitStatus) {
        QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
        const QString err = QString::fromLocal8Bit(p->readAllStandardError()).trimmed();
        const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const QString last = lines.isEmpty() ? QString() : lines.last().trimmed();
        if (m_ctlProc == p) m_ctlProc = nullptr;
        m_chainBusy = false;
        m_chainOn = (rc == 0);
        if (action == QLatin1String("off") && rc == 0) m_chainOn = false;
        emit chainChanged();
        if (rc != 0)
            setStatus(err.isEmpty() ? QStringLiteral("%1 %2 failed (rc %3)").arg(prog, action).arg(rc)
                                    : err);
        else
            setStatus(last.isEmpty() ? QStringLiteral("chain %1").arg(action) : last);
        p->deleteLater();
        QTimer::singleShot(1200, this, &SatModel::refreshChain);
    });
    p->start(prog, QStringList{action});
}


// Generic ctl action (bypass/use/input/output): same async pattern and
// status reporting as toggleChain, with the action's arguments appended.
void SatModel::runCtlAction(const QString &action, const QStringList &args, const QString &busyText)
{
    if (m_chainBusy) return;
    const QString prog = m_racked ? QStringLiteral("hururack-ctl") : QStringLiteral("hurusat-ctl");
    m_chainBusy = true;
    emit chainChanged();
    setStatus(busyText);
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError) {
        if (m_ctlProc == p) m_ctlProc = nullptr;
        m_chainBusy = false;
        emit chainChanged();
        setStatus(QStringLiteral("%1 is not available (install it with 'make install')").arg(p->program()));
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, action](int rc, QProcess::ExitStatus) {
        const QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
        const QString err = QString::fromLocal8Bit(p->readAllStandardError()).trimmed();
        const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const QString last = lines.isEmpty() ? QString() : lines.last().trimmed();
        if (m_ctlProc != p) { p->deleteLater(); return; }
        m_ctlProc = nullptr;
        m_chainBusy = false;
        if (rc == 0 && action == QLatin1String("bypass")) m_chainBypassed = true;
        else if (rc == 0 && action == QLatin1String("use")) m_chainBypassed = false;
        emit chainChanged();
        if (rc != 0)
            setStatus(err.isEmpty() ? QStringLiteral("%1 %2 failed (rc %3)").arg(p->program(), action).arg(rc)
                                    : err);
        else
            setStatus(last.isEmpty() ? QStringLiteral("chain %1").arg(action) : last);
        p->deleteLater();
        QTimer::singleShot(1200, this, &SatModel::refreshChain);
    });
    p->start(prog, QStringList{action} + args);
}

// True chain bypass (routing/mute, never a restart). Distinct from any
// DSP-level bypass the plugin itself may have.
void SatModel::toggleChainBypass()
{
    if (m_chainBusy || !m_chainOn) return;
    if (m_chainBypassed)
        runCtlAction(QStringLiteral("use"), {},
                     QStringLiteral("routing audio back through the chain…"));
    else
        runCtlAction(QStringLiteral("bypass"), {},
                     QStringLiteral("bypassing the chain — audio goes straight to hardware, no restart…"));
}

// Input/output selection (like huruamp's pickers). Selections are applied
// optimistically; the status poll corrects them if the ctl command failed.
// Applying one restarts PipeWire — the busy text says so.
void SatModel::setInputIndex(int index)
{
    // Only a running apply blocks a selection: the 3 s status poll also owns
    // m_ctlProc, and gating on it dropped every click that landed on a poll
    // (the ComboBox had already moved, so the choice silently reverted).
    // runCtlAction takes m_ctlProc over; the poll's own handler then bails.
    if (m_chainBusy) return;
    if (index < 0 || index >= m_inputRaws.size()) return;
    const QString raw = m_inputRaws.value(index);
    if (raw == m_inputRaw) return;
    m_inputRaw = raw;
    emit devicesChanged();
    runCtlAction(QStringLiteral("input"), QStringList{raw},
                 QStringLiteral("switching chain input — PipeWire restarts, audio drops ~2 s…"));
}

void SatModel::setOutputIndex(int index)
{
    if (m_chainBusy) return;
    if (index < 0 || index >= m_outputRaws.size()) return;
    const QString raw = m_outputRaws.value(index);
    if (raw == m_outputRaw) return;
    m_outputRaw = raw;
    emit devicesChanged();
    runCtlAction(QStringLiteral("output"), QStringList{raw},
                 QStringLiteral("switching chain output — PipeWire restarts, audio drops ~2 s…"));
}

void SatModel::refreshDevices()
{
    if (m_devProc) return;
    if (m_demo) {  // a demo render must not depend on this machine's session
        seedDemoDevices();
        return;
    }
    startDeviceFetch(true);
}

void SatModel::startDeviceFetch(bool sources)
{
    const QString prog = QStringLiteral("hurusat-ctl");
    QProcess *p = new QProcess(this);
    m_devProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p, sources](QProcess::ProcessError) {
        if (m_devProc == p) m_devProc = nullptr;
        p->deleteLater();
        if (sources) {
            startDeviceFetch(false);
        } else {
            setStatus(QStringLiteral("no device list — hurusat-ctl sources/sinks failed"));
        }
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, sources](int rc, QProcess::ExitStatus) {
        if (m_devProc != p) { p->deleteLater(); return; }
        m_devProc = nullptr;
        if (rc == 0)
            parseDevices(sources, QString::fromLocal8Bit(p->readAllStandardOutput()));
        p->deleteLater();
        if (sources) startDeviceFetch(false);
    });
    p->start(prog, QStringList{sources ? QStringLiteral("sources") : QStringLiteral("sinks")});
}

// The ctl's sources/sinks output is "name<TAB>description" per line.
void SatModel::parseDevices(bool sources, const QString &out)
{
    QStringList raws;
    QStringList labels;
    if (sources) {
        raws << QStringLiteral("system");
        labels << QStringLiteral("System audio (hurusat.sink)");
    }
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QStringList parts = line.split(QLatin1Char('\t'));
        if (parts.isEmpty()) continue;
        const QString name = parts.value(0).trimmed();
        if (name.isEmpty()) continue;
        const QString desc = parts.value(1).trimmed();
        raws << name;
        labels << (desc.isEmpty() ? name : desc);
    }
    // A device that is no longer in the listing (unplugged mic, sink renamed)
    // stays in the list, marked, instead of falling back to entry 0 —
    // otherwise the picker claims "System audio" while the chain is still
    // tapping the missing device.
    if (sources) {
        if (!m_inputRaw.isEmpty() && !raws.contains(m_inputRaw)) {
            raws << m_inputRaw;
            labels << m_inputRaw + QStringLiteral(" (not present)");
        }
        m_inputRaws = raws;
        m_inputLabels = labels;
    } else {
        if (!m_outputRaw.isEmpty() && !raws.contains(m_outputRaw)) {
            raws << m_outputRaw;
            labels << m_outputRaw + QStringLiteral(" (not present)");
        }
        m_outputRaws = raws;
        m_outputLabels = labels;
    }
    emit devicesChanged();
}

// Placeholder in/out entries for --demo: the pickers are part of the window,
// so an offscreen render should show them filled without asking the host's
// PipeWire session for anything.
void SatModel::seedDemoDevices()
{
    m_inputRaws = { QStringLiteral("system"),
                    QStringLiteral("alsa_input.pci-0000_00_1f.3.analog-stereo"),
                    QStringLiteral("alsa_output.pci-0000_00_1f.3.analog-stereo.monitor") };
    m_inputLabels = { QStringLiteral("system (system audio)"),
                      QStringLiteral("Built-in Microphone"),
                      QStringLiteral("Monitor of Built-in Speakers") };
    m_outputRaws = { QStringLiteral("alsa_output.pci-0000_00_1f.3.analog-stereo") };
    m_outputLabels = { QStringLiteral("Built-in Speakers") };
    m_inputRaw = QStringLiteral("system");
    m_outputRaw = m_outputRaws.value(0);
    emit devicesChanged();
}

void SatModel::poll()
{
    if (!m_sh || m_demo) return;
    unsigned p1 = __atomic_load_n(&m_sh->pseq, __ATOMIC_ACQUIRE);
    if (p1 == m_lastPseq) return;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    const int running = m_sh->running;
    const unsigned long long frames = m_sh->frames;
    const float li = m_sh->in_level_db, lo = m_sh->out_level_db;
    float ib[HS_BINS], ob[HS_BINS];
    std::memcpy(ib, m_sh->in_bins_db, sizeof(ib));
    std::memcpy(ob, m_sh->out_bins_db, sizeof(ob));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    unsigned p2 = __atomic_load_n(&m_sh->pseq, __ATOMIC_ACQUIRE);
    if (p1 != p2) return;
    m_lastPseq = p1;

    const bool changedRunning = (m_running != (running != 0));
    m_running = running != 0;
    m_lastFrames = frames;
    if (!m_running) {
        if (m_levelIn > -119.0f || m_levelOut > -119.0f || !m_specIn.isEmpty()) {
            m_levelIn = m_levelOut = -120.0f;
            m_specIn.clear();
            m_specOut.clear();
            emit spectrumChanged();
        }
        return;
    }
    m_levelIn = li;
    m_levelOut = lo;
    m_specIn.clear();
    m_specOut.clear();
    for (int b = 0; b < HS_BINS; ++b) {
        m_specIn.append((double)ib[b]);
        m_specOut.append((double)ob[b]);
    }
    Q_UNUSED(changedRunning);
    emit spectrumChanged();
}
