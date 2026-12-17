// hurusat-gui — the multiband saturation window.
//
//   hurusat-gui                     the window (raises the running one)
//   hurusat-gui --source FILE       start with FILE loaded (paused)
//   hurusat-gui --source FILE --play   start playing it
//   hurusat-gui --shot FILE         render the window offscreen to FILE and exit
//   hurusat-gui --demo              (with --shot) seed bands + a synthetic spectrum
//   hurusat-gui --status            one line of state
#include <QCoreApplication>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>

#include <unistd.h>

#include "satmodel.h"
#include "theme.h"

namespace {

struct Options {
    QString shotPath;
    QString source;
    bool demo = false;
    bool play = false;
    bool status = false;
    bool help = false;
    bool version = false;
    bool unknown = false;
};

Options parseOptions(int argc, char *argv[])
{
    Options o;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QLatin1String("--shot") && i + 1 < argc) o.shotPath = QString::fromLocal8Bit(argv[++i]);
        else if (a == QLatin1String("--source") && i + 1 < argc) o.source = QString::fromLocal8Bit(argv[++i]);
        else if (a == QLatin1String("--demo")) o.demo = true;
        else if (a == QLatin1String("--play")) o.play = true;
        else if (a == QLatin1String("--status")) o.status = true;
        else if (a == QLatin1String("--help") || a == QLatin1String("-h")) o.help = true;
        else if (a == QLatin1String("--version")) o.version = true;
        else o.unknown = true;
    }
    return o;
}

void printUsage()
{
    QTextStream out(stdout);
    out << "Usage: hurusat-gui [options]\n\n"
           "  (no options)               the window\n"
           "  --source FILE              load FILE as the audio source\n"
           "  --play                     start playback\n"
           "  --status                   one line: bands, preset, engine state\n"
           "  --shot FILE                render the window offscreen to FILE and exit\n"
           "  --demo                     (with --shot) seed bands + synthetic spectrum\n"
           "  --help, --version\n";
    out.flush();
}

QString instanceSocketPath()
{
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) return {};
    return runtime + QStringLiteral("/hurusat-gui-%1.sock").arg(QString::number(::getuid()));
}

bool raiseRunningInstance(const QString &path)
{
    QLocalSocket socket;
    socket.connectToServer(path);
    if (!socket.waitForConnected(300)) return false;
    socket.write("raise\n");
    socket.flush();
    socket.waitForBytesWritten(300);
    socket.disconnectFromServer();
    return true;
}

}  // namespace

int main(int argc, char *argv[])
{
    const Options options = parseOptions(argc, argv);
    if (options.help || options.unknown) {
        QCoreApplication app(argc, argv);
        if (options.unknown) QTextStream(stderr) << "hurusat-gui: unknown argument\n";
        QTextStream(stderr).flush();
        printUsage();
        return options.unknown ? 2 : 0;
    }
    if (options.version) {
        QCoreApplication app(argc, argv);
        QTextStream(stdout) << "hurusat-gui " << HURUSAT_GUI_VERSION << '\n';
        return 0;
    }
    if (options.status) {
        QCoreApplication app(argc, argv);
        SatModel sat;
        QTextStream out(stdout);
        out << sat.bandCount() << " bands · preset "
            << (sat.loadedPreset().isEmpty() ? "custom" : sat.loadedPreset())
            << " · engine " << (sat.engineRunning() ? "live" : "idle")
            << " · shared " << sat.sharedPath() << '\n';
        out.flush();
        return 0;
    }

    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("hurusat-gui"));
    QGuiApplication::setApplicationVersion(QStringLiteral(HURUSAT_GUI_VERSION));
    app.setDesktopFileName(QStringLiteral("hurusat-gui"));

    const QString socketPath = instanceSocketPath();
    QLocalServer server;
    if (options.shotPath.isEmpty() && !socketPath.isEmpty()) {
        if (server.listen(socketPath)) {
            QObject::connect(&server, &QLocalServer::newConnection, &app, [&server, &app]() {
                while (QLocalSocket *socket = server.nextPendingConnection()) {
                    QObject::connect(socket, &QLocalSocket::disconnected, socket, &QLocalSocket::deleteLater);
                    QObject::connect(socket, &QLocalSocket::readyRead, socket, [&app, socket]() {
                        socket->readAll();
                        socket->disconnectFromServer();
                        for (QObject *root : app.topLevelWindows()) {
                            if (auto *w = qobject_cast<QQuickWindow *>(root)) {
                                w->show(); w->raise(); w->requestActivate();
                            }
                        }
                    });
                }
            });
        } else if (raiseRunningInstance(socketPath)) {
            return 0;
        } else {
            QLocalServer::removeServer(socketPath);
            server.listen(socketPath);
        }
    }

    Theme theme;
    SatModel sat;
    if (!options.source.isEmpty()) sat.setSourceFile(options.source);
    if (options.demo) sat.demoSeed();

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app,
                     [](const QList<QQmlError> &warnings) {
                         for (const QQmlError &w : warnings)
                             QTextStream(stderr) << "qml: " << w.toString() << '\n';
                     });
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("sat"), &sat);
    engine.loadFromModule("HuruSat", "Main");
    if (engine.rootObjects().isEmpty()) {
        QTextStream(stderr) << "error: the window failed to load (see the QML errors above)\n";
        return 1;
    }

    if (options.play && options.shotPath.isEmpty()) {
        QTimer::singleShot(200, &app, [&sat]() { sat.play(); });
    }

    if (!options.shotPath.isEmpty()) {
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        window->setVisible(true);
        QTimer::singleShot(1400, &app, [window, shot = options.shotPath]() {
            const bool saved = window->grabWindow().save(shot);
            QTextStream(stderr) << (saved ? "saved " : "could not save ") << shot << '\n';
            QGuiApplication::quit();
        });
    }
    return app.exec();
}
