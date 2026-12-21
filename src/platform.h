#pragma once
#include <QByteArray>
#include <QFileDevice>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

class QProcess;

// What differs between Linux and Windows for the rest of the code: which shell panes run and how to quote for it,
// how a program name becomes a file, how to end a process with everything it started, and how to raise a desktop
// notification.
namespace Platform {

#ifdef Q_OS_WIN
inline constexpr bool isWindows = true;
#else
inline constexpr bool isWindows = false;
#endif

// Fish has its own kind: inside its single quotes \\ and \' are escapes, so POSIX quoting does not hold there.
enum class ShellKind { Posix, Fish, PowerShell, Cmd };

// The shell for a pane when the settings name none: $SHELL (/bin/sh without it); on Windows PowerShell 7 if
// installed, else Windows PowerShell, else cmd.exe.
QString defaultShell();

// What the pty host runs for `shell` (empty = the default). Unix: the shell's path. Windows: a complete command
// line. A PowerShell without arguments also gets a small prompt hook that reports its working directory, because
// PowerShell's `cd` does not change the process's directory, which is the only place nebula could read it from.
QString shellCommandLine(const QString &shell);

// The kind of a shell setting: a path, or a command line whose first word is the shell ("pwsh -NoProfile")
ShellKind shellKind(const QString &shell);
// The kind of the shell panes run: the setting, else the default. A process without a Settings object (nebula-fx,
// `nebula mcp`) reads the "shell" key of nebula's settings.json itself, read-only.
ShellKind paneShellKind();

// One argument for the pane's shell, always quoted: 'single quotes' for POSIX shells, fish (with \\ and \' escaped)
// and PowerShell (every quote character it knows, typographic ones included, doubled); for cmd.exe the argument as
// the C runtime reads it back, with every character cmd.exe treats specially escaped by ^. None of these survive a
// control character typed into the shell: check hasControlChars() first.
QString quote(const QString &arg);
QString quote(const QString &arg, ShellKind kind);
// A command typed into a shell of `kind`: the program and its arguments, each quoted as quote() does. A quoted
// program name is a string to PowerShell, not a command, so there it is called with & ('prog' 'a' prints, & 'prog'
// 'a' runs); cmd.exe finds its program by the first word as it reads it, so there the program is in plain "quotes"
// (when it needs any) rather than escaped with ^, which would split a path with a space.
QString commandLine(const QStringList &argv, ShellKind kind);

// True when s holds a character a terminal turns into a key press instead of text: the C0 controls U+0000-U+001F
// (newline and tab among them), DEL and the C1 controls U+0080-U+009F. Typed into a shell they edit or end the
// command line (Ctrl-U erases an open quote, Enter runs what is there), so nothing with them may be typed.
bool hasControlChars(const QString &s);
// A name every shell accepts as an environment variable: [A-Za-z_][A-Za-z0-9_]*
bool isEnvName(const QString &name);
// What goes in front of a command typed into a shell of `kind` to give it these variables: "env 'A=1' " (POSIX,
// fish), "$env:A='1'; " (PowerShell), "set ^"A=1^" && " (cmd). The caller has checked the names (isEnvName) and the
// values (hasControlChars). Empty for no variables.
QString envPrefix(const QList<QPair<QString, QString>> &env, ShellKind kind);

// A bare program name resolved to its file, so QProcess can start things the system finds by other rules (on
// Windows: claude -> C:/.../claude.cmd). Names with a path, and names that are not found, come back unchanged.
QString program(const QString &name);

// Sets p up to run `name` (resolved with program()) with exactly these arguments. On Windows a batch file (an npm
// shim such as opencode.cmd) runs through cmd.exe, each argument escaped for it as quote() does for cmd panes; the
// shim then reads its arguments (%*) through cmd.exe once more, where a quote inside an argument can expose & | < >
// to it, so such arguments, and % or !, are refused for a batch file: false and *error.
bool setCommand(QProcess &p, const QString &name, const QStringList &args, QString *error = nullptr);

// Runs `name` with `args` in place of this process, on the same terminal. POSIX: exec, so the pane's foreground
// program becomes that program; returns only when it could not be started. Windows has no exec: the program runs on
// this console while this process waits (leaving Ctrl+C to the program) and returns the program's exit code, which
// the caller exits with (a batch file takes the arguments setCommand takes). -1 and *error when it could not start.
int replaceProcess(const QString &name, const QStringList &args, QString *error);

// Keeps a process together with everything it starts, so that a timeout can end all of it, including a wrapper
// script's children (Ghidra's analyzeHeadless runs java without exec). POSIX: the child leads a session of its own
// (so it has no controlling terminal) and, on Linux, gets SIGKILL when the thread that started it ends. Windows: it
// runs in a job object (created suspended until it is in the job, so nothing it starts can escape). Only a timeout
// ends the tree: a server a tool leaves running on purpose (the adb daemon) keeps running after a normal finish.
//   ProcessTree tree(p); p.start(); if (p.waitForStarted()) tree.started(); ...; tree.kill();
class ProcessTree {
public:
    explicit ProcessTree(QProcess &process);   // before process.start()
    ~ProcessTree();
    ProcessTree(const ProcessTree &) = delete;
    ProcessTree &operator=(const ProcessTree &) = delete;
    void started();                            // once the process runs (Windows: puts it in the job and lets it go)
    // Ends the tree: SIGTERM to the session, up to graceMs for it to go, then SIGKILL to whatever is left;
    // TerminateJobObject on Windows. Returns when the direct child is gone (or after a few seconds).
    void kill(int graceMs = 1500);

private:
    QProcess &m_process;
    qint64 m_pid = 0;
    void *m_job = nullptr;   // Windows: the job object's HANDLE
};

// Pushes what was written to f down to the disk (fsync, FlushFileBuffers), so an entry that was reported as written
// survives a power loss. False when the system refuses.
bool syncFile(QFileDevice &f);

// A folder below a root, opened so that what is written in it cannot be led out of it by a link. POSIX: the root is
// opened, then each folder on the way with openat(O_DIRECTORY | O_NOFOLLOW) (made with mkdirat when asked), and every
// name in the folder is created, linked, renamed and removed through the handle of the folder that was opened
// (openat with O_CREAT | O_EXCL | O_NOFOLLOW, linkat, renameat, unlinkat). A folder on the way that is swapped for a
// link after it was opened changes nothing: the names stay in the folder that was checked. Windows keeps the
// behaviour it had: the folders on the way are checked for links (symbolic links and junctions) when the handle is
// opened, and the files are then written by path, so a folder swapped for a link between that check and a write is
// not caught there; callers check again afterwards (stillThere) and take back what they wrote.
//   DirHandle d; if (!d.open(root, "reports/sub", true)) ...; d.writeNew(".x.part", data); d.rename(".x.part", "x");
class DirHandle {
public:
    enum class Status { Ok, Link, NotFolder, Outside, Failed };
    enum class Kind { None, File, Folder, Link, Other };

    DirHandle() = default;
    ~DirHandle();
    DirHandle(const DirHandle &) = delete;
    DirHandle &operator=(const DirHandle &) = delete;

    // Opens root/rel. rel holds plain names separated by '/' ("" is root itself); "." and ".." are refused. root is
    // opened as it is (links above it are where the root lives, not something written through). make: folders that
    // are missing are made, one at a time. False when it cannot: status() says why (Link: a component is a link,
    // a dangling one included; NotFolder: something else is in the way; Outside: rel leaves root) and failedAt()
    // names the component, relative to root.
    bool open(const QString &root, const QString &rel, bool make);
    void close();
    bool isOpen() const { return m_open; }
    Status status() const { return m_status; }
    QString failedAt() const { return m_failedAt; }
    QString error() const { return m_error; }   // why the last call failed, one line
    QString path() const { return m_path; }     // root/rel, for messages

    // Creates name exclusively (anything there, a link to nowhere included, makes it fail, so nothing is ever written
    // through a link), writes data and syncs it to disk. readOnly: read-only for everyone (0444). On failure nothing
    // is left at name.
    bool writeNew(const QString &name, const QByteArray &data, bool readOnly = false);
    // A second name `to` for the file `from` (a hard link), only when nothing has that name; `from` stays.
    // linksUnsupported() then tells a file system without hard links from a name that is taken.
    bool link(const QString &from, const QString &to);
    bool linksUnsupported() const { return m_noLinks; }
    // Gives the file `from` the name `to` only when nothing has that name (a link to nowhere counts): a second name
    // made in one step, then `from` removed, so the file appears under its name whole or not at all. Without hard
    // links: moved there when the name is free.
    bool moveNew(const QString &from, const QString &to);
    // Renames `from` to `to` in one step, replacing what is at `to` (a link there is replaced, never followed)
    bool rename(const QString &from, const QString &to);
    bool remove(const QString &name);
    // What is at name, without following a link
    Kind kind(const QString &name) const;
    // Pushes the folder's names to disk (fsync on the folder), so a rename survives a power loss; true on Windows
    bool sync();
    // Whether root/rel, walked again without following links, still leads to this folder
    bool stillThere() const;

private:
    bool fail(const QString &why);
    QString m_root, m_rel, m_path, m_failedAt, m_error, m_canonical;
    Status m_status = Status::Failed;
    bool m_open = false, m_noLinks = false;
    int m_fd = -1;          // POSIX: the folder's descriptor
    QList<void *> m_pins;   // Windows: the folders from the root down, held open so none can be moved or deleted
};

// What a hook handed this process on stdin (an agent's JSON payload), read for at most `timeoutMs`. Empty when stdin
// is a terminal or nothing arrives. Windows: always empty (its hooks pass nothing on stdin that nebula uses).
QByteArray readPipedStdin(int timeoutMs);

// A desktop notification (notify-send, a toast on Windows)
void notify(const QString &title, const QString &body);

} // namespace Platform
