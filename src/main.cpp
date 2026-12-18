#include "apiserver.h"
#include "cli.h"
#include "host.h"
#include "integrations.h"
#include "launcher.h"
#include "llm.h"
#include "mcp.h"
#include "opencode.h"
#include "profiles.h"
#include "paths.h"
#include "settings.h"
#include "terminalview.h"
#include "editor/editorview.h"
#include "filetree.h"
#include "forensics/casemodel.h"
#include "forensics/fx.h"
#include "theme.h"
#include "views/viewpane.h"
#include "views/viewweb.h"
#include "workspace.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileSystemWatcher>
#include <QTimer>
#include <QGuiApplication>
#include <QIcon>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QQmlApplicationEngine>
#include <QQmlNetworkAccessManagerFactory>
#include <QQmlContext>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

// Desktops running fcitx5/ibus export QT_IM_MODULE for the system Qt, but our bundled Qt may not ship that
// plugin; Qt then silently drops to the bare compose context and dead keys / layout-aware input break.
// On Wayland the compositor relays text-input-v3 to the same input method, so use that instead.
#ifndef Q_OS_WIN
static void fixInputMethod() {
    const QByteArray im = qgetenv("QT_IM_MODULE");
    if (im.isEmpty() || im == "wayland" || im == "compose" || !qEnvironmentVariableIsSet("WAYLAND_DISPLAY")) return;
    const QByteArray qpa = qgetenv("QT_QPA_PLATFORM");
    if (!qpa.isEmpty() && !qpa.startsWith("wayland")) return;
    QStringList dirs = qEnvironmentVariable("QT_PLUGIN_PATH").split(':', Qt::SkipEmptyParts);
    dirs << QLibraryInfo::path(QLibraryInfo::PluginsPath)
         << QFileInfo(QFileInfo("/proc/self/exe").canonicalFilePath()).dir().filePath("../plugins");
    const QString name = QString::fromLocal8Bit(im).toLower();
    for (const QString &d : dirs)
        for (const QString &f : QDir(d + "/platforminputcontexts").entryList(QDir::Files))
            if (f.contains(name)) return;
    qputenv("QT_IM_MODULE", "wayland");
}
#endif

#ifdef Q_OS_WIN
// nebula.exe is a GUI program, so Windows gives it no console. `nebula ctl`, `nebula mcp` and `--help` talk through
// stdout, so when started from a terminal they borrow its console, unless the output is already redirected (a pipe,
// a file, the stdio of an agent that runs `nebula mcp`).
static void attachParentConsole() {
    const auto valid = [](DWORD which) {
        const HANDLE h = GetStdHandle(which);
        return h && h != INVALID_HANDLE_VALUE;
    };
    if (!valid(STD_OUTPUT_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::freopen("CONOUT$", "w", stdout);
        if (!valid(STD_ERROR_HANDLE)) std::freopen("CONOUT$", "w", stderr);
    }
    if (!valid(STD_INPUT_HANDLE) && GetConsoleWindow()) std::freopen("CONIN$", "r", stdin);
}
#endif

// The interface shows text that agents, terminals and investigated targets wrote (titles, summaries, case notes). Qt
// may read such text as markup and fetch an <img src=...> in it; the interface itself needs nothing but its own files,
// so nothing it loads may reach the network.
class LocalOnlyNetwork : public QNetworkAccessManager {
public:
    using QNetworkAccessManager::QNetworkAccessManager;

protected:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &req, QIODevice *data) override {
        const QString scheme = req.url().scheme();
        if (scheme == "file" || scheme == "qrc" || scheme.isEmpty()) return QNetworkAccessManager::createRequest(op, req, data);
        QNetworkRequest blocked(req);
        blocked.setUrl(QUrl("qrc:/nebula/network-is-off"));   // no such resource: the reply fails without a connection
        return QNetworkAccessManager::createRequest(op, blocked, data);
    }
};
class LocalOnlyNetworkFactory : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager *create(QObject *parent) override { return new LocalOnlyNetwork(parent); }
};

int main(int argc, char *argv[]) {
#ifdef Q_OS_WIN
    if (argc > 1 && (QByteArray(argv[1]) == "ctl" || QByteArray(argv[1]) == "mcp" || QByteArray(argv[1]) == "fx" || QByteArray(argv[1]) == "opencode-start" ||
                     QByteArray(argv[1]) == "--help" || QByteArray(argv[1]) == "-h"))
        attachParentConsole();
#endif
    if (argc > 1 && QByteArray(argv[1]) == "ctl") {
        QCoreApplication core(argc, argv);
        return runCtl(core.arguments().mid(2));
    }
    if (argc > 1 && QByteArray(argv[1]) == "fx") {
        QCoreApplication core(argc, argv);
        return Fx::runCli(core.arguments().mid(2), Fx::socketApi());
    }
    if (argc > 1 && QByteArray(argv[1]) == "opencode-start") {   // what an opencode pane runs first (see opencode.h)
        QCoreApplication core(argc, argv);
        return Opencode::runStart(core.arguments().mid(2));
    }
    if (argc > 1 && QByteArray(argv[1]) == "--host") return runHost();
    if (argc > 1 && QByteArray(argv[1]) == "mcp") return runMcp();
    if (argc > 1 && (QByteArray(argv[1]) == "--help" || QByteArray(argv[1]) == "-h")) {
        std::puts("usage: nebula [FILE...]   start the app (shells survive closing the window); FILE opens in an editor (.neb, .md as views)\n       nebula ctl ...    control a running instance (nebula ctl --help)\n       nebula fx ...     cases, evidence and the investigation tools (nebula fx --help)\n       nebula mcp        the MCP server for agents (workspace and investigation tools)\n       nebula opencode-start --session ID --dir DIR [--agent A] [--model M] -- opencode ...\n                         create an opencode session with its agent and model, then open opencode on it\n       nebula --host     run the pty host daemon (started automatically)");
        return 0;
    }

    Paths::migrateOldDirs();

    // views: the scheme must be known before the web engine starts, and the engine before the application
    ViewWeb::prepare();
    QtWebEngineQuick::initialize();
#ifndef Q_OS_WIN
    fixInputMethod();
#endif
    QGuiApplication app(argc, argv);
    app.setApplicationName("nebula");
    app.setApplicationVersion(NEBULA_VERSION);
    app.setDesktopFileName("nebula");
    app.setWindowIcon(QIcon(":/qt/qml/Nebula/data/nebula-256.png"));   // X11 and Windows title bars and task bars

    // `nebula FILE.neb`: a running instance opens the document, otherwise this one starts and opens it
    bool argsOk = true;
    const QStringList documents = documentArguments(app.arguments(), &argsOk);
    if (!argsOk) return 2;

    {
        QLocalSocket probe;
        probe.connectToServer(Paths::socket());
        if (probe.waitForConnected(200)) {
            probe.disconnectFromServer();
            if (!documents.isEmpty()) return openDocuments(documents);
            // starting nebula again (the launcher, the dock) brings back the running window, also from the tray
            if (showRunning() == 0) return 0;
            std::fprintf(stderr, "nebula: already running (%s). Set NEBULA_SOCKET to start a separate instance.\n", qPrintable(Paths::socket()));
            return 1;
        }
    }

    Settings settings;
    Theme theme(&settings);
    TerminalView::setTheme(&theme);
    EditorView::setTheme(&theme);
    ViewPane::setTheme(&theme);
    Profiles profiles;
    Llm llm;
    Integrations integrations;
    integrations.migrate();   // an older nebula's opencode 1 plugin, which opencode 2 rejects
    Workspace workspace(&theme);
    Launcher launcher(&workspace);
    ApiServer api(&workspace, &launcher);
    if (!api.listen(Paths::socket())) std::fprintf(stderr, "nebula: warning: cannot listen on %s\n", qPrintable(Paths::socket()));

    ViewWeb::Provider viewWeb;   // before the engine: QML bindings use it until the engine is gone
    FileTree files;              // the explorer's disk access; same reason
    // the case panel; its actions reach the window through the same API the agents use
    CaseModel forensics([&api](const QString &method, const QJsonObject &params) { return api.invoke(method, params); });
    QQmlApplicationEngine engine;
    LocalOnlyNetworkFactory localOnly;
    engine.setNetworkAccessManagerFactory(&localOnly);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("settings", &settings);
    engine.rootContext()->setContextProperty("app", &workspace);
    engine.rootContext()->setContextProperty("profiles", &profiles);
    engine.rootContext()->setContextProperty("llm", &llm);
    engine.rootContext()->setContextProperty("integrations", &integrations);
    engine.rootContext()->setContextProperty("launcher", &launcher);
    engine.rootContext()->setContextProperty("viewWeb", &viewWeb);
    engine.rootContext()->setContextProperty("files", &files);
    engine.rootContext()->setContextProperty("forensics", &forensics);
    // Dev mode: NEBULA_QML_DIR=/path/to/qml loads the UI from disk and reloads it whenever a .qml file changes,
    // so UI iteration needs no rebuild at all.
    const QString qmlDir = qEnvironmentVariable("NEBULA_QML_DIR");
    const bool devQml = !qmlDir.isEmpty();
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [devQml] { if (!devQml) QCoreApplication::exit(1); }, Qt::QueuedConnection);
    workspace.restore();
    if (workspace.spaceList().isEmpty()) return 1;
    const auto openDocs = [&] {
        for (const QString &f : documents) {
            try {
                api.invoke("file.open", {{"file", f}, {"cwd", QFileInfo(f).absolutePath()}});
            } catch (const std::exception &e) {
                std::fprintf(stderr, "nebula: %s: %s\n", qPrintable(f), e.what());
            }
        }
    };
    if (!devQml) {
        engine.loadFromModule("Nebula", "Main");
        openDocs();
        return app.exec();
    }
    const QUrl mainUrl = QUrl::fromLocalFile(QDir(qmlDir).absoluteFilePath("Main.qml"));
    QFileSystemWatcher watcher;
    QTimer debounce;
    debounce.setSingleShot(true);
    debounce.setInterval(120);
    const auto reload = [&] {
        for (QObject *o : engine.rootObjects()) o->deleteLater();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        engine.clearComponentCache();
        engine.load(mainUrl);
        // editors save via rename, which drops the watch: re-add every file
        for (const QString &f : QDir(qmlDir).entryList({"*.qml"}, QDir::Files)) watcher.addPath(QDir(qmlDir).absoluteFilePath(f));
        watcher.addPath(qmlDir);
        std::fprintf(stderr, "nebula: qml reloaded\n");
    };
    QObject::connect(&debounce, &QTimer::timeout, &app, reload);
    QObject::connect(&watcher, &QFileSystemWatcher::fileChanged, &debounce, qOverload<>(&QTimer::start));
    QObject::connect(&watcher, &QFileSystemWatcher::directoryChanged, &debounce, qOverload<>(&QTimer::start));
    reload();
    openDocs();
    return app.exec();
}
