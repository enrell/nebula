#include "platform.h"
#include "settings.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#else
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/prctl.h>
#endif

namespace Platform {

namespace {

// One argument on a Windows command line, the way CommandLineToArgvW and the C runtime read it back.
QString windowsArg(const QString &a) {
    if (!a.isEmpty() && !a.contains(' ') && !a.contains('\t') && !a.contains('"')) return a;
    QString out = "\"";
    int backslashes = 0;
    for (const QChar c : a) {
        if (c == '\\') { ++backslashes; continue; }
        if (c == '"') out += QString(backslashes * 2 + 1, '\\') + '"';
        else out += QString(backslashes, '\\') + c;
        backslashes = 0;
    }
    return out + QString(backslashes * 2, '\\') + '"';
}

// cmd.exe reads a typed line before the program does: it expands %VAR%, and outside "quotes" it acts on & | < > ( )
// and ^. A ^ in front of each of them, the quotes included, keeps cmd.exe out of its quote state altogether, so every
// one of them reaches the program literally (%VAR^% names no variable and stays as typed).
QString cmdEscape(const QString &s) {
    static const QString special = QStringLiteral("()%!^\"<>&|");
    QString out;
    out.reserve(s.size() * 2);
    for (const QChar c : s) {
        if (special.contains(c)) out += '^';
        out += c;
    }
    return out;
}

#ifdef Q_OS_WIN

// Runs after the user's profile (so it wraps whatever prompt the profile set up, oh-my-posh and the like) and puts
// the current directory in front of every prompt as the OSC 9;9 sequence that Windows Terminal and ConEmu use.
const char *kPowerShellHook = R"PS(
$global:__nebulaPrompt = $function:prompt
function global:prompt {
  $loc = $executionContext.SessionState.Path.CurrentLocation
  $mark = ''
  if ($loc.Provider.Name -eq 'FileSystem') { $mark = "$([char]27)]9;9;`"$($loc.ProviderPath)`"$([char]27)\" }
  $mark + (& $global:__nebulaPrompt)
}
)PS";

QString encodedCommand(const QString &script) {
    const QByteArray utf16(reinterpret_cast<const char *>(script.utf16()), qsizetype(script.size() * 2));
    return QString::fromLatin1(utf16.toBase64());
}

// Lets a process created suspended run: QProcess keeps the handle of its first thread to itself, so the threads are
// found by their owner
void resumeProcess(DWORD pid) {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        if (const HANDLE t = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID)) {
            ResumeThread(t);
            CloseHandle(t);
        }
    }
    CloseHandle(snap);
}

#endif

QString baseName(const QString &program) {
    QString n = QFileInfo(program).fileName().toLower();
    for (const char *ext : {".exe", ".cmd", ".bat"})
        if (n.endsWith(ext)) n.chop(int(strlen(ext)));
    return n;
}

} // namespace

QString defaultShell() {
#ifdef Q_OS_WIN
    for (const char *name : {"pwsh", "powershell"}) {
        const QString exe = QStandardPaths::findExecutable(name);
        if (!exe.isEmpty()) return exe;
    }
    return qEnvironmentVariable("COMSPEC", "cmd.exe");
#else
    const QString sh = qEnvironmentVariable("SHELL");
    return sh.isEmpty() ? QString("/bin/sh") : sh;
#endif
}

ShellKind shellKind(const QString &shell) {
    QString s = shell.trimmed();
    if (s.isEmpty()) s = defaultShell();
    // a command line with arguments ("pwsh -NoProfile"); a path with spaces that exists is a path
    if (!QFileInfo(s).isFile()) {
        const QStringList parts = QProcess::splitCommand(s);
        if (!parts.isEmpty()) s = parts.first();
    }
    const QString n = baseName(s);
    if (n == "pwsh" || n == "powershell") return ShellKind::PowerShell;
    if (n == "cmd") return ShellKind::Cmd;
    if (n == "fish") return ShellKind::Fish;
    return ShellKind::Posix;
}

ShellKind paneShellKind() {
    if (Settings::instance()) return shellKind(Settings::instance()->shell());
    // nebula-fx and `nebula mcp` type into the window's panes without owning a Settings: constructing one would
    // save the user's settings on quit, so the setting is read from the file Settings loads, and nothing is written
    QFile f(Settings::path());
    if (!f.open(QIODevice::ReadOnly)) return shellKind({});
    const QJsonValue v = QJsonDocument::fromJson(f.readAll()).object().value("shell");
    return shellKind(v.isString() ? v.toString() : QString());
}

QString shellCommandLine(const QString &shell) {
#ifdef Q_OS_WIN
    const QString wanted = shell.isEmpty() ? defaultShell() : shell;
    // the setting is a path (which may hold spaces) or a command with arguments ("pwsh -NoProfile")
    QStringList parts = QFileInfo(wanted).isFile() ? QStringList{wanted} : QProcess::splitCommand(wanted);
    if (parts.isEmpty()) parts << defaultShell();
    parts[0] = QDir::toNativeSeparators(program(parts[0]));
    if (shellKind(parts[0]) == ShellKind::PowerShell && parts.size() == 1)
        parts << "-NoLogo" << "-NoExit" << "-EncodedCommand" << encodedCommand(QString::fromLatin1(kPowerShellHook));
    QStringList quoted;
    for (const QString &p : std::as_const(parts)) quoted << windowsArg(p);
    return quoted.join(' ');
#else
    return shell.isEmpty() ? defaultShell() : shell;
#endif
}

QString quote(const QString &arg, ShellKind kind) {
    QString r;
    r.reserve(arg.size() + 8);
    switch (kind) {
    case ShellKind::Cmd:
        return cmdEscape(windowsArg(arg));
    case ShellKind::PowerShell:
        // PowerShell ends a single-quoted string at ' and at the typographic quotes U+2018-U+201B; doubling any of
        // them keeps it in the string
        for (const QChar c : arg) {
            r += c;
            if (c == '\'' || (c.unicode() >= 0x2018 && c.unicode() <= 0x201b)) r += c;
        }
        return "'" + r + "'";
    case ShellKind::Fish:
        // inside fish's single quotes only \\ and \' are escapes: a backslash is doubled where it would start one
        // (before \ or ', and at the end, before the closing quote), so "\d" in a regex stays as typed
        for (int i = 0; i < arg.size(); ++i) {
            const QChar c = arg[i];
            if (c == '\'' || (c == '\\' && (i + 1 == arg.size() || arg[i + 1] == '\\' || arg[i + 1] == '\''))) r += '\\';
            r += c;
        }
        return "'" + r + "'";
    case ShellKind::Posix:
        break;
    }
    r = arg;
    r.replace('\'', "'\\''");
    return "'" + r + "'";
}

QString quote(const QString &arg) { return quote(arg, paneShellKind()); }

QString commandLine(const QStringList &argv, ShellKind kind) {
    if (argv.isEmpty()) return {};
    QStringList words;
    const QString &prog = argv.first();
    switch (kind) {
    case ShellKind::PowerShell:
        words << "&" << quote(prog, kind);
        break;
    case ShellKind::Cmd: {
        // in "quotes" cmd.exe leaves & | < > ( ) ^ alone; % and " it would still act on, so those keep the ^ escapes
        static const QString special = QStringLiteral("()^<>&| \t");
        bool needs = prog.isEmpty();
        for (const QChar c : prog) needs = needs || special.contains(c);
        if (prog.contains('%') || prog.contains('"') || prog.contains('!') || prog.endsWith('\\')) words << quote(prog, kind);
        else words << (needs ? "\"" + prog + "\"" : prog);
        break;
    }
    case ShellKind::Fish:
    case ShellKind::Posix:
        words << quote(prog, kind);
        break;
    }
    for (int i = 1; i < argv.size(); ++i) words << quote(argv[i], kind);
    return words.join(' ');
}

bool hasControlChars(const QString &s) {
    for (const QChar c : s) {
        const char16_t u = c.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f)) return true;
    }
    return false;
}

bool isEnvName(const QString &name) {
    if (name.isEmpty() || name[0].isDigit()) return false;
    for (const QChar c : name)
        if (!(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    return true;
}

QString envPrefix(const QList<QPair<QString, QString>> &env, ShellKind kind) {
    if (env.isEmpty()) return {};
    QString out;
    switch (kind) {
    case ShellKind::Posix:
    case ShellKind::Fish: {
        // env(1) is a program, so the variables reach the command only; fish has no VAR=value prefix before 3.1
        QStringList parts{"env"};
        for (const auto &kv : env) parts << quote(kv.first + "=" + kv.second, kind);
        return parts.join(' ') + " ";
    }
    case ShellKind::PowerShell:
        for (const auto &kv : env) out += "$env:" + kv.first + "=" + quote(kv.second, kind) + "; ";
        return out;
    case ShellKind::Cmd:
        // set "NAME=value" takes everything between the first and the last quote
        for (const auto &kv : env) out += "set ^\"" + cmdEscape(kv.first + "=" + kv.second) + "^\" && ";
        return out;
    }
    return out;
}

QString program(const QString &name) {
#ifdef Q_OS_WIN
    if (name.isEmpty() || name.contains('/') || name.contains('\\') || name.contains(':')) return name;
    const QString found = QStandardPaths::findExecutable(name);   // follows PATHEXT: claude.exe, claude.cmd, ...
    return found.isEmpty() ? name : found;
#else
    return name;
#endif
}

#ifdef Q_OS_WIN
namespace {
bool isBatch(const QString &exe) { return exe.endsWith(".cmd", Qt::CaseInsensitive) || exe.endsWith(".bat", Qt::CaseInsensitive); }
// cmd.exe /s /c "<line>" runs the line as if typed: the batch file in plain quotes (cmd.exe needs it as one word to
// find it), every argument escaped as quote() does for cmd panes
QString batchLine(const QString &exe, const QStringList &args) {
    QStringList words{windowsArg(QDir::toNativeSeparators(exe))};
    for (const QString &a : args) words << quote(a, ShellKind::Cmd);
    return "/d /s /c \"" + words.join(' ') + "\"";
}
BOOL WINAPI leaveCtrlToChild(DWORD type) { return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT; }
// What a batch file's %* would hand to cmd.exe a second time unprotected
QString batchProblem(const QStringList &args) {
    for (const QString &a : args) {
        if (a.contains('%') || a.contains('!')) return "an argument holds % or !, which a batch file expands";
        if (a.contains('"') && (a.contains('&') || a.contains('|') || a.contains('<') || a.contains('>') || a.contains('^') || a.contains('(') || a.contains(')')))
            return "an argument holds a quote and one of & | < > ^ ( ), which a batch file would run as a command";
        if (hasControlChars(a)) return "an argument holds a control character, which cmd.exe cannot pass";
    }
    return {};
}
} // namespace
#endif

bool setCommand(QProcess &p, const QString &name, const QStringList &args, QString *error) {
#ifdef Q_OS_WIN
    const QString exe = program(name);
    if (isBatch(exe)) {
        const QString problem = batchProblem(args);
        if (!problem.isEmpty()) {
            if (error) *error = exe + " is a batch file and " + problem;
            return false;
        }
        p.setProgram(qEnvironmentVariable("COMSPEC", "cmd.exe"));
        p.setArguments({});
        p.setNativeArguments(batchLine(exe, args));
        return true;
    }
    p.setProgram(exe);
#else
    Q_UNUSED(error)
    p.setProgram(name);
#endif
    p.setArguments(args);
    return true;
}

int replaceProcess(const QString &name, const QStringList &args, QString *error) {
    std::fflush(stdout);
    std::fflush(stderr);
#ifdef Q_OS_WIN
    const QString exe = program(name);
    QString line;
    if (isBatch(exe)) {
        const QString problem = batchProblem(args);
        if (!problem.isEmpty()) {
            if (error) *error = exe + " is a batch file and " + problem;
            return -1;
        }
        line = windowsArg(QDir::toNativeSeparators(qEnvironmentVariable("COMSPEC", "cmd.exe"))) + " " + batchLine(exe, args);
    } else {
        QStringList words{windowsArg(QDir::toNativeSeparators(exe))};
        for (const QString &a : args) words << windowsArg(a);
        line = words.join(' ');
    }
    std::wstring cmd = line.toStdWString();
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof pi);
    // the standard handles (this console's) are inherited; Qt opens nothing else inheritable
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        if (error) *error = QString("CreateProcess failed (error %1)").arg(GetLastError());
        return -1;
    }
    // Ctrl+C on the console reaches both processes: it is the program's to handle, this one only waits for it
    SetConsoleCtrlHandler(leaveCtrlToChild, TRUE);
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return int(code & 0x7fffffff);
#else
    std::vector<QByteArray> words{QFile::encodeName(name)};
    for (const QString &a : args) words.push_back(a.toLocal8Bit());
    std::vector<char *> argv;
    for (QByteArray &w : words) argv.push_back(w.data());
    argv.push_back(nullptr);
    ::execvp(argv[0], argv.data());
    if (error) *error = QString::fromLocal8Bit(std::strerror(errno));
    return -1;
#endif
}

ProcessTree::ProcessTree(QProcess &process) : m_process(process) {
#ifdef Q_OS_WIN
    // no JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: closing the handle after a normal finish must not end a server the tool
    // started on purpose
    m_job = CreateJobObjectW(nullptr, nullptr);
    if (m_job) process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) { a->flags |= CREATE_SUSPENDED; });
#else
    process.setChildProcessModifier([] {
        // between fork and exec: async-signal-safe calls only
        ::setsid();
#ifdef Q_OS_LINUX
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
    });
#endif
}

ProcessTree::~ProcessTree() {
#ifdef Q_OS_WIN
    if (m_job) CloseHandle(HANDLE(m_job));
#endif
}

void ProcessTree::started() {
    m_pid = m_process.processId();
#ifdef Q_OS_WIN
    if (!m_job || m_pid <= 0) return;
    const HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(m_pid));
    if (!h || !AssignProcessToJobObject(HANDLE(m_job), h)) {
        // kill() then falls back to the direct child
        CloseHandle(HANDLE(m_job));
        m_job = nullptr;
    }
    if (h) CloseHandle(h);
    resumeProcess(DWORD(m_pid));
#endif
}

void ProcessTree::kill(int graceMs) {
#ifdef Q_OS_WIN
    Q_UNUSED(graceMs)   // console tools get no polite signal on Windows
    if (m_job) TerminateJobObject(HANDLE(m_job), 1);
#else
    if (m_pid > 0) {
        // the session's process group has the child's pid as its id (setsid above); SIGTERM first so a capture can
        // flush what it has, then SIGKILL for whatever ignored it or outlived the child
        ::kill(-pid_t(m_pid), SIGTERM);
        m_process.waitForFinished(graceMs);
        ::kill(-pid_t(m_pid), SIGKILL);
    }
#endif
    if (m_process.state() != QProcess::NotRunning) m_process.kill();
    m_process.waitForFinished(3000);
}

void notify(const QString &title, const QString &body) {
#ifdef Q_OS_WIN
    // A toast through Windows PowerShell 5.1, which can reach the Windows Runtime (PowerShell 7 cannot). The text
    // travels in the environment, so nothing needs escaping. The app id is PowerShell's, which Windows knows.
    static const char *script = R"PS(
[Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime] | Out-Null
$xml = [Windows.UI.Notifications.ToastNotificationManager]::GetTemplateContent([Windows.UI.Notifications.ToastTemplateType]::ToastText02)
$text = $xml.GetElementsByTagName('text')
$text.Item(0).AppendChild($xml.CreateTextNode($env:NEBULA_NOTIFY_TITLE)) | Out-Null
$text.Item(1).AppendChild($xml.CreateTextNode($env:NEBULA_NOTIFY_BODY)) | Out-Null
$app = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\WindowsPowerShell\v1.0\powershell.exe'
[Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($app).Show([Windows.UI.Notifications.ToastNotification]::new($xml))
)PS";
    const QString ps = QStandardPaths::findExecutable("powershell");
    if (ps.isEmpty()) return;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("NEBULA_NOTIFY_TITLE", title);
    env.insert("NEBULA_NOTIFY_BODY", body);
    QProcess p;
    p.setProgram(ps);
    p.setArguments({"-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-EncodedCommand", encodedCommand(QString::fromLatin1(script))});
    p.setProcessEnvironment(env);
    p.startDetached();
#else
    QProcess::startDetached("notify-send", {"-a", "nebula", "-i", "utilities-terminal", title, body});
#endif
}

} // namespace Platform

#ifdef Q_OS_WIN
#include <io.h>
bool Platform::syncFile(QFileDevice &f) {
    if (!f.flush()) return false;
    const intptr_t h = _get_osfhandle(f.handle());
    return h != -1 && FlushFileBuffers(reinterpret_cast<HANDLE>(h));
}
#else
bool Platform::syncFile(QFileDevice &f) { return f.flush() && fsync(f.handle()) == 0; }
#endif

#ifdef Q_OS_WIN
QByteArray Platform::readPipedStdin(int) { return {}; }
#else
#include <poll.h>
#include <unistd.h>
QByteArray Platform::readPipedStdin(int timeoutMs) {
    if (isatty(STDIN_FILENO)) return {};
    QByteArray out;
    char buf[4096];
    pollfd p{STDIN_FILENO, POLLIN, 0};
    // payloads are small and written at once; stop at EOF, after 64 KiB, or when nothing comes within the timeout
    while (out.size() < 65536 && poll(&p, 1, timeoutMs) > 0 && (p.revents & (POLLIN | POLLHUP))) {
        const ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        if (n <= 0) break;
        out.append(buf, n);
    }
    return out;
}
#endif

// --- DirHandle ----------------------------------------------------------------------------------------------------

#ifdef Q_OS_WIN
#include <algorithm>
#include <filesystem>
#else
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace Platform {

namespace {

// rel as the names of its folders, or false when one of them would leave the root
bool plainNames(const QString &rel, QStringList *parts) {
    *parts = rel.split('/', Qt::SkipEmptyParts);
    for (const QString &p : std::as_const(*parts))
        if (p == "." || p == ".." || (isWindows && (p.contains('\\') || p.contains(':')))) return false;
    return true;
}

#ifndef Q_OS_WIN
QString errnoText(int e) { return QString::fromLocal8Bit(std::strerror(e)); }

int openFolderAt(int dirfd, const QByteArray &name) { return ::openat(dirfd, name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC); }
#endif

} // namespace

DirHandle::~DirHandle() { close(); }

bool DirHandle::fail(const QString &why) {
    m_error = why;
    return false;
}

#ifndef Q_OS_WIN

void DirHandle::close() {
    if (m_fd >= 0) ::close(m_fd);
    m_fd = -1;
    m_open = false;
}

bool DirHandle::open(const QString &root, const QString &rel, bool make) {
    close();
    m_root = root;
    m_rel = rel;
    m_path = rel.isEmpty() ? root : root + "/" + rel;
    m_status = Status::Failed;
    m_failedAt.clear();
    QStringList parts;
    if (!plainNames(rel, &parts)) {
        m_failedAt = rel;
        m_status = Status::Outside;
        return fail(rel + " leaves the folder it should be in");
    }
    int fd = ::open(QFile::encodeName(root).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return fail("cannot open " + root + ": " + errnoText(errno));
    QString sofar;
    for (const QString &part : std::as_const(parts)) {
        sofar += (sofar.isEmpty() ? QString() : QStringLiteral("/")) + part;
        const QByteArray name = QFile::encodeName(part);
        int next = openFolderAt(fd, name);
        // mkdirat never follows a link at the name it makes (one there, dangling or not, makes it fail), and the
        // folder is then opened without following one: a link that took its place meanwhile is found there
        if (next < 0 && errno == ENOENT && make) {
            if (::mkdirat(fd, name.constData(), 0777) != 0 && errno != EEXIST) {
                const int e = errno;
                ::close(fd);
                m_failedAt = sofar;
                return fail("cannot make the folder " + sofar + ": " + errnoText(e));
            }
            next = openFolderAt(fd, name);
        }
        if (next < 0) {
            const int e = errno;
            struct stat st;
            m_failedAt = sofar;
            if (::fstatat(fd, name.constData(), &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode))
                m_status = S_ISLNK(st.st_mode) ? Status::Link : Status::NotFolder;
            ::close(fd);
            return fail(m_status == Status::Link        ? sofar + " is a link, and nothing is written through a link"
                        : m_status == Status::NotFolder ? sofar + " is in the way and is not a folder"
                                                        : "cannot open " + sofar + ": " + errnoText(e));
        }
        ::close(fd);
        fd = next;
    }
    m_fd = fd;
    m_open = true;
    m_status = Status::Ok;
    m_error.clear();
    return true;
}

bool DirHandle::writeNew(const QString &name, const QByteArray &data, bool readOnly) {
    if (!m_open) return fail("cannot create " + m_path + "/" + name + ": its folder is not open");
    const QByteArray n = QFile::encodeName(name);
    // O_EXCL with O_CREAT never follows a link, dangling or not: anything at the name makes the call fail
    const int f = ::openat(m_fd, n.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (f < 0) {
        const int e = errno;
        return fail("cannot create " + m_path + "/" + name + ": " + errnoText(e) + (kind(name) == Kind::Link ? QStringLiteral(" (a link is there)") : QString()));
    }
    int e = 0;
    for (qsizetype done = 0; done < data.size() && e == 0;) {
        const ssize_t w = ::write(f, data.constData() + done, size_t(data.size() - done));
        if (w > 0) done += w;
        else if (w < 0 && errno == EINTR) continue;
        else e = w < 0 ? errno : EIO;
    }
    // the mode is set on the open file, so nothing at the name is ever changed through a path
    if (e == 0 && readOnly && ::fchmod(f, 0444) != 0) e = errno;
    if (e == 0 && ::fsync(f) != 0) e = errno;
    if (::close(f) != 0 && e == 0) e = errno;
    if (e != 0) {
        ::unlinkat(m_fd, n.constData(), 0);
        return fail("cannot write " + m_path + "/" + name + ": " + errnoText(e));
    }
    return true;
}

bool DirHandle::link(const QString &from, const QString &to) {
    m_noLinks = false;
    if (!m_open) return fail("cannot create " + m_path + "/" + to + ": its folder is not open");
    // link(2) fails on any name that is taken, a link to nowhere included, and never follows one
    if (::linkat(m_fd, QFile::encodeName(from).constData(), m_fd, QFile::encodeName(to).constData(), 0) == 0) return true;
    const int e = errno;
    // FAT and exFAT (which have no symbolic links either), some network shares
    m_noLinks = e == EPERM || e == EOPNOTSUPP || e == ENOSYS;
    return fail("cannot create " + m_path + "/" + to + ": " + (e == EEXIST ? QStringLiteral("something is already there") : errnoText(e)));
}

bool DirHandle::moveNew(const QString &from, const QString &to) {
    if (link(from, to)) {
        remove(from);
        return true;
    }
    if (!m_noLinks) return false;
    // without hard links: the name is checked to be free and the file moved there; a rename replaces a link
    // instead of following it
    if (kind(to) != Kind::None) return fail("cannot create " + m_path + "/" + to + ": something is already there");
    return rename(from, to);
}

bool DirHandle::rename(const QString &from, const QString &to) {
    if (!m_open) return fail("cannot write " + m_path + "/" + to + ": its folder is not open");
    if (::renameat(m_fd, QFile::encodeName(from).constData(), m_fd, QFile::encodeName(to).constData()) == 0) return true;
    return fail("cannot write " + m_path + "/" + to + ": " + errnoText(errno));
}

bool DirHandle::remove(const QString &name) {
    if (!m_open) return false;
    return ::unlinkat(m_fd, QFile::encodeName(name).constData(), 0) == 0;
}

DirHandle::Kind DirHandle::kind(const QString &name) const {
    struct stat st;
    if (!m_open || ::fstatat(m_fd, QFile::encodeName(name).constData(), &st, AT_SYMLINK_NOFOLLOW) != 0) return Kind::None;
    if (S_ISLNK(st.st_mode)) return Kind::Link;
    if (S_ISREG(st.st_mode)) return Kind::File;
    if (S_ISDIR(st.st_mode)) return Kind::Folder;
    return Kind::Other;
}

bool DirHandle::sync() { return m_open && ::fsync(m_fd) == 0; }

bool DirHandle::stillThere() const {
    if (!m_open) return false;
    DirHandle again;
    if (!again.open(m_root, m_rel, false)) return false;
    struct stat a, b;
    return ::fstat(m_fd, &a) == 0 && ::fstat(again.m_fd, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

#else

// Windows: each folder from the root down is opened without following a link (FILE_FLAG_OPEN_REPARSE_POINT: a
// symbolic link or junction is opened itself, and refused) and held open without FILE_SHARE_DELETE until close(), so
// Windows refuses to move, rename or delete any of them meanwhile: no folder on the way can be swapped for a link
// while the handle is open. Names inside are then used by path, which stays where it was. A new file is made with
// CREATE_NEW and FILE_FLAG_OPEN_REPARSE_POINT, so a link at the name, a dangling one included, makes it fail instead
// of creating the file where the link leads.

namespace {
bool isLinkPath(const QString &p) {
    const QFileInfo fi(p);
    return fi.isSymLink() || fi.isJunction();
}
std::filesystem::path fsPath(const QString &p) { return std::filesystem::path(p.toStdU16String()); }
QString fsError(const std::error_code &ec) { return QString::fromLocal8Bit(ec.message()); }
const wchar_t *wide(const QString &native) { return reinterpret_cast<const wchar_t *>(native.utf16()); }
// Windows lets another program hold a file open for a moment so that it cannot be replaced or removed (an antivirus
// or the search indexer reading a file just written): such a step is tried again, for a little over a second
template <typename Step>
bool retryBusy(Step step, std::error_code &ec) {
    for (DWORD wait = 5;; wait *= 2) {
        ec.clear();
        step(ec);
        if (!ec) return true;
        const int e = ec.value();
        if ((e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION) || wait > 640) return false;
        Sleep(wait);
    }
}
// A folder opened as it is (not followed when it is a link, unless follow), shared for reading and writing only
HANDLE openFolder(const QString &path, bool follow) {
    const QString native = QDir::toNativeSeparators(path);
    return CreateFileW(wide(native), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr);
}
} // namespace

void DirHandle::close() {
    for (void *h : std::as_const(m_pins)) CloseHandle(h);
    m_pins.clear();
    m_open = false;
}

bool DirHandle::open(const QString &root, const QString &rel, bool make) {
    close();
    m_root = root;
    m_rel = rel;
    m_path = rel.isEmpty() ? root : root + "/" + rel;
    m_status = Status::Failed;
    m_failedAt.clear();
    QStringList parts;
    if (!plainNames(rel, &parts)) {
        m_failedAt = rel;
        m_status = Status::Outside;
        return fail(rel + " leaves the folder it should be in");
    }
    // the root as it is: a link above or at it is where the root lives
    HANDLE h = openFolder(root, true);
    if (h == INVALID_HANDLE_VALUE || !QFileInfo(root).isDir()) {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        return fail("cannot open " + root + ": it is not a folder");
    }
    m_pins << h;
    QString walk = root, sofar;
    for (const QString &part : std::as_const(parts)) {
        walk += '/' + part;
        sofar += (sofar.isEmpty() ? QString() : QStringLiteral("/")) + part;
        m_failedAt = sofar;
        if (!isLinkPath(walk) && !QFileInfo::exists(walk)) {
            if (!make) {
                close();
                return fail("cannot open " + sofar + ": it does not exist");
            }
            CreateDirectoryW(wide(QDir::toNativeSeparators(walk)), nullptr);
        }
        h = openFolder(walk, false);
        BY_HANDLE_FILE_INFORMATION info{};
        const bool known = h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &info);
        if (known && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            CloseHandle(h);
            close();
            m_status = Status::Link;
            return fail(sofar + " is a link, and nothing is written through a link");
        }
        if (known && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            CloseHandle(h);
            close();
            m_status = Status::NotFolder;
            return fail(sofar + " is in the way and is not a folder");
        }
        if (!known) {
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            close();
            if (isLinkPath(walk)) {
                m_status = Status::Link;
                return fail(sofar + " is a link, and nothing is written through a link");
            }
            if (QFileInfo::exists(walk) && !QFileInfo(walk).isDir()) {
                m_status = Status::NotFolder;
                return fail(sofar + " is in the way and is not a folder");
            }
            return fail(QFileInfo::exists(walk) ? "cannot open the folder " + sofar : "cannot make the folder " + sofar);
        }
        m_pins << h;
    }
    m_failedAt.clear();
    m_canonical = QFileInfo(m_path).canonicalFilePath();
    m_open = true;
    m_status = Status::Ok;
    m_error.clear();
    return true;
}

bool DirHandle::writeNew(const QString &name, const QByteArray &data, bool readOnly) {
    if (!m_open) return fail("cannot create " + m_path + "/" + name + ": its folder is not open");
    const QString p = m_path + "/" + name;
    const HANDLE h = CreateFileW(wide(QDir::toNativeSeparators(p)), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return fail("cannot create " + p + ": " + qt_error_string(int(e)) + (isLinkPath(p) ? QStringLiteral(" (a link is there)") : QString()));
    }
    qsizetype done = 0;
    bool ok = true;
    DWORD e = 0;
    while (ok && done < data.size()) {
        DWORD wrote = 0;
        const DWORD chunk = DWORD(std::min<qsizetype>(data.size() - done, 1 << 30));
        ok = WriteFile(h, data.constData() + done, chunk, &wrote, nullptr) && wrote > 0;
        if (!ok) e = GetLastError();
        done += wrote;
    }
    if (ok && !FlushFileBuffers(h)) {
        ok = false;
        e = GetLastError();
    }
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(wide(QDir::toNativeSeparators(p)));
        return fail("cannot write " + p + ": " + qt_error_string(int(e)));
    }
    if (readOnly && !QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther)) {
        DeleteFileW(wide(QDir::toNativeSeparators(p)));
        return fail("cannot make " + p + " read-only");
    }
    return true;
}

bool DirHandle::link(const QString &from, const QString &to) {
    m_noLinks = false;
    if (!m_open) return fail("cannot create " + m_path + "/" + to + ": its folder is not open");
    std::error_code ec;
    // CreateHardLink fails on any name that is taken, a link to nowhere included, and never follows one
    std::filesystem::create_hard_link(fsPath(m_path + "/" + from), fsPath(m_path + "/" + to), ec);
    if (!ec) return true;
    m_noLinks = ec == std::errc::operation_not_permitted || ec == std::errc::operation_not_supported || ec == std::errc::function_not_supported;
    return fail("cannot create " + m_path + "/" + to + ": " + (kind(to) != Kind::None ? QStringLiteral("something is already there") : fsError(ec)));
}

bool DirHandle::moveNew(const QString &from, const QString &to) {
    if (link(from, to)) {
        remove(from);
        return true;
    }
    if (!m_noLinks) return false;
    if (kind(to) != Kind::None) return fail("cannot create " + m_path + "/" + to + ": something is already there");
    return rename(from, to);
}

bool DirHandle::rename(const QString &from, const QString &to) {
    if (!m_open) return fail("cannot write " + m_path + "/" + to + ": its folder is not open");
    const QString target = m_path + "/" + to;
    // MoveFileEx does not replace a read-only file: it is made writable first, and read-only again if the rename fails
    const bool readOnlyTarget = kind(to) == Kind::File && !QFileInfo(target).isWritable();
    if (readOnlyTarget) QFile::setPermissions(target, QFile::permissions(target) | QFileDevice::WriteOwner);
    std::error_code ec;
    // MoveFileEx: one step, and a link at the name is what gets replaced
    if (retryBusy([&](std::error_code &e) { std::filesystem::rename(fsPath(m_path + "/" + from), fsPath(target), e); }, ec)) return true;
    if (readOnlyTarget) QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return fail("cannot write " + target + ": " + fsError(ec));
}

bool DirHandle::remove(const QString &name) {
    if (!m_open) return false;
    const QString p = m_path + "/" + name;
    // a read-only file is not removed on Windows; a link is removed itself, never what it leads to
    if (kind(name) == Kind::File) QFile::setPermissions(p, QFile::permissions(p) | QFileDevice::WriteOwner);
    std::error_code ec;
    bool removed = false;
    retryBusy([&](std::error_code &e) { removed = std::filesystem::remove(fsPath(p), e); }, ec);
    return removed && !ec;
}

DirHandle::Kind DirHandle::kind(const QString &name) const {
    if (!m_open) return Kind::None;
    const QString p = m_path + "/" + name;
    const QFileInfo fi(p);
    if (fi.isSymLink() || fi.isJunction()) return Kind::Link;
    if (!fi.exists()) return Kind::None;
    if (fi.isDir()) return Kind::Folder;
    if (fi.isFile()) return Kind::File;
    return Kind::Other;
}

bool DirHandle::sync() { return m_open; }

bool DirHandle::stillThere() const {
    if (!m_open) return false;
    DirHandle again;
    return again.open(m_root, m_rel, false) && !m_canonical.isEmpty() && QFileInfo(m_path).canonicalFilePath() == m_canonical;
}

#endif

} // namespace Platform
