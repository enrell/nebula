#include "forensics/fx.h"
#include "mcp.h"
#include "opencode.h"
#include <QCoreApplication>
#include <cstring>

// nebula-fx: the forensic layer without the window, for machines without Qt Quick and WebEngine (a server, a CI
// runner, a container). `nebula-fx mcp` is the same MCP server as `nebula mcp`; the pane and view tools work when a
// nebula window runs on the same socket. `nebula-fx opencode-start` is `nebula opencode-start`, from a console
// program: on Windows the panes run it rather than nebula.exe, which shells do not wait for.
int main(int argc, char *argv[]) {
    if (argc > 1 && std::strcmp(argv[1], "mcp") == 0) return runMcp();
    if (argc > 1 && std::strcmp(argv[1], "opencode-start") == 0) {
        QCoreApplication app(argc, argv);
        return Opencode::runStart(app.arguments().mid(2));
    }
    QCoreApplication app(argc, argv);
    app.setApplicationName("nebula-fx");
    app.setApplicationVersion(NEBULA_VERSION);
    return Fx::runCli(app.arguments().mid(1), Fx::socketApi());
}
