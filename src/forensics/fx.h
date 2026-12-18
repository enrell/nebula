#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <stdexcept>

// The forensic layer: cases, evidence, chain of custody and the tool adapters that examine web and mobile targets.
// Every operation is a Method, declared once and offered through `nebula fx` (the command line) and `nebula mcp`
// (as tools for agents), so both always agree on names, parameters and behaviour.
namespace Fx {

struct Error : std::runtime_error {
    explicit Error(const QString &msg) : std::runtime_error(msg.toStdString()) {}
    QString message() const { return QString::fromStdString(what()); }
};

// A step stopped by the case's rules (no current authorization, a target outside the scope), as opposed to a step that
// failed: the custody log records it as "refused".
struct Refused : Error {
    using Error::Error;
};

// The running nebula's automation API (pane.split, pane.send_text, view.show, ...). Throws when nebula is not
// running; empty when the caller has no way to reach it.
using Api = std::function<QJsonValue(const QString &method, const QJsonObject &params)>;

class Case;

// Who is calling and from where. Built once per call by the CLI or the MCP bridge.
struct Ctx {
    // Who the custody log names (normalized by call(): trimmed, lowercase): the agent's role (NEBULA_ROLE); an agent
    // in a nebula pane without one is "agent:pane-<N>", and one whose harness says who it is (NEBULA_HARNESS) without a
    // role "agent:<harness>[/<agent>]"; "examiner" is the person (the window, a plain terminal). Some steps are the
    // lead's or the examiner's alone (the scope, the case record, adopting a changed state file, force on the board),
    // and findings are reviewed by the reviewer or the examiner (see call()).
    QString actor;
    QString cwd;        // the caller's working directory
    QString caseDir;    // explicit case directory (case= parameter or NEBULA_CASE); empty: found from cwd upwards
    int callerPane = -1;   // the nebula pane the call comes from (NEBULA_PANE), -1 outside nebula
    // What the agent's harness says about the call, when it says anything (the opencode plugin always does). Empty
    // for a person at a terminal and for harnesses that give nothing. They link a custody entry to the harness's own
    // transcript and let the review gate tell sessions apart.
    QString harness;         // NEBULA_HARNESS: "opencode", "claude", ...
    QString session;         // NEBULA_SESSION: the harness's session (opencode: ses_...)
    QString parentSession;   // NEBULA_PARENT_SESSION: the session that started this one (a subagent's parent)
    QString agentId;         // NEBULA_AGENT: the harness's agent (opencode: forensic/web)
    QString message;         // NEBULA_MESSAGE: the harness's message that made the call
    QString toolCall;        // NEBULA_TOOL_CALL: the harness's id for the tool call
    // NEBULA_HARNESS_PROCESS: the harness process that made the call ("<pid>@<start time>"; the opencode plugin's), so
    // a session that another process took over shows in the record
    QString harnessProcess;
    // NEBULA_APPROVAL: the harness says the person approved this very call (opencode: the reply to its permission ask).
    // The lead may change the authorization fields of the scope only with it; it is recorded with the entry.
    QString approval;
    Api api;

    // The case this call works on. Throws Error when there is none.
    Case &kase();
    bool hasCase();
    void setCase(std::shared_ptr<Case> c) { m_case = std::move(c); }
    QJsonValue callApi(const QString &method, const QJsonObject &params);   // throws Error when nebula is unreachable
    QString pane() const { return callerPane >= 0 ? QString::number(callerPane) : QString(); }   // "" outside nebula

    // A context from the environment of this process (NEBULA_ROLE, NEBULA_CASE, NEBULA_PANE, the harness's
    // NEBULA_HARNESS, NEBULA_SESSION, NEBULA_PARENT_SESSION, NEBULA_AGENT, NEBULA_MESSAGE, NEBULA_TOOL_CALL,
    // NEBULA_HARNESS_PROCESS and NEBULA_APPROVAL, the current directory).
    static Ctx fromEnvironment(Api api);
    // What the harness said about the call, as custody entries record it under "via": {harness, session,
    // parent_session, agent, message, tool_call, process} with only the fields it gave; empty when it said nothing.
    QJsonObject via() const;

private:
    std::shared_ptr<Case> m_case;
};

struct Method {
    // Read: looks at the case or the machine. Write: changes the case only. Active: reaches a target outside the
    // case (a host, a device, a running app); it needs a valid authorization and checks its target against the scope.
    enum Kind { Read, Write, Active };

    QString name;           // "apk.triage"
    QString summary;        // what it does and returns, for `nebula fx --help` and the MCP tool description
    QJsonObject schema;     // JSON schema of the parameters
    Kind kind = Read;
    bool needsCase = true;
    std::function<QJsonValue(const QJsonObject &params, Ctx &ctx)> run;
};

// JSON schema helpers for method declarations. arr() is a list; the command line also takes comma-separated text for
// one, which strList splits. Free-text lists (rules of engagement, reproduction steps) are never split at commas: a
// string there is one item (Case::setScope, Case::addFinding).
QJsonObject schema(const QJsonObject &props, const QStringList &required = {});
QJsonObject str(const QString &description);
QJsonObject num(const QString &description);
QJsonObject boolean(const QString &description);
QJsonObject arr(const QString &description, const QString &itemType = "string");

// Parameter readers that throw a clear Error when a required value is missing or has the wrong type. Numbers are
// read as the text they were written as (4711, not 4711.0 or 4.711e+03).
QString reqStr(const QJsonObject &p, const QString &key);
QStringList strList(const QJsonObject &p, const QString &key);   // accepts an array or a comma-separated string (ids, hosts)

// A path given by the caller: "~/" is the home folder, and a relative path is relative to the caller's directory.
QString absPath(const Ctx &ctx, const QString &path);
// Where case.create puts a case given no dir: <$NEBULA_CASES_DIR or ~/cases>/<yyyy-MM-dd>-<title as a slug>. The
// case panel shows the same folder before the case exists.
QString defaultCaseDir(const QString &title);

// Each module contributes its methods.
QList<Method> caseMethods();        // case.*, evidence.*, derived.*, finding.*, timeline.*, task.*, activity.*  (fx.cpp)
QList<Method> toolkitMethods();     // toolkit.*                                                    (runner.cpp)
QList<Method> webMethods();         // web.*                                                        (web.cpp)
QList<Method> apkMethods();         // apk.*                                                        (apk.cpp)
QList<Method> androidMethods();     // android.*, emulator.*, qemu.*                                (android.cpp)
QList<Method> instrumentMethods();  // frida.*, proxy.*                                             (instrument.cpp)
QList<Method> nativeMethods();      // native.*                                                     (native.cpp)
QList<Method> reportMethods();      // report.*                                                     (report.cpp)
QList<Method> teamMethods();        // team.*                                                       (team.cpp)

const QList<Method> &allMethods();
const Method *findMethod(const QString &name);

// Runs a method: brings the parameters to the types its schema declares (numbers to the text they were written as
// for strings, numeric strings to numbers), checks required parameters, opens the case (an empty case= keeps
// $NEBULA_CASE), refuses every Write and Active method on a closed case (except reopening it, case.verify,
// report.build, activity.record and the *.stop methods that end what still runs), refuses Active methods without a valid authorization, and records every Write
// and Active call, its failure and its refusal in the custody log, with the parameters' credentials masked
// (Patterns::redactJson), the caller's pane, what the harness said ("via", see Ctx::via) and the approval it carried.
// An Active step is recorded twice: a "started" entry (details.outcome "started") before it runs, so a step killed on
// the way still leaves a record, and its outcome after, naming that entry in details.started_seq. Fingerprints of
// secrets made during the call use the case's key (Case::secretKey), so they agree across the calls of one case and
// say nothing outside it. Throws Error, and Refused (an Error) for a step the case's rules stopped. The result is the
// method's own, whole: nothing here drops or renames its fields.
QJsonValue call(const QString &name, const QJsonObject &params, Ctx &ctx);

// The API of the nebula instance on this machine's socket (Paths::socket()). Throws Error when it is not running.
Api socketApi(int timeoutMs = 60000);

// `nebula fx ...` (and `nebula-fx ...`). Returns the exit code: 0, 1 for an error, 2 for bad usage, 4 when case.verify
// finds a problem (ok false). Two forms for programs (the opencode plugin):
//   methods        prints a JSON array of {name, tool (the name with "." as "_"), summary, kind (read|write|active),
//                  needs_case, schema}
//   call <method>  reads ONE JSON object of parameters from stdin (empty: {}), runs it like any call and prints one JSON
//                  document: {"ok": true, "result": ...} or {"ok": false, "refused": true|false, "error": "..."}; exit 0,
//                  3 when refused, 1 on an error, 2 for bad usage
int runCli(const QStringList &args, Api api);

// The text an MCP client shows the model when it connects: how to work a case with these tools.
QString mcpInstructions();

} // namespace Fx
