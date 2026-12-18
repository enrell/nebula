#pragma once
#include "fx.h"
#include "platform.h"
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// Running the external tools of an investigation (adb, apktool, jadx, frida, mitmproxy, qemu, gdb, ...), finding
// them, knowing their versions, and recording what ran against a case.
namespace Fx {

class Case;

struct RunOptions {
    QString cwd;
    int timeoutMs = 300000;
    QByteArray input;                  // written to stdin, then stdin is closed
    QStringList env;                   // extra KEY=VALUE pairs
    QString stdoutFile, stderrFile;    // stream there instead of keeping the output in memory
    qint64 maxCapture = 32ll << 20;    // in-memory output beyond this is cut (and marked)
    // The timeout is how the run is meant to end (a capture for N seconds): reaching it is a normal finish
    // (RunResult::stoppedAtTimeout, exit 0, not timedOut), and the custody record says so.
    bool timeoutEndsRun = false;
};

struct RunResult {
    bool started = false, timedOut = false, truncated = false;
    bool stoppedAtTimeout = false;   // ended by its timeout as planned (RunOptions::timeoutEndsRun)
    int exitCode = -1;
    QByteArray out, err;             // truncated: cut at maxCapture (the files runTool writes hold all of it)
    qint64 outBytes = 0, errBytes = 0;   // how much the tool wrote, also past maxCapture
    qint64 ms = 0;
    QString program;
    QStringList args;
    QString error;   // why it did not start, or crashed
    QString locale, tz;   // the LC_ALL and TZ it ran with (see run())
    QStringList keepPaths;   // the absolute paths errText() may show: the program, the case it worked in
    bool ok() const { return started && !timedOut && exitCode == 0 && error.isEmpty(); }
    QString commandLine() const;   // for the record: quoted for a POSIX shell, credentials masked (see commandLine())
    // stderr (or stdout), trimmed, for error messages, which reach custody and reports: absolute paths outside
    // keepPaths are shown as <path> (see scrubPaths)
    QString errText(int maxChars = 2000) const;
};

// Runs a program to completion (no shell). On timeout it ends the program and everything it started (see
// Platform::ProcessTree). Never throws. Every tool runs with LC_ALL=C.UTF-8 (C where the system has no C.UTF-8),
// TZ=UTC and no LANGUAGE, so its messages, dates and sort orders are the same on every examiner's machine; o.env
// may set them otherwise.
RunResult run(const QString &program, const QStringList &args, const RunOptions &o = {});

// The locale run() gives tools: "C.UTF-8", or "C" where the system has none
QString toolLocale();

// A tool's message as it goes into custody or a report: absolute paths ("/home/x/Work/client/a.jar",
// "~/clients/b", "C:\\Users\\x\\c") become <path>, except those under `keep` (the tool's own path, the case) and the
// system's own folders (/usr, /etc, /dev, /proc, /sys, /bin, /sbin, /lib*). A path names a client or a project the
// case has nothing to do with.
QString scrubPaths(const QString &text, const QStringList &keep = {});

// A command as it goes into a record: one line quoted for a POSIX shell, with credentials masked (see
// Patterns::redactArgv: the values after -H/--header/--cookie/-u/--user and the like, Authorization: and Cookie:
// values, URL user info and query values, anything Patterns::secrets finds). Not for running.
QString commandLine(const QString &program, const QStringList &args);
// KEY=VALUE pairs for a record: values of variables whose names say they hold a credential (API_TOKEN,
// AWS_SECRET_ACCESS_KEY, ...) masked, the others redacted like a command argument
QStringList redactEnv(const QStringList &env);

// --- tools ------------------------------------------------------------------------------------------------------

struct Tool {
    QString id;            // "jadx"
    QStringList names;     // executables to look for, in order: {"jadx"}
    QString category;      // android, web, network, instrumentation, native, emulation, general
    QString purpose;
    QStringList versionArgs;   // {"--version"}; empty: no version query
    QString install;       // how to get it (Arch first, then generic)
    QStringList methods;   // methods that run it; a trailing `?` marks one that works without it and says what it could not check
    QString methodsWhen;   // when those methods need it, if not always: " for x86-64 images"
};

const QList<Tool> &tools();
const Tool *toolInfo(const QString &id);
// The tool's executable, "" if missing:
//  1. ~/.config/nebula/forensics.json {"tools": {"id": "/path"}}: "~/" is the home folder, a relative path is relative
//     to that config folder, a bare name is looked up like the tool itself. An override that does not lead to an
//     executable file is not skipped for something else: findTool returns "" and toolProblem() says why.
//  2. PATH.
//  3. NEBULA_FX_TOOL_DIRS when set (a list of folders, separated like PATH), else the known places: ~/.local/bin,
//     the Android SDK ($ANDROID_HOME, $ANDROID_SDK_ROOT, ~/Android/Sdk, /opt/android-sdk) and Ghidra
//     ($GHIDRA_INSTALL_DIR, /opt/ghidra, /usr/share/ghidra).
QString findTool(const QString &id);
// Why the forensics.json override for this tool cannot be used ("" when there is none or it is fine)
QString toolProblem(const QString &id);
// Same as findTool, but throws an Error that says how to install it (or what is wrong with its override).
QString requireTool(const QString &id);
// What asking a tool for its version found
struct ToolProbe {
    QString path;          // the executable, "" when not found (see findTool)
    QString version;       // first line of its version output; "" when unknown, not asked, or the query failed
    QString problem;       // why it cannot be used: its forensics.json pin leads nowhere, or it is broken (one line, masked)
    bool broken = false;   // found, but its version query could not start, crashed, timed out or exited non-zero
};
// Asks the tool for its version (Tool::versionArgs) and so whether it can run at all: a wrapper whose jar is missing
// ("Error: Unable to access jarfile ...", exit 1) is broken, not installed. A tool without versionArgs is never
// broken. Answers are cached per executable (path, modification time and size), so a tool installed, upgraded or
// re-pointed later is asked again; an empty answer or a failed query is not cached.
ToolProbe probeTool(const QString &id);
// probeTool(id).version: "" when unknown, and for a broken tool (never its error message)
QString toolVersion(const QString &id);
QString androidSdk();                     // the Android SDK root, or ""

// Runs a tool for a case and records it: requires the tool; when outDir is given, streams its stdout and stderr to
// outDir/<tool>.stdout.txt and .stderr.txt (whole, whatever their size; a stream the tool left empty leaves no file)
// and fills RunResult::out/err from them up to maxCapture; appends a custody entry {tool, version, command (redacted),
// exit, ms, timed_out, truncated, stdout_bytes, stderr_bytes, ...}.
RunResult runTool(Ctx &ctx, const QString &tool, const QStringList &args, const RunOptions &o = {}, const QString &outDir = {});

// --- panes ------------------------------------------------------------------------------------------------------

// Opens a command in a new nebula pane next to the caller (or in the current tab), for long-running and interactive
// tools (an emulator, mitmdump, a frida session, gdb). argv is quoted for the pane's shell; env holds KEY=VALUE.
// Records it in the case when there is one (credentials masked). Returns the pane id. Throws when nebula is not
// running, and before anything opens when argv, env or cwd cannot be typed safely (see paneCommand).
int openPane(Ctx &ctx, const QStringList &argv, const QString &cwd, const QString &direction = "right", const QStringList &env = {});
// One command line for the pane's shell (POSIX shells, fish, PowerShell, cmd). Throws an Error for a control
// character in argv or env (typed into a shell it would edit or run the line), an env entry that is not NAME=value
// with NAME in [A-Za-z_][A-Za-z0-9_]*, or a program name the shell would not read as one.
QString paneCommand(const QStringList &argv, const QStringList &env = {});
QString paneCommand(const QStringList &argv, const QStringList &env, Platform::ShellKind kind);   // for a given shell

// The text of a file, capped (for tool output files)
QByteArray readCapped(const QString &path, qint64 max = 1 << 20);
// Writes a file (creating folders); throws Error
void writeFile(const QString &path, const QByteArray &data);

} // namespace Fx
