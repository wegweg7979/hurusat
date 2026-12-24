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

QTEST_MAIN(QmlWiringTests)
#include "qml_wiring_tests.moc"
