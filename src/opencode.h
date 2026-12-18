#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <optional>

// opencode 2 as nebula runs it: the session ids nebula chooses, the state its TUI writes on its own output (OSC 7501),
// model references, the command lines that start a pane and bring it back, and `nebula opencode-start`, the helper
// that creates a session with its agent and model before the TUI opens on it. Pure functions apart from runStart, so
// they are unit-tested (tests/test_opencode.cpp).
namespace Opencode {

// A new session id: "ses_" and 26 characters [0-9a-z] from the system's random source. opencode accepts any id that
// starts with "ses" and creates the session on its first use.
QString newSessionId();
// An id nebula types into a shell or sends to opencode: "ses" and up to 125 of [A-Za-z0-9_.:-]. opencode itself
// accepts spaces, quotes and slashes too; nebula never passes those on.
bool isSessionId(const QString &id);

// "provider/model[#variant]": the provider is the part before the first '/', the variant the part after the last '#'
// (model ids may hold '/', as in openrouter/anthropic/claude).
struct Model {
    QString providerID, id, variant;
    QJsonObject toJson() const;   // {providerID, id, variant?}: the shape session.create takes
};
std::optional<Model> parseModel(const QString &ref, QString *error = nullptr);
// An opencode agent id as the case kit names them (forensic/web) or opencode's own (build, plan).
bool isAgentId(const QString &id);

// One OSC 7501 report. The TUI writes, terminated by ESC \ (BEL tolerated), one report for the app and one per session:
//   7501;state=working:app=opencode:title=<b64>     7501;state=working:id=<session>:app=opencode:title=<b64>
//   7501;state=blocked:id=<session>:kind=permission|question:app=opencode:title=<b64>:msg=<b64>
//   7501;state=clear:id=<session>   then   7501;state=idle:app=opencode   (the end of a turn, also after an error)
// and probes the terminal with 7501;? at start (not a report).
struct Report {
    QString state;     // working | blocked | clear | idle
    QString session;   // id=, when the report is about one session (and the id is one nebula accepts)
    QString kind;      // blocked: permission | question
    QString title, message;   // decoded; text the agent wrote, shown only as plain text
};
// The body of an OSC sequence (what follows ESC ] up to its terminator, "7501;" included). Empty when it is not an
// opencode state report.
std::optional<Report> parseOsc(const QByteArray &body);
// What a report means for the pane's agent state: "working", "blocked", "idle", or "" for no change (clear).
QString paneState(const Report &r);

// What a pane runs to start opencode. With an agent or a model, the helper runs first and creates the session:
//   <helper> opencode-start --session S --dir D [--agent A] [--model M] -- <program> --session S [--prompt P]
// otherwise the TUI starts on the session directly: <program> --session S [--prompt P]. The TUI has no --model or
// --agent flags (opencode 2 refuses them).
struct Launch {
    QString session;            // required
    QString dir;                // the pane's directory (absolute)
    QString agent, model, prompt;
    QString program = "opencode";
};
QStringList launchArgv(const Launch &l, const QString &helper);

// The program that runs the helper: nebula itself; on Windows nebula-fx.exe next to it when there is one, because
// nebula.exe is a GUI program that shells do not wait for.
QString helperProgram();

// What brings an opencode pane back: `opencode [kept flags] --session <id>` (--continue without an id), from its
// arguments without the program (a helper's arguments too: the opencode command after its --). Kept: --standalone,
// --auto, --print-logs, --server and --log-level with their values. Dropped: the old prompt (--prompt/-p and
// positionals), the old session, and the flags opencode 2 refuses (-m/--model, --agent, --port, --hostname).
QStringList restoreArgv(const QStringList &args, const QString &session);
// The session an opencode command line names (--session/-s; a helper's own --session). Empty when there is none.
QString sessionFromArgs(const QStringList &args);

// `nebula opencode-start --session S --dir D [--agent A] [--model M] -- <opencode command>`: creates the session
// (`opencode api session.create`, idempotent) with its agent, model, directory and metadata.nebula {pane, case, role,
// socket} from this process's NEBULA_* variables, then becomes the opencode command (exec; on Windows it runs it and
// exits with its code). When the session cannot be created it says why and still opens the TUI. Returns the exit code.
int runStart(const QStringList &args);
// The JSON session.create gets (exposed for the tests).
QJsonObject sessionCreateData(const QString &session, const QString &dir, const QString &agent, const std::optional<Model> &model);

} // namespace Opencode
