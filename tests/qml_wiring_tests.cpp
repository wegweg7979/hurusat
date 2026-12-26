// QML wiring: load the real Main.qml offscreen and drive the canvas with mouse
// events: click a band region selects it, dragging a crossover line moves the
// split frequency, and the style combo changes the band's style.
#include <QtTest>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "satmodel.h"
#include "theme.h"

static QQuickItem *findByName(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *c : root->childItems()) {
        if (QQuickItem *f = findByName(c, name)) return f;
    }
    return nullptr;
}

class QmlWiringTests : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void clickSelectsBand();
    void dragMovesCrossover();
    void devicePickersFollowModel();
    void modPanelEditsModel();
    void rackedLocksPickers();
};

void QmlWiringTests::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

static double xOfFreq(double f, double w)
{
    return w * std::log(f / 20.0) / std::log(20000.0 / 20.0);
}

void QmlWiringTests::clickSelectsBand()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qunsetenv("HURUSAT_SHARED");

    SatModel sat;
    HsPreset p;
    hs_preset_default(&p);
    p.bands = 3;
    p.cross_hz[0] = 400.0f;
    p.cross_hz[1] = 1500.0f;
    sat.setRawPreset(p);

    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("sat"), &sat);
    engine.load(QUrl::fromLocalFile(QStringLiteral(HURUSAT_SOURCE_DIR "/src/gui/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1160, 820);
    window->show();
    QTest::qWait(400);

    QQuickItem *canvas = findByName(window->contentItem(), QStringLiteral("satCanvas"));
    QVERIFY2(canvas, "satCanvas not found");
    QVERIFY2(findByName(window->contentItem(), QStringLiteral("chainButton")),
           "chainButton not found");
    QVERIFY2(findByName(window->contentItem(), QStringLiteral("bypassButton")),
           "bypassButton not found");
    QVERIFY2(findByName(window->contentItem(), QStringLiteral("inputPicker")),
           "inputPicker not found");
    QVERIFY2(findByName(window->contentItem(), QStringLiteral("outputPicker")),
           "outputPicker not found");
    QVERIFY2(findByName(window->contentItem(), QStringLiteral("devicesRefresh")),
           "devicesRefresh not found");
    const QPointF origin = canvas->mapToScene(QPointF(0, 0));
    const double w = canvas->width(), h = canvas->height();

    // click in the high band (3 kHz) -> band 2 selected
    QPoint pnt((int)(origin.x() + xOfFreq(3000.0, w)), (int)(origin.y() + h * 0.6));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pnt);
    QTest::qWait(120);
    QCOMPARE(sat.selected(), 2);

    // click in the low band (100 Hz) -> band 0 selected
    pnt = QPoint((int)(origin.x() + xOfFreq(100.0, w)), (int)(origin.y() + h * 0.6));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pnt);
    QTest::qWait(120);
    QCOMPARE(sat.selected(), 0);
}

void QmlWiringTests::dragMovesCrossover()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qunsetenv("HURUSAT_SHARED");

    SatModel sat;
    HsPreset p;
    hs_preset_default(&p);
    p.bands = 3;
    p.cross_hz[0] = 400.0f;
    p.cross_hz[1] = 1500.0f;
    sat.setRawPreset(p);

    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("sat"), &sat);
    engine.load(QUrl::fromLocalFile(QStringLiteral(HURUSAT_SOURCE_DIR "/src/gui/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1160, 820);
    window->show();
    QTest::qWait(400);

    QQuickItem *canvas = findByName(window->contentItem(), QStringLiteral("satCanvas"));
    QVERIFY2(canvas, "satCanvas not found");
    const QPointF origin = canvas->mapToScene(QPointF(0, 0));
    const double w = canvas->width(), h = canvas->height();

    const QPoint start((int)(origin.x() + xOfFreq(400.0, w)), (int)(origin.y() + h * 0.5));
    const QPoint end((int)(origin.x() + xOfFreq(1000.0, w)), (int)(origin.y() + h * 0.5));
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
    QTest::qWait(50);
    QTest::mouseMove(window, end);
    QTest::qWait(80);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
    QTest::qWait(120);

    const float got = sat.rawPreset().cross_hz[0];
    QVERIFY2(qAbs(got - 1000.0f) < 140.0f, qPrintable(QString("cross0 %1").arg(got)));
    QVERIFY(sat.canUndo());
    // dragging counts as one undo step
    sat.undo();
    QVERIFY(qAbs(sat.rawPreset().cross_hz[0] - 400.0f) < 1.0f);
}

// The device pickers must keep tracking the model: inputIndex/outputIndex are
// derived from the raw node name (two devices can share a description), and a
// Binding object survives the currentIndex write the ComboBox itself makes on
// activation. Before the fix the plain `currentIndex:` binding was dead after
// the first activation, so a failed switch (or a CLI change) never showed.
void QmlWiringTests::devicePickersFollowModel()
{
    QTemporaryDir tmp;
    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = tmp.path() + "/bin";
    QVERIFY(QDir().mkpath(bin));
    QFile s(bin + "/hurusat-ctl");
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write("#!/bin/sh\n"
            "case \"$1\" in\n"
            "  sources) printf 'alsa_input.pci.hw-mic\\tBuilt-in Microphone\\n"
            "alsa_output.pci.hw-speakers.monitor\\tMonitor of Built-in Speakers\\n' ;;\n"
            "  sinks) printf 'dryrun.sink\\tDry-run Sink\\n' ;;\n"
            "  status) echo 'conf:     (none)'; echo 'target:   dryrun.sink' ;;\n"
            "esac\n");
    s.close();
    s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("PATH", (bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qunsetenv("HURUSAT_SHARED");

    SatModel sat;
    QTRY_VERIFY_WITH_TIMEOUT(sat.inputLabels().size() >= 3, 4000);  // system + 2 sources
    QTRY_VERIFY_WITH_TIMEOUT(sat.inputIndex() == 0, 4000);

    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("sat"), &sat);
    engine.load(QUrl::fromLocalFile(QStringLiteral(HURUSAT_SOURCE_DIR "/src/gui/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1160, 820);
    window->show();
    QTest::qWait(400);

    QQuickItem *root = window->contentItem();
    QQuickItem *inPicker = findByName(root, QStringLiteral("inputPicker"));
    QQuickItem *outPicker = findByName(root, QStringLiteral("outputPicker"));
    QVERIFY2(inPicker && outPicker, "device pickers not found");
    QCOMPARE(inPicker->property("count").toInt(), sat.inputLabels().size());
    QCOMPARE(outPicker->property("count").toInt(), sat.outputLabels().size());
    QCOMPARE(inPicker->property("currentIndex").toInt(), sat.inputIndex());
    QCOMPARE(outPicker->property("currentIndex").toInt(), sat.outputIndex());
    QVERIFY2(outPicker->property("count").toInt() > 0, "the output picker is empty");

    // Falsify the binding claim above: ComboBox writes currentIndex itself on
    // activation, which kills a plain `currentIndex:` binding for good. A
    // Binding object survives it, so the next devicesChanged re-syncs the
    // picker instead of leaving it stuck on the stale item. The write goes
    // through JS on purpose — that is what the ComboBox does on activation,
    // and a JS assignment is what kills a `currentIndex:` binding (a C++
    // setProperty does not reproduce it, so the test would pass either way).
    QQmlExpression assign(engine.rootContext(), inPicker, QStringLiteral("currentIndex = 2"));
    assign.evaluate();
    QCOMPARE(inPicker->property("currentIndex").toInt(), 2);
    sat.refreshDevices();  // re-reads sources+sinks, emits devicesChanged
    QTRY_COMPARE_WITH_TIMEOUT(inPicker->property("currentIndex").toInt(), sat.inputIndex(), 4000);

    qputenv("PATH", oldPath);
}

static void clickItem(QQuickWindow *window, QQuickItem *item)
{
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
    QTest::qWait(80);
}

// The MOD button opens the modulation popup; its selectors and knobs drive
// the model: global LFO rate/shape and EF attack/release, and the selected
// band's four matrix amounts (double-click returns an amount to 0).
void QmlWiringTests::modPanelEditsModel()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qunsetenv("HURUSAT_SHARED");

    SatModel sat;
    HsPreset p;
    hs_preset_default(&p);
    p.bands = 3;
    p.cross_hz[0] = 400.0f;
    p.cross_hz[1] = 1500.0f;
    sat.setRawPreset(p);
    sat.setSelected(1);

    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("sat"), &sat);
    engine.load(QUrl::fromLocalFile(QStringLiteral(HURUSAT_SOURCE_DIR "/src/gui/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1160, 820);
    window->show();
    QTest::qWait(400);

    QQuickItem *root = window->contentItem();
    QQuickItem *modButton = findByName(root, QStringLiteral("modButton"));
    QVERIFY2(modButton, "modButton not found");
    clickItem(window, modButton);
    QTest::qWait(150);

    QQuickItem *shape3 = findByName(root, QStringLiteral("lfoShapeSelectorOption3"));
    QQuickItem *rateKnob = findByName(root, QStringLiteral("lfoRateKnob"));
    QQuickItem *efKnob = findByName(root, QStringLiteral("efAmtKnob"));
    QQuickItem *lfoMixKnob = findByName(root, QStringLiteral("lfoMixAmtKnob"));
    QVERIFY2(shape3 && rateKnob && efKnob && lfoMixKnob, "mod panel controls not found");

    // shape selector: SQUARE is option 3
    clickItem(window, shape3);
    QCOMPARE(sat.lfoShape(), HS_LFO_SQUARE);

    // drag the selected band's EF -> DRIVE amount up from 0
    {
        const QPointF pnt = efKnob->mapToScene(QPointF(efKnob->width() / 2, 40));
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, pnt.toPoint());
        QTest::qWait(40);
        QTest::mouseMove(window, QPoint((int)pnt.x(), (int)pnt.y() - 30));
        QTest::qWait(80);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier,
                            QPoint((int)pnt.x(), (int)pnt.y() - 30));
        QTest::qWait(120);
    }
    QVERIFY2(sat.rawPreset().band[1].ef > 0.1f,
             qPrintable(QStringLiteral("ef drag did not move band 1 ef: %1")
                            .arg(sat.rawPreset().band[1].ef)));
    QVERIFY(qAbs(sat.rawPreset().band[0].ef) < 0.001f);

    // double-click returns the amount to 0
    {
        const QPointF pnt = efKnob->mapToScene(QPointF(efKnob->width() / 2, 40));
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, pnt.toPoint());
        QTest::qWait(150);
    }
    QVERIFY2(qAbs(sat.rawPreset().band[1].ef) < 0.001f,
             qPrintable(QStringLiteral("ef double-click did not reset: %1")
                            .arg(sat.rawPreset().band[1].ef)));

    // drag LFO RATE up from 1 Hz
    {
        const QPointF pnt = rateKnob->mapToScene(QPointF(rateKnob->width() / 2, 40));
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, pnt.toPoint());
        QTest::qWait(40);
        QTest::mouseMove(window, QPoint((int)pnt.x(), (int)pnt.y() - 30));
        QTest::qWait(80);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier,
                            QPoint((int)pnt.x(), (int)pnt.y() - 30));
        QTest::qWait(120);
    }
    QVERIFY2(sat.lfoRate() > 2.0,
             qPrintable(QStringLiteral("rate drag did not move lfoRate: %1").arg(sat.lfoRate())));
    HsPreset got;
    QVERIFY(hs_shared_read_params(sat.shared(), &got));
    QVERIFY(qAbs(got.lfo_rate - sat.lfoRate()) < 0.01f);

    // button closes the popup again (a closed popup hides its subtree from
    // findByName, so check a knob inside it instead)
    clickItem(window, modButton);
    QTest::qWait(120);
    QVERIFY(!efKnob->isVisible());
}

// While hurusat_sat is a hururack slot (stub `hururack` answering slot 0 on
// PATH), the real pickers from Main.qml must be disabled and dimmed, the
// rack hint visible, and the refresh button disabled. A stub exiting 1
// leaves them enabled, exactly as today.
void QmlWiringTests::rackedLocksPickers()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qunsetenv("HURUSAT_SHARED");

    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = tmp.path() + "/bin";
    QVERIFY(QDir().mkpath(bin));
    auto writeStub = [&bin](const QString &name, const QString &body) {
        QFile f(bin + "/" + name);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(body.toLatin1());
        f.close();
        QVERIFY(QFile::setPermissions(bin + "/" + name,
                                      QFileInfo(bin + "/" + name).permissions()
                                          | QFileDevice::ExeOwner));
    };
    writeStub(QStringLiteral("hururack"),
              "#!/bin/sh\nif [ \"$1\" = --slot-of ]; then echo 0; exit 0; fi\nexit 1\n");
    writeStub(QStringLiteral("hururack-ctl"),
              "#!/bin/sh\ncase \"$1\" in\n"
              "  status) printf 'conf: /tmp/90-hururack-sink.conf\\ntarget: dryrun.sink\\ninput: system\\nbypassed: no\\n' ;;\n"
              "  sources|sinks) exit 0 ;;\n"
              "esac\n");
    writeStub(QStringLiteral("hurusat-ctl"),
              "#!/bin/sh\ncase \"$1\" in\n"
              "  sources) printf 'alsa_input.pci.hw-mic\\tBuilt-in Microphone\\n' ;;\n"
              "  sinks) printf 'dryrun.sink\\tDry-run Sink\\n' ;;\n"
              "  status) printf 'conf: (none)\\ntarget: dryrun.sink\\ninput: system\\nbypassed: no\\n' ;;\n"
              "esac\n");
    qputenv("PATH", (bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    SatModel sat;
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("sat"), &sat);
    engine.load(QUrl::fromLocalFile(QStringLiteral(HURUSAT_SOURCE_DIR "/src/gui/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1160, 820);
    window->show();

    QQuickItem *inPicker = findByName(window->contentItem(), QStringLiteral("inputPicker"));
    QQuickItem *outPicker = findByName(window->contentItem(), QStringLiteral("outputPicker"));
    QQuickItem *refresh = findByName(window->contentItem(), QStringLiteral("devicesRefresh"));
    QQuickItem *hint = findByName(window->contentItem(), QStringLiteral("rackHint"));
    QVERIFY2(inPicker && outPicker && refresh && hint, "picker row not found");

    QTRY_VERIFY_WITH_TIMEOUT(sat.racked(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!inPicker->property("enabled").toBool(), 3000);
    QVERIFY(!outPicker->property("enabled").toBool());
    QVERIFY(!refresh->property("enabled").toBool());
    QVERIFY(qAbs(inPicker->property("opacity").toDouble() - 0.45) < 0.01);
    QVERIFY(hint->property("visible").toBool());
    QVERIFY2(hint->property("text").toString().contains(QStringLiteral("slot 1")),
             qPrintable(hint->property("text").toString()));
    QVERIFY2(hint->property("text").toString().contains(QStringLiteral("hururack")),
             qPrintable(hint->property("text").toString()));

    writeStub(QStringLiteral("hururack"), "#!/bin/sh\nexit 1\n");
    QTRY_VERIFY_WITH_TIMEOUT(!sat.racked(), 6000);
    QTRY_VERIFY_WITH_TIMEOUT(inPicker->property("enabled").toBool(), 3000);
    QVERIFY(outPicker->property("enabled").toBool());
    QVERIFY(refresh->property("enabled").toBool());
    QVERIFY(!hint->property("visible").toBool());

    qputenv("PATH", oldPath);
}

QTEST_MAIN(QmlWiringTests)
#include "qml_wiring_tests.moc"
