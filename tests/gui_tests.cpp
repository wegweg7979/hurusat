// Model tests: bands, undo, presets, the shared-file handoff, and the audio
// engine running against a null output (HURUSAT_PLAYER=null).
#include <QtTest>

#include <QProcess>
#include <QTemporaryDir>
#include <QFileInfo>

#include <QtGlobal>

#include "hurusat_shared.h"
#include "satmodel.h"

class GuiTests : public QObject
{
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void bandsAndSelect();
    void clamping();
    void undoRedo();
    void editGrouping();
    void presetRoundTrip();
    void modControls();
    void sharedRoundTrip();
    void engineTestSource();
    void engineFileSource();
    void chainToggleDryRun();
    void rackedLocksRouting();

private:
    QTemporaryDir *m_tmp = nullptr;
};

void GuiTests::init()
{
    m_tmp = new QTemporaryDir;
    qputenv("XDG_CONFIG_HOME", (m_tmp->path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", m_tmp->path().toUtf8());
    qunsetenv("HURUSAT_SHARED");
    qputenv("HURUSAT_PLAYER", "null");
}

void GuiTests::cleanup()
{
    qunsetenv("HURUSAT_PLAYER");
    delete m_tmp;
    m_tmp = nullptr;
}

static HsPreset threeBands()
{
    HsPreset p;
    hs_preset_default(&p);
    p.bands = 3;
    p.cross_hz[0] = 300.0f;
    p.cross_hz[1] = 2000.0f;
    p.band[0].style = HS_TUBE_CLEAN;
    p.band[1].style = HS_AMP_US;
    p.band[2].style = HS_TAPE_WARM;
    return p;
}

void GuiTests::bandsAndSelect()
{
    SatModel sat;
    sat.setRawPreset(threeBands());
    QCOMPARE(sat.bandCount(), 3);
    QCOMPARE(sat.selected(), 0);
    sat.setSelected(2);
    QCOMPARE(sat.selected(), 2);
    QCOMPARE(sat.selectedBand().value("styleName").toString(), QStringLiteral("tape_warm"));
    // region bounds follow the crossovers
    QVERIFY(qAbs(sat.selectedBand().value("lo").toDouble() - 2000.0) < 0.5);
    QVERIFY(qAbs(sat.selectedBand().value("hi").toDouble() - 20000.0) < 0.5);

    sat.addBand();
    QCOMPARE(sat.bandCount(), 4);
    QCOMPARE(sat.selected(), 3);
    for (int i = 0; i < 4; ++i) sat.addBand();
    QCOMPARE(sat.bandCount(), HS_MAX_BANDS);
    sat.addBand();
    QCOMPARE(sat.bandCount(), HS_MAX_BANDS);

    sat.removeBand(0);
    QCOMPARE(sat.bandCount(), HS_MAX_BANDS - 1);
    sat.removeBand(0);
    sat.removeBand(0);
    sat.removeBand(0);
    sat.removeBand(0);
    QCOMPARE(sat.bandCount(), 1);
    sat.removeBand(0);
    QCOMPARE(sat.bandCount(), 1);
}

void GuiTests::clamping()
{
    SatModel sat;
    sat.setRawPreset(threeBands());
    sat.setBandValue(0, "drive", 99.0);
    QCOMPARE(sat.rawPreset().band[0].drive_db, 36.0f);
    sat.setBandValue(0, "mix", -3.0);
    QCOMPARE(sat.rawPreset().band[0].mix, 0.0f);
    sat.setBandValue(0, "bass", 40.0);
    QCOMPARE(sat.rawPreset().band[0].bass_db, 15.0f);
    // feedback + dynamics keys and their clamps
    sat.setBandValue(0, "feedback", 1.5);
    QCOMPARE(sat.rawPreset().band[0].feedback, 0.95f);
    sat.setBandValue(0, "feedback", -0.2);
    QCOMPARE(sat.rawPreset().band[0].feedback, 0.0f);
    sat.setBandValue(0, "fb_freq", 90000.0);
    QCOMPARE(sat.rawPreset().band[0].fb_freq_hz, 8000.0f);
    sat.setBandValue(0, "dyn", 3.0);
    QCOMPARE(sat.rawPreset().band[0].dyn, 1.0f);
    sat.setBandValue(0, "dyn", -3.0);
    QCOMPARE(sat.rawPreset().band[0].dyn, -1.0f);
    sat.setBandValue(0, "dyn_thresh", -99.0);
    QCOMPARE(sat.rawPreset().band[0].dyn_thresh_db, -60.0f);
    sat.setBandValue(0, "dyn_att", 0.01);
    QCOMPARE(sat.rawPreset().band[0].dyn_attack_ms, 0.5f);
    sat.setBandValue(0, "dyn_rel", 99999.0);
    QCOMPARE(sat.rawPreset().band[0].dyn_release_ms, 2000.0f);
    // lfo amount key and its clamp
    sat.setBandValue(0, "lfo", 5.0);
    QCOMPARE(sat.rawPreset().band[0].lfo, 1.0f);
    sat.setBandValue(0, "lfo", -5.0);
    QCOMPARE(sat.rawPreset().band[0].lfo, -1.0f);
    QCOMPARE(sat.selectedBand().value("lfo").toDouble(), -1.0);
    sat.setBandValue(0, "lfo", 0.4);
    QVERIFY(qAbs(sat.selectedBand().value("lfo").toDouble() - 0.4) < 1e-6);
    // ef amount key and its clamp (model only; no GUI control)
    sat.setBandValue(0, "ef", 5.0);
    QCOMPARE(sat.rawPreset().band[0].ef, 1.0f);
    sat.setBandValue(0, "ef", -5.0);
    QCOMPARE(sat.rawPreset().band[0].ef, -1.0f);
    QCOMPARE(sat.selectedBand().value("ef").toDouble(), -1.0);
    sat.setBandValue(0, "ef", 0.3);
    QVERIFY(qAbs(sat.selectedBand().value("ef").toDouble() - 0.3) < 1e-6);
    // lfo_mix / ef_mix keys and their clamps (model only; no GUI control)
    sat.setBandValue(0, "lfo_mix", 5.0);
    QCOMPARE(sat.rawPreset().band[0].lfo_mix, 1.0f);
    sat.setBandValue(0, "lfo_mix", -5.0);
    QCOMPARE(sat.rawPreset().band[0].lfo_mix, -1.0f);
    QCOMPARE(sat.selectedBand().value("lfo_mix").toDouble(), -1.0);
    sat.setBandValue(0, "lfo_mix", 0.4);
    QVERIFY(qAbs(sat.selectedBand().value("lfo_mix").toDouble() - 0.4) < 1e-6);
    sat.setBandValue(0, "ef_mix", 5.0);
    QCOMPARE(sat.rawPreset().band[0].ef_mix, 1.0f);
    sat.setBandValue(0, "ef_mix", -5.0);
    QCOMPARE(sat.rawPreset().band[0].ef_mix, -1.0f);
    QCOMPARE(sat.selectedBand().value("ef_mix").toDouble(), -1.0);
    sat.setBandValue(0, "ef_mix", 0.3);
    QVERIFY(qAbs(sat.selectedBand().value("ef_mix").toDouble() - 0.3) < 1e-6);
    QCOMPARE(sat.selectedBand().value("dyn").toDouble(), -1.0);
    sat.setBandValue(0, "dyn", 0.4);
    sat.setBandValue(0, "feedback", 0.5);
    QVERIFY(qAbs(sat.selectedBand().value("dyn").toDouble() - 0.4) < 1e-6);
    QVERIFY(qAbs(sat.selectedBand().value("feedback").toDouble() - 0.5) < 1e-6);
    sat.setStyle(1, HS_DESTROY);
    QCOMPARE(sat.rawPreset().band[1].style, (int)HS_DESTROY);
    sat.setOversample(7);
    QVERIFY(sat.oversample() == 1 || sat.oversample() == 2 || sat.oversample() == 4 ||
            sat.oversample() == 8);
    sat.setOutput(99.0);
    QCOMPARE(sat.outputDb(), 18.0);
    // crossovers stay ordered: split 0 cannot pass split 1
    sat.setCross(0, 5000.0);
    QVERIFY(sat.rawPreset().cross_hz[0] < sat.rawPreset().cross_hz[1]);
    // solo toggles
    sat.toggleSolo(1);
    QCOMPARE(sat.solo(), 1);
    sat.toggleSolo(1);
    QCOMPARE(sat.solo(), -1);
    // an invalid slope in a raw preset clamps to the 24 dB/oct default
    HsPreset badSlope = threeBands();
    badSlope.slope = 7;
    sat.setRawPreset(badSlope);
    QCOMPARE(sat.rawPreset().slope, 24);
    // an invalid stereo mode in a raw preset clamps to lr
    HsPreset badStereo = threeBands();
    badStereo.stereo = 7;
    sat.setRawPreset(badStereo);
    QCOMPARE(sat.rawPreset().stereo, HS_STEREO_LR);
    // anything but on in a raw preset clamps linear_phase to off
    HsPreset badLin = threeBands();
    badLin.linear_phase = 7;
    sat.setRawPreset(badLin);
    QCOMPARE(sat.rawPreset().linear_phase, HS_LINEAR_PHASE_OFF);
    badLin.linear_phase = HS_LINEAR_PHASE_ON;
    sat.setRawPreset(badLin);
    QCOMPARE(sat.rawPreset().linear_phase, HS_LINEAR_PHASE_ON);
    // an invalid lfo shape/rate in a raw preset clamps to sine / range
    HsPreset badLfo = threeBands();
    badLfo.lfo_shape = 7;
    badLfo.lfo_rate = 100.0f;
    sat.setRawPreset(badLfo);
    QCOMPARE(sat.rawPreset().lfo_shape, HS_LFO_SINE);
    QCOMPARE(sat.rawPreset().lfo_rate, 20.0f);
    badLfo.lfo_rate = 0.0f;
    sat.setRawPreset(badLfo);
    QCOMPARE(sat.rawPreset().lfo_rate, 0.05f);
    // invalid ef times in a raw preset clamp to the 0.5..100 / 1..2000 ranges
    HsPreset badEf = threeBands();
    badEf.ef_attack_ms = 999.0f;
    badEf.ef_release_ms = 0.0f;
    sat.setRawPreset(badEf);
    QCOMPARE(sat.rawPreset().ef_attack_ms, 100.0f);
    QCOMPARE(sat.rawPreset().ef_release_ms, 1.0f);
}

void GuiTests::undoRedo()
{
    SatModel sat;
    sat.setRawPreset(threeBands());
    sat.setBandValue(0, "drive", 20.0);
    QVERIFY(sat.canUndo());
    sat.undo();
    QVERIFY(qAbs(sat.rawPreset().band[0].drive_db - 6.0f) < 0.01f);
    QVERIFY(sat.canRedo());
    sat.redo();
    QVERIFY(qAbs(sat.rawPreset().band[0].drive_db - 20.0f) < 0.01f);
    sat.addBand();
    QCOMPARE(sat.bandCount(), 4);
    sat.undo();
    QCOMPARE(sat.bandCount(), 3);
}

void GuiTests::editGrouping()
{
    SatModel sat;
    sat.setRawPreset(threeBands());
    sat.beginEdit();
    sat.setBandValue(0, "drive", 10.0);
    sat.setBandValue(0, "drive", 14.0);
    sat.setCross(0, 500.0);
    sat.endEdit();
    QCOMPARE(sat.rawPreset().band[0].drive_db, 14.0f);
    sat.undo();
    QVERIFY(qAbs(sat.rawPreset().band[0].drive_db - 6.0f) < 0.01f);
    QVERIFY(qAbs(sat.rawPreset().cross_hz[0] - 300.0f) < 0.5f);
}

void GuiTests::presetRoundTrip()
{
    SatModel sat;
    HsPreset p = threeBands();
    p.band[1].drive_db = 22.0f;
    p.band[1].bass_db = -4.5f;
    p.oversample = 8;
    p.slope = 48;
    p.stereo = HS_STEREO_MS;
    p.linear_phase = HS_LINEAR_PHASE_ON;
    p.lfo_rate = 2.5f;
    p.lfo_shape = HS_LFO_TRI;
    p.band[0].lfo = -0.25f;
    p.band[1].lfo = 0.75f;
    p.ef_attack_ms = 33.0f;
    p.ef_release_ms = 444.0f;
    p.band[0].ef = -0.5f;
    p.band[1].ef = 0.25f;
    p.band[0].lfo_mix = 0.65f;
    p.band[1].lfo_mix = -0.45f;
    p.band[0].ef_mix = -0.35f;
    p.band[1].ef_mix = 0.55f;
    p.output_db = -2.0f;
    sat.setRawPreset(p);
    sat.savePreset("t1");
    QVERIFY(sat.presets().contains("t1"));
    sat.setRawPreset([] { HsPreset d; hs_preset_default(&d); return d; }());
    QCOMPARE(sat.bandCount(), 1);
    sat.loadPreset("t1");
    QCOMPARE(sat.bandCount(), 3);
    QCOMPARE(sat.oversample(), 8);
    QCOMPARE(sat.rawPreset().slope, 48);
    QCOMPARE(sat.rawPreset().stereo, HS_STEREO_MS);
    QCOMPARE(sat.rawPreset().linear_phase, HS_LINEAR_PHASE_ON);
    QVERIFY(qAbs(sat.rawPreset().lfo_rate - 2.5f) < 0.01f);
    QCOMPARE(sat.rawPreset().lfo_shape, HS_LFO_TRI);
    QVERIFY(qAbs(sat.rawPreset().band[0].lfo + 0.25f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().band[1].lfo - 0.75f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().ef_attack_ms - 33.0f) < 0.01f);
    QVERIFY(qAbs(sat.rawPreset().ef_release_ms - 444.0f) < 0.01f);
    QVERIFY(qAbs(sat.rawPreset().band[0].ef + 0.5f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().band[1].ef - 0.25f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().band[0].lfo_mix - 0.65f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().band[1].lfo_mix + 0.45f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().band[0].ef_mix + 0.35f) < 0.005f);
    QVERIFY(qAbs(sat.rawPreset().band[1].ef_mix - 0.55f) < 0.005f);
    QCOMPARE(sat.rawPreset().band[1].style, (int)HS_AMP_US);
    QVERIFY(qAbs(sat.rawPreset().band[1].drive_db - 22.0f) < 0.05f);
    QVERIFY(qAbs(sat.rawPreset().band[1].bass_db + 4.5f) < 0.05f);
    QVERIFY(qAbs(sat.rawPreset().output_db + 2.0f) < 0.05f);
}

void GuiTests::modControls()
{
    SatModel sat;
    sat.setRawPreset(threeBands());
    // defaults after the three-band fixture (hs_preset_default values)
    QVERIFY(qAbs(sat.lfoRate() - 1.0) < 0.001);
    QCOMPARE(sat.lfoShape(), HS_LFO_SINE);
    QVERIFY(qAbs(sat.efAttackMs() - 10.0) < 0.001);
    QVERIFY(qAbs(sat.efReleaseMs() - 150.0) < 0.001);

    // per-band matrix amounts through setBandValue on band 1, clamps applied
    sat.setBandValue(1, "lfo", 0.4);
    sat.setBandValue(1, "ef", -0.3);
    sat.setBandValue(1, "lfo_mix", 5.0);
    sat.setBandValue(1, "ef_mix", -5.0);
    QVERIFY(qAbs(sat.rawPreset().band[1].lfo - 0.4f) < 0.001f);
    QVERIFY(qAbs(sat.rawPreset().band[1].ef + 0.3f) < 0.001f);
    QCOMPARE(sat.rawPreset().band[1].lfo_mix, 1.0f);
    QCOMPARE(sat.rawPreset().band[1].ef_mix, -1.0f);
    // the selected-band map carries them (band 1 selected below)
    sat.setSelected(1);
    QVERIFY(qAbs(sat.selectedBand().value("lfo").toDouble() - 0.4) < 0.001);
    QVERIFY(qAbs(sat.selectedBand().value("ef_mix").toDouble() + 1.0) < 0.001);
    // band 0 untouched
    QVERIFY(qAbs(sat.rawPreset().band[0].lfo) < 0.001f);

    // globals: set + clamp (finite out-of-range clamps; invalid shape ignored)
    sat.setLfoRate(2.75);
    QVERIFY(qAbs(sat.lfoRate() - 2.75) < 0.001);
    sat.setLfoRate(99.0);
    QVERIFY(qAbs(sat.lfoRate() - 20.0) < 0.001);
    sat.setLfoShape(HS_LFO_SQUARE);
    QCOMPARE(sat.lfoShape(), HS_LFO_SQUARE);
    sat.setLfoShape(7);
    QCOMPARE(sat.lfoShape(), HS_LFO_SQUARE);  // invalid ignored, not clamped
    sat.setEfAttackMs(25.0);
    QVERIFY(qAbs(sat.efAttackMs() - 25.0) < 0.001);
    sat.setEfAttackMs(0.01);
    QVERIFY(qAbs(sat.efAttackMs() - 0.5) < 0.001);
    sat.setEfReleaseMs(99999.0);
    QVERIFY(qAbs(sat.efReleaseMs() - 2000.0) < 0.001);
    sat.setLfoRate(qQNaN());
    QVERIFY(qAbs(sat.lfoRate() - 20.0) < 0.001);  // NaN ignored

    // undoable: each setter is its own step (grouped edits collapse)
    sat.undo();
    QVERIFY(qAbs(sat.lfoRate() - 20.0) < 0.001);
    sat.undo();
    QVERIFY(qAbs(sat.efAttackMs() - 25.0) < 0.001);
    sat.beginEdit();
    sat.setLfoRate(3.0);
    sat.setEfReleaseMs(300.0);
    sat.endEdit();
    QVERIFY(qAbs(sat.lfoRate() - 3.0) < 0.001);
    sat.undo();
    QVERIFY(qAbs(sat.lfoRate() - 20.0) < 0.001);
    QVERIFY(qAbs(sat.efReleaseMs() - 150.0) < 0.001);  // pre-edit value: 99999 clamped to 2000 was undone earlier
    sat.redo();
    QVERIFY(qAbs(sat.lfoRate() - 3.0) < 0.001);

    // shared file carries the globals and the band-1 amounts
    HsShared *sh = sat.shared();
    QVERIFY(sh);
    HsPreset got;
    QVERIFY(hs_shared_read_params(sh, &got));
    QVERIFY(qAbs(got.lfo_rate - 3.0f) < 0.001f);
    QCOMPARE(got.lfo_shape, HS_LFO_SQUARE);
    QVERIFY(qAbs(got.ef_attack_ms - 25.0f) < 0.001f);
    QVERIFY(qAbs(got.ef_release_ms - 300.0f) < 0.001f);
    QVERIFY(qAbs(got.band[1].lfo - 0.4f) < 0.001f);
    QVERIFY(qAbs(got.band[1].ef_mix + 1.0f) < 0.001f);
}

void GuiTests::sharedRoundTrip()
{
    SatModel sat;
    HsPreset p = threeBands();
    p.band[2].style = HS_FOLDBACK;
    p.band[2].mix = 0.4f;
    p.oversample = 4;
    p.slope = 12;
    p.stereo = HS_STEREO_MS;
    p.linear_phase = HS_LINEAR_PHASE_ON;
    p.lfo_rate = 3.25f;
    p.lfo_shape = HS_LFO_SQUARE;
    p.band[2].lfo = -0.6f;
    p.ef_attack_ms = 7.5f;
    p.ef_release_ms = 250.0f;
    p.band[2].ef = 0.6f;
    p.band[2].lfo_mix = -0.7f;
    p.band[2].ef_mix = 0.45f;
    sat.setRawPreset(p);
    sat.setBandValue(0, "drive", 13.0);
    HsShared *sh = sat.shared();
    QVERIFY(sh);
    HsPreset got;
    QVERIFY(hs_shared_read_params(sh, &got));
    QCOMPARE(got.bands, 3);
    QCOMPARE(got.band[2].style, (int)HS_FOLDBACK);
    QVERIFY(qAbs(got.band[2].mix - 0.4f) < 0.001f);
    QCOMPARE(got.oversample, 4);
    QCOMPARE(got.slope, 12);
    QCOMPARE(got.stereo, HS_STEREO_MS);
    QCOMPARE(got.linear_phase, HS_LINEAR_PHASE_ON);
    QVERIFY(qAbs(got.lfo_rate - 3.25f) < 0.001f);
    QCOMPARE(got.lfo_shape, HS_LFO_SQUARE);
    QVERIFY(qAbs(got.band[2].lfo + 0.6f) < 0.001f);
    QVERIFY(qAbs(got.ef_attack_ms - 7.5f) < 0.001f);
    QVERIFY(qAbs(got.ef_release_ms - 250.0f) < 0.001f);
    QVERIFY(qAbs(got.band[2].ef - 0.6f) < 0.001f);
    QVERIFY(qAbs(got.band[2].lfo_mix + 0.7f) < 0.001f);
    QVERIFY(qAbs(got.band[2].ef_mix - 0.45f) < 0.001f);
    QVERIFY(qAbs(got.band[0].drive_db - 13.0f) < 0.01f);
    QVERIFY(qAbs(got.cross_hz[0] - 300.0f) < 1.0f);
}

void GuiTests::engineTestSource()
{
    SatModel sat;
    sat.setRawPreset(threeBands());
    sat.play();
    QVERIFY(sat.playing());
    QTRY_VERIFY_WITH_TIMEOUT(sat.engineRunning(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(sat.spectrumOut().size() == HS_BINS, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(sat.levelIn() > -90.0, 3000);
    QVERIFY(sat.levelOut() > -90.0);
    // the engine reads params live: change drive and it must keep running
    sat.setBandValue(1, "drive", 24.0);
    QTest::qWait(150);
    QVERIFY(sat.engineRunning());
    sat.stop();
    QVERIFY(!sat.playing());
    QTRY_VERIFY_WITH_TIMEOUT(!sat.engineRunning(), 3000);
}

void GuiTests::engineFileSource()
{
    // make a 1 s wav with ffmpeg, then play it through the engine
    const QString raw = m_tmp->path() + "/in.raw";
    const QString wav = m_tmp->path() + "/in.wav";
    QFile f(raw);
    QVERIFY(f.open(QIODevice::WriteOnly));
    for (int i = 0; i < 48000; ++i) {
        const float v = 0.2f * sinf(2.0f * 3.14159265f * 1000.0f * i / 48000.0f);
        f.write(reinterpret_cast<const char *>(&v), sizeof(v));
        f.write(reinterpret_cast<const char *>(&v), sizeof(v));
    }
    f.close();
    QCOMPARE(QProcess::execute("ffmpeg", {"-v", "error", "-y", "-f", "f32le", "-ar", "48000",
                                          "-ac", "2", "-i", raw, "-c:a", "pcm_s16le", wav}), 0);

    SatModel sat;
    sat.setRawPreset(threeBands());
    sat.setSourceFile(wav);
    QCOMPARE(sat.sourceLabel(), QStringLiteral("in.wav"));
    sat.play();
    QTRY_VERIFY_WITH_TIMEOUT(sat.engineRunning(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(sat.levelIn() > -40.0, 4000);
    QVERIFY(sat.levelOut() > -40.0);
    sat.stop();
    QTRY_VERIFY_WITH_TIMEOUT(!sat.engineRunning(), 3000);
}

void GuiTests::chainToggleDryRun()
{
    // A fake hurusat-ctl on PATH: the model's on/off/status path is exercised
    // without touching the real PipeWire session.
    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = m_tmp->path() + "/bin";
    QVERIFY(QDir().mkpath(bin));
    const QString ctl = bin + "/hurusat-ctl";
    QFile s(ctl);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write("#!/bin/sh\n"
            "conf=\"$XDG_CONFIG_HOME/pipewire/pipewire.conf.d/90-hurusat-sink.conf\"\n"
            "case \"$1\" in\n"
            "  status) byp=no; [ -f \"$(dirname \"$conf\")/bypassed.marker\" ] && byp=yes; inp=system; [ -f \"$(dirname \"$conf\")/input.marker\" ] && inp=$(cat \"$(dirname \"$conf\")/input.marker\"); if [ -f \"$conf\" ]; then echo \"conf:     $conf\"; else echo \"conf:     (none)\"; fi; echo \"target:   dryrun.sink\"; echo \"input:    $inp\"; echo \"bypassed: $byp\" ;;\n"
            "  on) mkdir -p \"$(dirname \"$conf\")\"; rm -f \"$(dirname \"$conf\")/bypassed.marker\"; echo x > \"$conf\"; echo \"hurusat chain enabled\" ;;\n"
            "  off) rm -f \"$conf\" \"$(dirname \"$conf\")/bypassed.marker\"; echo \"removed hurusat config\" ;;\n"
            "  bypass) mkdir -p \"$(dirname \"$conf\")\"; touch \"$(dirname \"$conf\")/bypassed.marker\"; echo \"bypassed: all streams go straight to hardware\" ;;\n"
            "  use) rm -f \"$(dirname \"$conf\")/bypassed.marker\"; echo \"default sink -> hurusat\" ;;\n"
            "  sources) if [ -n \"${SRC_LIST:-}\" ] && [ -f \"$SRC_LIST\" ]; then cat \"$SRC_LIST\"; else printf 'alsa_input.pci.hw-mic\\tBuilt-in Microphone\\n'; fi ;;\n"
            "  sinks) printf 'dryrun.sink\\tDry-run Sink\\n' ;;\n"
            "  input) mkdir -p \"$(dirname \"$conf\")\"; printf '%s' \"$2\" > \"$(dirname \"$conf\")/input.marker\"; echo \"input -> $2 (chain restarting)\" ;;\n"
            "  output) echo \"output -> $2 (chain restarting)\" ;;\n"
            "esac\n");
    s.close();
    s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("PATH", (bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    SatModel sat;
    QTRY_VERIFY_WITH_TIMEOUT(!sat.chainOn(), 2000);
    QVERIFY(!sat.chainBusy());

    sat.toggleChain();
    QTRY_VERIFY_WITH_TIMEOUT(sat.chainOn() && !sat.chainBusy(), 3000);
    // the standalone preview engine must refuse to start while the chain is on
    sat.play();
    QVERIFY(!sat.playing());
    QVERIFY(sat.status().contains(QStringLiteral("chain is on")));

    // true chain bypass toggle (routing only, no restart path)
    sat.toggleChainBypass();
    QTRY_VERIFY_WITH_TIMEOUT(sat.chainBypassed() && sat.chainOn() && !sat.chainBusy(), 3000);
    QVERIFY(sat.status().contains(QStringLiteral("bypassed: all streams")));
    sat.toggleChainBypass();
    QTRY_VERIFY_WITH_TIMEOUT(!sat.chainBypassed() && !sat.chainBusy(), 3000);

    // device pickers: labels via `hurusat-ctl sources|sinks`, selection via
    // input/output; the picker index comes from the raw node name, because
    // two devices can share a description.
    QTRY_VERIFY_WITH_TIMEOUT(sat.inputLabels().size() >= 2 && sat.outputLabels().size() >= 1, 3000);
    QCOMPARE(sat.input(), QStringLiteral("System audio (hurusat.sink)"));
    QCOMPARE(sat.inputIndex(), 0);  // the ComboBox binds on this, not on the label
    QCOMPARE(sat.inputRaw(), QStringLiteral("system"));
    QTRY_VERIFY_WITH_TIMEOUT(sat.outputIndex() == 0, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(sat.output(), QStringLiteral("Dry-run Sink"), 3000);
    sat.setInputIndex(1);
    QCOMPARE(sat.input(), QStringLiteral("Built-in Microphone"));
    QCOMPARE(sat.inputIndex(), 1);
    QCOMPARE(sat.inputRaw(), QStringLiteral("alsa_input.pci.hw-mic"));
    QTRY_VERIFY_WITH_TIMEOUT(!sat.chainBusy(), 3000);
    QVERIFY(sat.status().contains(QStringLiteral("input -> alsa_input.pci.hw-mic")));
    // A selection that drops out of the listing must show as "(not present)"
    // instead of silently reverting to entry 0.
    const QString listFile = m_tmp->path() + "/sources.list";
    QFile lf(listFile);
    QVERIFY(lf.open(QIODevice::WriteOnly));
    lf.write("alsa_output.pci.hw-speakers.monitor\tMonitor of Built-in Speakers\n");
    lf.close();
    qputenv("SRC_LIST", listFile.toUtf8());
    sat.refreshDevices();
    QTRY_VERIFY_WITH_TIMEOUT(
        sat.inputLabels().contains(QStringLiteral("alsa_input.pci.hw-mic (not present)")), 3000);
    QCOMPARE(sat.inputIndex(),
             sat.inputLabels().indexOf(QStringLiteral("alsa_input.pci.hw-mic (not present)")));
    qunsetenv("SRC_LIST");
    sat.refreshDevices();
    QTRY_VERIFY_WITH_TIMEOUT(sat.inputLabels().size() >= 2, 3000);
    sat.setInputIndex(0);
    QTRY_VERIFY_WITH_TIMEOUT(!sat.chainBusy(), 3000);
    QCOMPARE(sat.inputRaw(), QStringLiteral("system"));

    sat.toggleChain();
    QTRY_VERIFY_WITH_TIMEOUT(!sat.chainOn() && !sat.chainBusy(), 3000);

    qputenv("PATH", oldPath);
}

// While hurusat_sat is a hururack slot the rack owns routing: the model
// must report racked (slot 0 from the stub `hururack`), so Main.qml disables
// the pickers and the ctl refuses input/output/retarget (ctl-check covers
// the refusal). A stub exiting 1 must leave the model exactly as today.
void GuiTests::rackedLocksRouting()
{
    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = m_tmp->path() + "/bin";
    QVERIFY(QDir().mkpath(bin));
    auto writeStub = [&bin](const QString &name, const QString &body) {
        QFile f(bin + "/" + name);
        QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(name));
        f.write(body.toLatin1());
        f.close();
        QVERIFY(QFile::setPermissions(bin + "/" + name,
                                      QFileInfo(bin + "/" + name).permissions()
                                          | QFileDevice::ExeOwner));
    };
    writeStub(QStringLiteral("hururack"),
              "#!/bin/sh\nif [ \"$1\" = --slot-of ]; then echo 0; exit 0; fi\nexit 1\n");
    writeStub(QStringLiteral("hururack-ctl"),
              "#!/bin/sh\n"
              "case \"$1\" in\n"
              "  status) printf 'conf:     /tmp/90-hururack-sink.conf\\ntarget:   dryrun.sink\\ninput:    system\\nbypassed: no\\n' ;;\n"
              "esac\n");
    qputenv("PATH", (bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    SatModel sat;
    QTRY_VERIFY_WITH_TIMEOUT(sat.racked(), 3000);
    QCOMPARE(sat.rackSlot(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(sat.chainOn(), 3000);

    writeStub(QStringLiteral("hururack"), "#!/bin/sh\nexit 1\n");
    writeStub(QStringLiteral("hurusat-ctl"),
              "#!/bin/sh\n"
              "case \"$1\" in\n"
              "  status) printf 'conf:     (none)\\ntarget:   dryrun.sink\\ninput:    system\\nbypassed: no\\n' ;;\n"
              "  sources) printf 'alsa_input.pci.hw-mic\\tBuilt-in Microphone\\n' ;;\n"
              "  sinks) printf 'dryrun.sink\\tDry-run Sink\\n' ;;\n"
              "esac\n");
    QTRY_VERIFY_WITH_TIMEOUT(!sat.racked(), 5000);
    QCOMPARE(sat.rackSlot(), -1);
    QTRY_VERIFY_WITH_TIMEOUT(!sat.chainOn(), 3000);

    qputenv("PATH", oldPath);
}

QTEST_MAIN(GuiTests)
#include "gui_tests.moc"
