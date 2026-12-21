#include "runner.h"
#include "case.h"
#include "patterns.h"
#include "platform.h"
#include "paths.h"
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMutex>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <QTimeZone>
#include <QVersionNumber>
#include <algorithm>

namespace Fx {

namespace {

// A word a POSIX shell or fish reads literally without quotes. Not at its start: '=' (zsh expands =cmd to a path)
// and '%' (fish expands %self to its pid).
bool plainWord(const QString &s) {
    static const QRegularExpression plain("^[A-Za-z0-9_@+:,./-][A-Za-z0-9_@%+=:,./-]*$");
    return !s.isEmpty() && plain.match(s).hasMatch();
}

QString posixQuote(const QString &s) { return plainWord(s) ? s : Platform::quote(s, Platform::ShellKind::Posix); }

// for error messages: control characters made visible, credentials masked, long values cut
QString visible(const QString &s, int maxChars = 200) {
    QString out;
    for (const QChar c : s) {
        const char16_t u = c.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f)) out += QString("\\x%1").arg(uint(u), 2, 16, QChar('0'));
        else out += c;
    }
    out = Patterns::redactText(out);
    return out.size() > maxChars ? out.left(maxChars) + "…" : out;
}

// where a pane's shell has to go before the command: the shell's own cd, quoted for it
QString cdCommand(const QString &dir, Platform::ShellKind kind) {
    const QString d = dir.startsWith('-') ? "./" + dir : dir;   // never an option of cd
    switch (kind) {
    case Platform::ShellKind::Cmd: return "cd /d " + Platform::quote(d, kind) + " && ";
    // Set-Location -Path would read [ ] in a folder name as a wildcard
    case Platform::ShellKind::PowerShell: return "Set-Location -LiteralPath " + Platform::quote(d, kind) + "; ";
    case Platform::ShellKind::Posix:
    case Platform::ShellKind::Fish: break;
    }
    return "cd " + (plainWord(d) ? d : Platform::quote(d, kind)) + "; ";
}

} // namespace

QString commandLine(const QString &program, const QStringList &args) {
    QStringList parts;
    for (const QString &a : Patterns::redactArgv(QStringList{program} + args)) parts << posixQuote(a);
    return parts.join(' ');
}

QStringList redactEnv(const QStringList &env) {
    QStringList out;
    for (const QString &kv : env) {
        const int eq = int(kv.indexOf('='));
        if (eq <= 0) out << Patterns::redactText(kv);
        else if (Patterns::sensitiveName(kv.left(eq))) out << kv.left(eq + 1) + (eq + 1 < kv.size() ? Patterns::mask(kv.mid(eq + 1)) : QString());
        else out << kv.left(eq + 1) + Patterns::redactText(kv.mid(eq + 1));
    }
    return out;
}

QString RunResult::commandLine() const { return Fx::commandLine(program, args); }

QString RunResult::errText(int maxChars) const {
    if (!error.isEmpty()) return scrubPaths(error, keepPaths);
    QString t = QString::fromUtf8(err).trimmed();
    if (t.isEmpty()) t = QString::fromUtf8(out).trimmed();
    if (timedOut) t = "timed out after " + QString::number(ms / 1000) + " s. " + t;
    if (t.size() > maxChars) t = "…" + t.right(maxChars);
    return scrubPaths(t, keepPaths);
}

QString toolLocale() {
    // glibc keeps C.UTF-8 as a folder (Debian, Fedora, Arch) or in the archive under that name
    static const QString locale = [] {
        for (const char *d : {"/usr/lib/locale/C.utf8", "/usr/lib/locale/C.UTF-8", "/usr/lib64/locale/C.utf8"})
            if (QFileInfo(QString::fromLatin1(d)).isDir()) return QStringLiteral("C.UTF-8");
        QFile archive("/usr/lib/locale/locale-archive");
        if (archive.open(QIODevice::ReadOnly)) {
            // the archive's name table is near its start; a bounded read is enough to find "C.utf8"
            const QByteArray head = archive.read(1 << 20);
            if (head.contains(QByteArrayLiteral("C.utf8")) || head.contains(QByteArrayLiteral("C.UTF-8"))) return QStringLiteral("C.UTF-8");
        }
        return QStringLiteral("C");
    }();
    return locale;
}

QString scrubPaths(const QString &text, const QStringList &keep) {
    if (!text.contains('/') && !text.contains('\\')) return text;
    // a path starts a word (after a space, a quote, '=', '(', ':' not followed by "//"); a URL's path is not one. A
    // Windows path has either separator: Qt writes C:/Users/..., Windows C:\Users\...
    static const QRegularExpression re("(?<![\\w.~/\\\\:-])(~?/[^\\s'\"`<>|;,(){}\\[\\]]+|[A-Za-z]:[\\\\/][^\\s'\"`<>|;,(){}\\[\\]]+)"
                                       "|(?<=[\\w-]:)(/[^/\\s'\"`<>|;,(){}\\[\\]][^\\s'\"`<>|;,(){}\\[\\]]*)");
    static const QStringList system{"/usr/", "/etc/", "/dev/", "/proc/", "/sys/", "/bin/", "/sbin/", "/lib/", "/lib32/", "/lib64/"};
    QStringList kept;
    for (const QString &k : keep) {
        if (k.isEmpty()) continue;
        kept << QDir::cleanPath(QDir::fromNativeSeparators(k));
    }
    const QString home = Paths::home();
    QString out;
    int pos = 0;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const int g = m.capturedLength(1) > 0 ? 1 : 2;
        QString p = m.captured(g);
        // the punctuation that ends a sentence or a message is not part of the path
        int len = int(p.size());
        while (len > 1 && QStringLiteral(".:!?").contains(p[len - 1])) --len;
        p.truncate(len);
        if (p.size() < 2) continue;
        QString full = p.startsWith(QLatin1String("~/")) ? home + p.mid(1) : p;
        full = QDir::cleanPath(QDir::fromNativeSeparators(full));
        bool keepIt = false;
        for (const QString &s : system) keepIt |= full.startsWith(s);
        // /dev/shm and /dev/mqueue hold files of anyone's making, not devices
        if (full.startsWith(QLatin1String("/dev/shm/")) || full.startsWith(QLatin1String("/dev/mqueue/"))) keepIt = false;
        // Windows paths name the same file in any case
        const Qt::CaseSensitivity cs = Platform::isWindows ? Qt::CaseInsensitive : Qt::CaseSensitive;
        for (const QString &k : std::as_const(kept)) keepIt |= full.compare(k, cs) == 0 || full.startsWith(k + "/", cs);
        if (keepIt) continue;
        out += QStringView(text).mid(pos, m.capturedStart(g) - pos);
        out += QStringLiteral("<path>");
        pos = int(m.capturedStart(g)) + len;
    }
    if (pos == 0) return text;
    out += QStringView(text).mid(pos);
    return out;
}

RunResult run(const QString &program, const QStringList &args, const RunOptions &o) {
    RunResult r;
    r.program = program;
    r.args = args;
    QProcess p;
    p.setProgram(Platform::program(program));
    p.setArguments(args);
    if (!o.cwd.isEmpty()) p.setWorkingDirectory(o.cwd);
    // the same messages, dates and orders on every examiner's machine: tools read LC_ALL before LANG and LC_*, and
    // GNU gettext reads LANGUAGE before LC_ALL
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("LC_ALL", toolLocale());
    env.insert("TZ", "UTC");
    env.remove("LANGUAGE");
    for (const QString &kv : o.env) env.insert(kv.section('=', 0, 0), kv.section('=', 1));
    p.setProcessEnvironment(env);
    r.locale = env.value("LC_ALL");
    r.tz = env.value("TZ");
    // what errText may show of paths: the tool's own, and the case it works in
    r.keepPaths << program << Platform::program(program);
    for (const QString &d : {o.cwd, o.stdoutFile.isEmpty() ? QString() : QFileInfo(o.stdoutFile).absolutePath(),
                             o.stderrFile.isEmpty() ? QString() : QFileInfo(o.stderrFile).absolutePath()}) {
        if (d.isEmpty()) continue;
        const QString root = Case::locate(d);
        if (!root.isEmpty() && !r.keepPaths.contains(root)) r.keepPaths << root;
    }
    if (!o.stdoutFile.isEmpty()) {
        QDir().mkpath(QFileInfo(o.stdoutFile).absolutePath());
        p.setStandardOutputFile(o.stdoutFile);
    }
    if (!o.stderrFile.isEmpty()) {
        QDir().mkpath(QFileInfo(o.stderrFile).absolutePath());
        p.setStandardErrorFile(o.stderrFile);
    }
    Platform::ProcessTree tree(p);
    QElapsedTimer t;
    t.start();
    p.start();
    if (!p.waitForStarted(15000)) {
        r.error = "cannot start " + program + ": " + p.errorString();
        return r;
    }
    tree.started();
    r.started = true;
    if (!o.input.isEmpty()) p.write(o.input);
    p.closeWriteChannel();
    // keep at most maxCapture of each stream, but count all of it
    const auto take = [&](QByteArray &into, const QByteArray &chunk, qint64 &bytes) {
        bytes += chunk.size();
        const qint64 room = o.maxCapture - into.size();
        if (chunk.size() <= room) into += chunk;
        else {
            if (room > 0) into += chunk.left(room);
            r.truncated = true;
        }
    };
    // read as it comes so a chatty tool never fills the pipe
    while (!p.waitForFinished(200)) {
        if (o.timeoutMs > 0 && t.elapsed() > o.timeoutMs) {
            if (o.timeoutEndsRun) r.stoppedAtTimeout = true;
            else r.timedOut = true;
            tree.kill();
            break;
        }
        if (p.state() == QProcess::NotRunning) break;
        take(r.out, p.readAllStandardOutput(), r.outBytes);
        take(r.err, p.readAllStandardError(), r.errBytes);
    }
    take(r.out, p.readAllStandardOutput(), r.outBytes);
    take(r.err, p.readAllStandardError(), r.errBytes);
    if (!o.stdoutFile.isEmpty()) r.outBytes = QFileInfo(o.stdoutFile).size();
    if (!o.stderrFile.isEmpty()) r.errBytes = QFileInfo(o.stderrFile).size();
    r.ms = t.elapsed();
    if (r.stoppedAtTimeout) {
        r.exitCode = 0;   // ended where it was meant to; the signal that ended it says nothing about the tool
    } else if (!r.timedOut) {
        if (p.exitStatus() == QProcess::CrashExit) r.error = program + " crashed: " + QString::fromUtf8(r.err).trimmed().right(500);
        r.exitCode = p.exitCode();
    }
    return r;
}

// --- tools ------------------------------------------------------------------------------------------------------

namespace {

// The methods that run each tool (Tool::methods): toolkit.doctor shows them, team.context tells an agent which of its
// methods a missing tool stops
struct ToolUse {
    const char *tool;
    const char *methods;      // space-separated; "?": works without it
    const char *when = "";    // when the methods need it, if not always
};
const ToolUse kToolUses[] = {
    {"adb", "android.devices android.packages android.pull_apk android.pull android.logcat android.screenshot android.shell android.components "
            "android.install android.install_ca emulator.stop frida.server native.lldb"},
    {"apktool", "apk.decode"},
    {"jadx", "apk.decompile"},
    {"java", "apk.decode apk.decompile"},
    {"apksigner", "apk.triage?"},
    {"aapt2", "android.install? apk.triage?"},
    {"apkanalyzer", "android.install?"},
    {"unzip", "apk.triage?"},
    {"emulator", "emulator.start emulator.list?"},
    {"avdmanager", "emulator.create"},
    {"qemu-system-x86_64", "qemu.start", " for x86-64 images"},
    {"qemu-system-aarch64", "qemu.start", " for ARM64 images"},
    {"qemu-img", "qemu.start"},
    {"frida", "frida.run frida.server"},
    {"frida-ps", "frida.ps"},
    {"frida-trace", "frida.trace"},
    {"frida-ls-devices", "frida.devices"},
    {"mitmdump", "proxy.start"},
    {"openssl", "android.install_ca proxy.ca?"},
    {"curl", "web.acquire"},
    {"gdb", "native.gdb"},
    {"lldb", "native.lldb"},
    {"rizin", "native.rizin"},
    {"ghidra", "native.ghidra"},
    {"yara", "native.yara"},
    {"rz-bin", "native.triage?"},
    {"binwalk", "native.triage?"},
    {"file", "native.triage?"},
    {"strings", "native.triage?"},
    {"ss", "native.gdb?"},
};

// A tool as tools() lists it: Tool without what kToolUses adds
struct ToolEntry {
    QString id;
    QStringList names;
    QString category;
    QString purpose;
    QStringList versionArgs;
    QString install;
};

QList<Tool> withMethods(std::initializer_list<ToolEntry> entries) {
    QList<Tool> t;
    for (const ToolEntry &e : entries) {
        Tool tool;
        tool.id = e.id;
        tool.names = e.names;
        tool.category = e.category;
        tool.purpose = e.purpose;
        tool.versionArgs = e.versionArgs;
        tool.install = e.install;
        for (const ToolUse &u : kToolUses)
            if (e.id == QLatin1String(u.tool)) {
                tool.methods = QString::fromLatin1(u.methods).split(' ', Qt::SkipEmptyParts);
                tool.methodsWhen = QString::fromLatin1(u.when);
            }
        t << tool;
    }
    return t;
}

}   // namespace

const QList<Tool> &tools() {
    static const QList<Tool> t = withMethods({
        // Android
        {"adb", {"adb"}, "android", "Android Debug Bridge: devices, packages, files, logcat, port forwarding", {"version"},
         "Arch: pacman -S android-tools · or Android SDK platform-tools (sdkmanager platform-tools)"},
        {"apktool", {"apktool"}, "android", "decodes AndroidManifest.xml, resources and smali from an APK", {"--version"},
         "Arch (AUR): android-apktool · https://apktool.org"},
        {"jadx", {"jadx"}, "android", "decompiles DEX bytecode to Java sources", {"--version"},
         "Arch: pacman -S jadx · https://github.com/skylot/jadx/releases"},
        {"apksigner", {"apksigner"}, "android", "verifies APK signature schemes and prints the signer certificates", {"--version"},
         "Android SDK build-tools (sdkmanager \"build-tools;36.0.0\")"},
        {"aapt2", {"aapt2"}, "android", "dumps package badging, permissions and resources", {"version"},
         "Android SDK build-tools (sdkmanager \"build-tools;36.0.0\")"},
        {"apkanalyzer", {"apkanalyzer"}, "android", "APK size, manifest and DEX references from the SDK", {},
         "Android SDK cmdline-tools (sdkmanager \"cmdline-tools;latest\")"},
        // run by the agents on the DEX files of a decoded copy (apk.decode), never on the original: what jadx's Java hides
        // (the class, method and string tables as the file holds them, with offsets) without a parser of their own
        {"dexdump", {"dexdump"}, "android", "lists a DEX file's classes, methods, fields and strings as stored (dexdump -d, -f, -h)", {},
         "Android SDK build-tools (sdkmanager \"build-tools;36.0.0\")"},
        {"scrcpy", {"scrcpy"}, "android", "shows and controls a device screen", {"--version"}, "Arch: pacman -S scrcpy"},
        // emulation
        {"emulator", {"emulator"}, "emulation", "Android Emulator (QEMU) running AVDs, with -tcpdump, -http-proxy and a gdbstub", {"-version"},
         "Android SDK: sdkmanager emulator"},
        {"avdmanager", {"avdmanager"}, "emulation", "creates and lists Android Virtual Devices", {},
         "Android SDK cmdline-tools (sdkmanager \"cmdline-tools;latest\")"},
        {"sdkmanager", {"sdkmanager"}, "emulation", "installs SDK packages and emulator system images", {"--version"},
         "Android SDK cmdline-tools: https://developer.android.com/studio#command-line-tools-only"},
        {"qemu-system-x86_64", {"qemu-system-x86_64"}, "emulation", "QEMU full-system emulation for x86-64 images (Android-x86, firmware) with a gdbstub", {"--version"},
         "Arch: pacman -S qemu-base (or qemu-full)"},
        {"qemu-system-aarch64", {"qemu-system-aarch64"}, "emulation", "QEMU full-system emulation for ARM64 images", {"--version"},
         "Arch: pacman -S qemu-system-aarch64 (in qemu-full)"},
        {"qemu-img", {"qemu-img"}, "emulation", "copy-on-write overlays, so a disk image under examination is never written", {"--version"},
         "Arch: pacman -S qemu-img · also shipped with the Android emulator"},
        // instrumentation
        {"frida", {"frida"}, "instrumentation", "dynamic instrumentation: spawns or attaches to an app with a script", {"--version"},
         "uv tool install frida-tools (or pipx install frida-tools); frida-server on the device must match this version"},
        {"frida-ps", {"frida-ps"}, "instrumentation", "lists processes and apps on a Frida device", {"--version"}, "comes with frida-tools"},
        {"frida-trace", {"frida-trace"}, "instrumentation", "traces Java methods and native functions with generated handlers", {"--version"}, "comes with frida-tools"},
        {"frida-ls-devices", {"frida-ls-devices"}, "instrumentation", "lists Frida devices (USB, local, remote)", {"--version"}, "comes with frida-tools"},
        // network
        {"mitmdump", {"mitmdump"}, "network", "intercepting HTTP(S) proxy that records flows (HAR and mitmproxy format)", {"--version"},
         "Arch: pacman -S mitmproxy · or uv tool install mitmproxy"},
        {"tshark", {"tshark"}, "network", "reads packet captures (the emulator's -tcpdump pcap)", {"--version"}, "Arch: pacman -S wireshark-cli"},
        {"curl", {"curl"}, "web", "acquires pages and files over HTTP(S) with headers and timings", {"--version"}, "Arch: pacman -S curl"},
        {"node", {"node", "bun"}, "web", "runs JavaScript tooling (beautifiers, source map tools)", {"--version"}, "Arch: pacman -S nodejs"},
        // native
        {"gdb", {"gdb-multiarch", "gdb"}, "native", "GNU debugger for QEMU's gdbstub, gdbserver and core files", {"--version"},
         "Arch: pacman -S gdb (built for every architecture)"},
        {"lldb", {"lldb"}, "native", "LLVM debugger; pairs with the NDK's lldb-server on Android", {"--version"}, "Arch: pacman -S lldb"},
        {"rizin", {"rizin"}, "native", "interactive binary analysis and disassembly", {"-v"}, "Arch: pacman -S rizin"},
        {"rz-bin", {"rz-bin"}, "native", "binary headers, imports, exports, sections and strings as JSON", {"-v"}, "Arch: pacman -S rizin"},
        {"radare2", {"r2", "radare2"}, "native", "binary analysis (alternative to rizin)", {"-v"}, "Arch: pacman -S radare2"},
        {"ghidra", {"analyzeHeadless"}, "native", "Ghidra headless import and analysis", {}, "Arch: pacman -S ghidra, or set GHIDRA_INSTALL_DIR"},
        {"readelf", {"readelf"}, "native", "ELF headers, dynamic section and program headers", {"--version"}, "Arch: pacman -S binutils"},
        {"nm", {"nm"}, "native", "symbol tables", {"--version"}, "Arch: pacman -S binutils"},
        {"objdump", {"objdump"}, "native", "disassembly and headers", {"--version"}, "Arch: pacman -S binutils"},
        {"binwalk", {"binwalk"}, "native", "finds embedded files and file systems in firmware and images", {}, "Arch: pacman -S binwalk"},
        // general
        {"file", {"file"}, "general", "identifies file types by content", {"--version"}, "Arch: pacman -S file"},
        {"strings", {"strings"}, "general", "printable strings in binaries", {"--version"}, "Arch: pacman -S binutils"},
        {"unzip", {"unzip"}, "general", "lists and extracts ZIP-based containers (APK, JAR, IPA)", {"-v"}, "Arch: pacman -S unzip"},
        {"yara", {"yara"}, "native", "matches rule sets over files (native.yara)", {"--version"}, "Arch: pacman -S yara"},
        {"exiftool", {"exiftool"}, "general", "metadata of images and documents", {"-ver"}, "Arch: pacman -S perl-image-exiftool"},
        {"openssl", {"openssl"}, "general", "certificates: signer details, the proxy CA's Android hash", {"version"}, "Arch: pacman -S openssl"},
        {"java", {"java"}, "general", "runs apktool, jadx and the SDK tools", {"-version"}, "Arch: pacman -S jdk-openjdk"},
        {"python3", {"python3", "python"}, "general", "runs helper scripts and mitmproxy addons", {"--version"}, "Arch: pacman -S python"},
        {"sqlite3", {"sqlite3"}, "general", "reads app databases pulled from a device", {"--version"}, "Arch: pacman -S sqlite"},
        {"ss", {"ss"}, "general", "names the process listening on a local port a debugger connects to (native.gdb)", {"--version"},
         "Arch: pacman -S iproute2"},
    });
    return t;
}

const Tool *toolInfo(const QString &id) {
    for (const Tool &t : tools())
        if (t.id == id) return &t;
    return nullptr;
}

QString androidSdk() {
    for (const QString &v : {QStringLiteral("ANDROID_HOME"), QStringLiteral("ANDROID_SDK_ROOT")}) {
        const QString d = qEnvironmentVariable(qPrintable(v));
        if (!d.isEmpty() && QFileInfo(d).isDir()) return d;
    }
    for (const QString &d : {Paths::home() + "/Android/Sdk", Paths::home() + "/Library/Android/sdk", QStringLiteral("/opt/android-sdk")})
        if (QFileInfo(d).isDir()) return d;
    return {};
}


namespace {
QStringList extraDirs() {
    // set (even empty): these folders replace the known places, so a test or a pinned setup sees only what it names
    if (qEnvironmentVariableIsSet("NEBULA_FX_TOOL_DIRS"))
        return qEnvironmentVariable("NEBULA_FX_TOOL_DIRS").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    QStringList dirs{Paths::home() + "/.local/bin"};
    const QString sdk = androidSdk();
    if (!sdk.isEmpty()) {
        dirs << sdk + "/platform-tools" << sdk + "/emulator" << sdk + "/cmdline-tools/latest/bin";
        for (const QString &c : QDir(sdk + "/cmdline-tools").entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed))
            dirs << sdk + "/cmdline-tools/" + c + "/bin";
        QStringList bt = QDir(sdk + "/build-tools").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        std::sort(bt.begin(), bt.end(), [](const QString &a, const QString &b) { return QVersionNumber::fromString(a) > QVersionNumber::fromString(b); });
        for (const QString &b : bt) dirs << sdk + "/build-tools/" + b;
        dirs << sdk + "/tools/bin";
    }
    for (const QString &g : {qEnvironmentVariable("GHIDRA_INSTALL_DIR"), QStringLiteral("/opt/ghidra"), QStringLiteral("/usr/share/ghidra")})
        if (!g.isEmpty()) dirs << g + "/support";
    return dirs;
}

QString configFile() { return Paths::configDir() + "/forensics.json"; }

QJsonObject configTools() {
    QFile f(configFile());
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object()["tools"].toObject();
}

QString searchExecutable(const QString &name) {
    const QString p = QStandardPaths::findExecutable(name);
    return p.isEmpty() ? QStandardPaths::findExecutable(name, extraDirs()) : p;
}

// The forensics.json entry for a tool. configured: set when there is one; path: where it leads, "" when it leads
// nowhere usable, and then problem says why.
struct Override {
    bool configured = false;
    QString value, path, problem;
};

Override toolOverride(const QString &id) {
    Override o;
    const QJsonValue v = configTools().value(id);
    if (v.isUndefined() || v.isNull()) return o;
    o.configured = true;
    o.value = v.isString() ? v.toString() : QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact));
    const QString where = QString("%1 sets \"%2\" to %3").arg(configFile(), id, o.value);
    // The problem goes into toolkit.doctor's answer and into the error of every step that needs the tool (custody, the
    // report), so it names no other place on this machine (G13): the pinned path is the tool's own and stays, and so
    // does nebula's own forensics.json; any other path in the entry (a value that is not a string) becomes <path>
    const auto problem = [&](const QString &text, const QString &pinned = {}) { o.problem = scrubPaths(text, {configFile(), pinned}); };
    QString p = v.toString().trimmed();
    if (!v.isString() || p.isEmpty()) {
        problem(where + ", which is not a path");
        return o;
    }
    if (p == "~" || p.startsWith("~/") || (Platform::isWindows && p.startsWith("~\\"))) p = Paths::home() + p.mid(1);
    if (!p.contains('/') && !p.contains('\\')) {
        // a bare name: another executable to look for the same way ("python3.12", "gdb-multiarch")
        o.path = searchExecutable(p);
        if (o.path.isEmpty()) problem(where + ", which is not on PATH or in the known tool folders");
        return o;
    }
    if (QFileInfo(p).isRelative()) p = QDir(Paths::configDir()).absoluteFilePath(p);
    p = QDir::cleanPath(p);
    const QFileInfo fi(p);
    if (!fi.exists()) problem(where + " (" + p + "), which does not exist", p);
    else if (fi.isDir()) problem(where + " (" + p + "), which is a folder", p);
    else if (!fi.isExecutable()) problem(where + " (" + p + "), which is not executable", p);
    else o.path = p;
    return o;
}
} // namespace

QString findTool(const QString &id) {
    // a pinned tool is that tool or none: running another one would record a binary the examiner did not choose
    const Override ov = toolOverride(id);
    if (ov.configured) return ov.path;
    const Tool *t = toolInfo(id);
    const QStringList names = t ? t->names : QStringList{id};
    for (const QString &n : names) {
        const QString p = searchExecutable(n);
        if (!p.isEmpty()) return p;
    }
    return {};
}

QString toolProblem(const QString &id) { return toolOverride(id).problem; }

// What an agent is told to do about a tool it cannot run. The tools and nebula's settings are the examiner's, outside
// the case: an error that named the settings file or how to install sent an agent looking through the examiner's home
// folder. toolkit.doctor, which the examiner reads too, says where and how.
const QString kAskExaminer = QStringLiteral("An agent asks the examiner (through the lead) rather than looking for it elsewhere on this "
                                            "machine; toolkit_doctor shows what is installed and how to add it");

QString requireTool(const QString &id) {
    const Override ov = toolOverride(id);
    if (ov.configured) {
        if (!ov.path.isEmpty()) return ov.path;
        QString problem = ov.problem;
        problem.replace(configFile(), "nebula's forensics.json");
        throw Error(problem + ": the examiner fixes the entry or removes it to use the " + id + " nebula finds by itself. " + kAskExaminer);
    }
    const QString p = findTool(id);
    if (!p.isEmpty()) return p;
    const Tool *t = toolInfo(id);
    throw Error(QString("%1 is not installed (%2). %3").arg(id, t ? t->purpose : QStringLiteral("needed for this step"), kAskExaminer));
}

ToolProbe probeTool(const QString &id) {
    ToolProbe probe;
    probe.path = findTool(id);
    if (probe.path.isEmpty()) {
        probe.problem = toolProblem(id);
        return probe;
    }
    const Tool *t = toolInfo(id);
    if (!t || t->versionArgs.isEmpty()) return probe;
    // keyed by the file itself: an upgrade, a re-pointed forensics.json or a tool installed since is asked again
    const QString target = QFileInfo(probe.path).canonicalFilePath();
    const QFileInfo fi(target.isEmpty() ? probe.path : target);
    const QString key = QStringList{id, probe.path, fi.filePath(), QString::number(fi.lastModified().toMSecsSinceEpoch()),
                                    QString::number(fi.size())}.join('\x1f');
    static QHash<QString, QString> cache;
    static QMutex mutex;
    {
        QMutexLocker l(&mutex);
        const auto it = cache.constFind(key);
        if (it != cache.constEnd()) {
            probe.version = *it;
            return probe;
        }
    }
    RunOptions o;
    o.timeoutMs = 20000;
    const RunResult r = run(probe.path, t->versionArgs, o);
    const auto firstLine = [](const QByteArray &bytes) {
        for (const QString &line : QString::fromUtf8(bytes).split('\n')) {
            const QString l = line.trimmed();
            if (!l.isEmpty() && !l.startsWith("Picked up") && !l.startsWith("WARNING")) return l.left(160);
        }
        return QString();
    };
    if (!r.started || !r.error.isEmpty() || r.timedOut || r.exitCode != 0) {
        // there, but it cannot run (a wrapper whose jar is gone, a library missing): not a tool to plan around. What
        // it said goes into records and the install script, so it is one line, control characters shown, masked.
        QString why = !r.error.isEmpty() ? r.error : r.timedOut ? QStringLiteral("gave no answer within 20 s") : QString("exited with code %1").arg(r.exitCode);
        QString said = firstLine(r.err);
        if (said.isEmpty()) said = firstLine(r.out);
        if (r.error.isEmpty() && !said.isEmpty()) why += ": " + said;
        probe.broken = true;
        // what it said may name folders of other work (a wrapper's jar under another client's project): only its own
        // path is shown
        probe.problem = visible(probe.path + " cannot run: its version query (" + t->versionArgs.join(' ') + ") " + scrubPaths(why, {probe.path}), 500);
        return probe;
    }
    probe.version = firstLine(r.out + "\n" + r.err);
    // an answer that did not come (yet) is asked again next time
    if (!probe.version.isEmpty()) {
        QMutexLocker l(&mutex);
        cache.insert(key, probe.version);
    }
    return probe;
}

QString toolVersion(const QString &id) { return probeTool(id).version; }

RunResult runTool(Ctx &ctx, const QString &tool, const QStringList &args, const RunOptions &options, const QString &outDir) {
    const QString path = requireTool(tool);
    RunOptions o = options;
    // the files this call streams to: whole, whatever the size, so a derived artifact never holds a cut output
    QString outFile, errFile;
    if (!outDir.isEmpty()) {
        QDir().mkpath(outDir);
        const QString base = outDir + "/" + safeName(tool);
        if (o.stdoutFile.isEmpty()) o.stdoutFile = outFile = base + ".stdout.txt";
        if (o.stderrFile.isEmpty()) o.stderrFile = errFile = base + ".stderr.txt";
    }
    RunResult r = run(path, args, o);
    // callers that parse the output get it from the file, capped as before
    const auto load = [&](const QString &file, QByteArray &into, qint64 bytes) {
        if (file.isEmpty()) return;
        if (bytes <= 0) {
            QFile::remove(file);   // as before: no file for a stream the tool left empty
            return;
        }
        into = readCapped(file, options.maxCapture);
        if (bytes > options.maxCapture) r.truncated = true;
    };
    load(outFile, r.out, r.outBytes);
    load(errFile, r.err, r.errBytes);
    if (ctx.hasCase()) {
        // truncated: part of the output was kept nowhere (only possible for a stream that went to memory alone)
        const bool lost = (o.stdoutFile.isEmpty() && r.outBytes > options.maxCapture) || (o.stderrFile.isEmpty() && r.errBytes > options.maxCapture);
        QJsonObject d{{"tool", tool}, {"version", toolVersion(tool)}, {"command", r.commandLine()}, {"exit", r.exitCode}, {"ms", r.ms},
                      {"timed_out", r.timedOut}, {"truncated", lost}, {"stdout_bytes", r.outBytes}, {"stderr_bytes", r.errBytes}};
        if (r.stoppedAtTimeout) d["stopped_at_timeout"] = true;   // the planned end of a capture, not a failure
        if (!o.cwd.isEmpty()) d["cwd"] = o.cwd;
        if (!o.env.isEmpty()) d["env"] = QJsonArray::fromStringList(redactEnv(o.env));
        if (!outFile.isEmpty() && r.outBytes > 0) d["stdout_file"] = QFileInfo(outFile).fileName();
        if (!errFile.isEmpty() && r.errBytes > 0) d["stderr_file"] = QFileInfo(errFile).fileName();
        if (!r.error.isEmpty()) d["error"] = scrubPaths(r.error, r.keepPaths + QStringList{ctx.kase().dir()});
        d["locale"] = r.locale;
        d["tz"] = r.tz;
        ctx.kase().log(ctx.actor, "tool.run", d);
    }
    return r;
}

// --- panes ------------------------------------------------------------------------------------------------------

QString paneCommand(const QStringList &argv, const QStringList &env, Platform::ShellKind kind) {
    // The line is typed key by key: a control character is a key press (Ctrl-U erases an open quote, Ctrl-C or a
    // newline runs what is there), so no quoting can hold it
    if (argv.isEmpty() || argv.first().isEmpty()) throw Error("a pane needs a program to run");
    for (const QString &a : argv)
        if (Platform::hasControlChars(a)) throw Error("cannot type an argument with a control character into a shell: " + visible(a));
    QList<QPair<QString, QString>> vars;
    for (const QString &kv : env) {
        const int eq = int(kv.indexOf('='));
        if (eq <= 0 || !Platform::isEnvName(kv.left(eq)))
            throw Error("an environment entry must be NAME=value with NAME made of letters, digits and _ (not starting with a digit): " + visible(kv));
        if (Platform::hasControlChars(kv)) throw Error("cannot type an environment value with a control character into a shell: " + visible(kv));
        vars << qMakePair(kv.left(eq), kv.mid(eq + 1));
    }
    const QString &program = argv.first();
    QStringList words;
    switch (kind) {
    case Platform::ShellKind::Posix:
    case Platform::ShellKind::Fish:
        // a first word with '=' is an assignment (bash, zsh, fish 3.1+) unless quoted, and to env(1) even quoted
        if (program.contains('=')) {
            if (!vars.isEmpty()) throw Error("a program name with '=' cannot follow environment variables: " + visible(program));
            words << Platform::quote(program, kind);
        } else {
            words << (plainWord(program) ? program : Platform::quote(program, kind));
        }
        for (int i = 1; i < argv.size(); ++i) words << (plainWord(argv[i]) ? argv[i] : Platform::quote(argv[i], kind));
        return Platform::envPrefix(vars, kind) + words.join(' ');
    case Platform::ShellKind::PowerShell:
        for (const QString &a : argv) words << Platform::quote(a, kind);
        return Platform::envPrefix(vars, kind) + "& " + words.join(' ');
    case Platform::ShellKind::Cmd:
        // cmd.exe finds the program itself, so it gets plain quotes: inside them only %VAR% still expands
        if (program.contains('"') || program.contains('%')) throw Error("cmd.exe cannot run a program whose path holds \" or %: " + visible(program));
        words << "\"" + program + "\"";
        for (int i = 1; i < argv.size(); ++i) words << Platform::quote(argv[i], kind);
        return Platform::envPrefix(vars, kind) + words.join(' ');
    }
    return {};
}

QString paneCommand(const QStringList &argv, const QStringList &env) { return paneCommand(argv, env, Platform::paneShellKind()); }

int openPane(Ctx &ctx, const QStringList &argv, const QString &cwd, const QString &direction, const QStringList &env) {
    const QString dir = cwd.isEmpty() ? ctx.cwd : cwd;
    if (Platform::hasControlChars(dir)) throw Error("cannot type a folder with a control character into a shell: " + visible(dir));
    const Platform::ShellKind kind = Platform::paneShellKind();
    // everything is checked before a pane exists, so a refusal leaves nothing behind
    const QString command = paneCommand(argv, env, kind);
    const QString recorded = paneCommand(Patterns::redactArgv(argv), redactEnv(env), kind);
    int pane = -1;
    QString text = command;
    if (ctx.callerPane >= 0) {
        pane = ctx.callApi("pane.split", {{"pane", ctx.callerPane}, {"direction", direction == "down" ? "down" : "right"}}).toObject()["pane"].toInt(-1);
        text = cdCommand(dir, kind) + command;
    } else {
        pane = ctx.callApi("agent.launch", {{"agent", "shell"}, {"cwd", dir}, {"where", direction == "down" ? "split-down" : "split-right"}}).toObject()["pane"].toInt(-1);
    }
    if (pane < 0) throw Error("nebula could not open a pane");
    QThread::msleep(450);   // let the shell start before typing into it
    ctx.callApi("pane.send_text", {{"pane", pane}, {"text", text}, {"enter", true}});
    if (ctx.hasCase()) ctx.kase().log(ctx.actor, "pane.opened", {{"pane", pane}, {"command", recorded}, {"cwd", dir}});
    return pane;
}

QByteArray readCapped(const QString &path, qint64 max) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.read(max);
}

void writeFile(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size()) throw Error("cannot write " + path + ": " + f.errorString());
}

// --- toolkit methods --------------------------------------------------------------------------------------------

QList<Method> toolkitMethods() {
    QList<Method> m;
    m << Method{"toolkit.doctor",
                "Which investigation tools are installed on this machine and can run: path, version and how to install each missing one, by "
                "category (android, emulation, instrumentation, network, web, native, general). Each tool has `status`: ok, missing, or broken "
                "(found, but its version query fails: it cannot start, crashes, times out or exits non-zero, as a wrapper whose jar is gone "
                "does). A broken tool has found=false, its `path` and the `problem`; do not plan around it. `needed_by` lists the methods "
                "that cannot run without it, `optional_for` those that run without it and say what they could not check. A tool pinned in "
                "forensics.json "
                "shows `configured`, and `problem` when the pin leads to no executable (nebula then runs no other copy); `to_add_a_tool` tells "
                "the examiner how to add one. versions=false skips the version queries (faster), and with them the check that a found tool "
                "can run.",
                schema({{"category", str("only this category")}, {"versions", boolean("query versions, default true")}}),
                Method::Read, false,
                [](const QJsonObject &p, Ctx &) -> QJsonValue {
                    QJsonArray out;
                    int found = 0, missing = 0, broken = 0, problems = 0;
                    const bool versions = p["versions"].toBool(true);
                    for (const Tool &t : tools()) {
                        if (p.contains("category") && t.category != p["category"].toString()) continue;
                        ToolProbe probe;
                        if (versions) probe = probeTool(t.id);
                        else probe.path = findTool(t.id);
                        QJsonObject o{{"tool", t.id}, {"category", t.category}, {"purpose", t.purpose}};
                        if (!t.methods.isEmpty()) {
                            QJsonArray needs, optional;
                            for (const QString &m : t.methods) (m.endsWith('?') ? optional : needs) << QString(m).remove('?');   // method names, as team.context gives them
                            if (!needs.isEmpty()) o["needed_by"] = needs;
                            if (!optional.isEmpty()) o["optional_for"] = optional;
                            if (!t.methodsWhen.isEmpty()) o["needed_when"] = t.methodsWhen.trimmed();
                        }
                        // an override that leads nowhere is said out loud: nebula does not run another tool instead
                        const Override ov = toolOverride(t.id);
                        if (ov.configured) o["configured"] = ov.value;
                        if (!ov.problem.isEmpty()) {
                            o["problem"] = ov.problem;
                            ++problems;
                        }
                        if (probe.broken) {
                            // there, but a step that needs it would fail: reported as not found, with why and where
                            o["found"] = false;
                            o["status"] = "broken";
                            o["path"] = probe.path;
                            o["problem"] = probe.problem;
                            o["install"] = t.install;
                            ++broken;
                        } else if (!probe.path.isEmpty()) {
                            o["found"] = true;
                            o["status"] = "ok";
                            o["path"] = probe.path;
                            if (versions) o["version"] = probe.version;
                            ++found;
                        } else {
                            o["found"] = false;
                            o["status"] = "missing";
                            o["install"] = t.install;
                            ++missing;
                        }
                        out << o;
                    }
                    QJsonObject r{{"found", found}, {"missing", missing}, {"broken", broken}, {"android_sdk", androidSdk()},
                                  {"kvm", QFileInfo("/dev/kvm").exists()}, {"tools", out}};
                    // for the examiner: the steps' errors name neither (an agent works in the case, not in the home folder)
                    if (missing || broken || problems)
                        r["to_add_a_tool"] = "install it (each missing tool's `install`), or point nebula to it in " + configFile() +
                                             ": {\"tools\": {\"<tool>\": \"/path/to/it\"}}. Agents: ask the examiner; the tools and "
                                             "this file are outside the case";
                    if (problems) r["override_problems"] = problems;
                    if (qEnvironmentVariableIsSet("NEBULA_FX_TOOL_DIRS")) r["tool_dirs"] = QJsonArray::fromStringList(extraDirs());
                    return r;
                }};
    m << Method{"toolkit.install_script",
                "Makes a shell script that installs the missing tools on Arch Linux (pacman, an AUR helper (yay or paru), uv tools and "
                "the Android SDK manager), and lists as comments the tools that are there but cannot run (see toolkit.doctor), with why "
                "and how to reinstall them. It runs nothing but the found tools' version queries. Returns the script as `script` (read "
                "it, save it and run it yourself), the packages and `repair`: [{tool, path, problem, install}]. save=true also keeps it "
                "in the case as a sealed derived artifact (kind toolkit-install-script, file install-forensic-tools.sh), recorded in "
                "custody; it never writes anywhere else.",
                schema({{"save", boolean("keep the script in the case as a derived artifact (needs a case)")},
                        {"path", str("no longer accepted: the script is returned as `script`, or kept in the case with save=true")}}),
                Method::Write, false,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    // A caller-chosen path let a call write over any file, the case's custody log included, with nothing
                    // recorded: the script now comes back as text, or goes into the case as a recorded artifact.
                    if (p.contains("path") && !p["path"].toString().trimmed().isEmpty())
                        throw Refused("refused: toolkit.install_script writes no file at a given path (it could overwrite case records "
                                      "or anything else). It returns the script as `script`; save=true keeps it in the case as a derived artifact.");
                    QStringList pacman, aur, uvTools, sdk;
                    const auto want = [&](const QString &id, QStringList &list, const QString &pkg) {
                        if (findTool(id).isEmpty() && !list.contains(pkg)) list << pkg;
                    };
                    want("adb", pacman, "android-tools");
                    want("jadx", pacman, "jadx");
                    want("qemu-system-x86_64", pacman, "qemu-base");
                    // qemu-base brings only the x86 system emulator; Arch ships each other one as its own package
                    want("qemu-system-aarch64", pacman, "qemu-system-aarch64");
                    want("qemu-img", pacman, "qemu-img");
                    want("mitmdump", pacman, "mitmproxy");
                    want("tshark", pacman, "wireshark-cli");
                    want("gdb", pacman, "gdb");
                    want("lldb", pacman, "lldb");
                    want("rizin", pacman, "rizin");
                    want("binwalk", pacman, "binwalk");
                    want("yara", pacman, "yara");
                    want("scrcpy", pacman, "scrcpy");
                    want("ghidra", pacman, "ghidra");
                    want("java", pacman, "jdk-openjdk");
                    want("exiftool", pacman, "perl-image-exiftool");
                    want("apktool", aur, "android-apktool");
                    want("frida", uvTools, "frida-tools");
                    want("apksigner", sdk, "\"build-tools;36.0.0\"");
                    want("dexdump", sdk, "\"build-tools;36.0.0\"");
                    want("emulator", sdk, "emulator");
                    want("avdmanager", sdk, "\"cmdline-tools;latest\"");
                    QString s = "#!/usr/bin/env bash\n# Installs the investigation tools nebula did not find (made by nebula fx toolkit.install_script).\n"
                                "# Read it before running it. Nothing here runs by itself.\nset -euo pipefail\n\n";
                    if (!pacman.isEmpty()) s += "sudo pacman -S --needed " + pacman.join(' ') + "\n";
                    if (!aur.isEmpty()) {
                        // without an AUR helper the script says what to do and stops there, instead of going on as if
                        s += "if command -v yay >/dev/null; then\n    yay -S --needed " + aur.join(' ') + "\n"
                             "elif command -v paru >/dev/null; then\n    paru -S --needed " + aur.join(' ') + "\n"
                             "else\n    echo 'No AUR helper (yay or paru) found. Install one, or build these from the AUR by hand:' >&2\n";
                        for (const QString &a : std::as_const(aur))
                            s += "    echo '  git clone https://aur.archlinux.org/" + a + ".git && (cd " + a + " && makepkg -si)' >&2\n";
                        s += "    exit 1\nfi\n";
                    }
                    for (const QString &u : uvTools) s += "uv tool install " + u + "\n";
                    // the SDK manager is named once, before anything uses it (the system image line below too)
                    s += "SDKM=\"${ANDROID_HOME:-$HOME/Android/Sdk}/cmdline-tools/latest/bin/sdkmanager\"\n"
                         "[ -x \"$SDKM\" ] || SDKM=sdkmanager\n";
                    if (!sdk.isEmpty()) s += "\"$SDKM\" " + sdk.join(' ') + "\n";
                    // found but broken: installing is not the fix (pacman --needed skips what is installed), so they are
                    // listed for the reader; every line stays a comment whatever the tool printed
                    QJsonArray repair;
                    QStringList repairLines;
                    for (const Tool &t : tools()) {
                        const ToolProbe probe = probeTool(t.id);
                        if (!probe.broken) continue;
                        repair << QJsonObject{{"tool", t.id}, {"path", probe.path}, {"problem", probe.problem}, {"install", t.install}};
                        repairLines << "#   " + visible(t.id + ": " + probe.problem, 600) << "#     reinstall: " + visible(t.install, 600);
                    }
                    if (!repairLines.isEmpty())
                        s += "\n# Found but cannot run: repair these, or reinstall them (pacman -S without --needed, or the hint below):\n" +
                             repairLines.join('\n') + "\n";
                    s += "\n# An Android system image to emulate (x86_64 runs on KVM; google_apis images allow adb root):\n"
                         "# \"$SDKM\" \"system-images;android-34;google_apis;x86_64\"\n";
                    QJsonObject out{{"script", s}, {"pacman", QJsonArray::fromStringList(pacman)}, {"aur", QJsonArray::fromStringList(aur)},
                                    {"uv", QJsonArray::fromStringList(uvTools)}, {"android_sdk", QJsonArray::fromStringList(sdk)}, {"repair", repair}};
                    if (p["save"].toBool()) {
                        Case &c = ctx.kase();
                        const QString dir = c.beginDerived("toolkit-install-script", {{"inputs", QJsonArray()}, {"tool", "nebula"},
                                                                                     {"tool_version", QString::fromLatin1(NEBULA_VERSION)},
                                                                                     {"command", "toolkit.install_script save=true"}});
                        try {
                            writeFile(dir + "/install-forensic-tools.sh", s.toUtf8());
                            const QJsonObject rec = c.sealDerived(dir, {{"summary", QString("install script: %1 pacman, %2 AUR, %3 uv, %4 SDK packages, %5 to repair")
                                                                                        .arg(pacman.size()).arg(aur.size()).arg(uvTools.size()).arg(sdk.size()).arg(repair.size())}},
                                                                  ctx.actor);
                            out["id"] = rec["id"];
                            out["path"] = rec["dir"].toString() + "/install-forensic-tools.sh";
                        } catch (...) {
                            try {
                                c.failDerived(dir, "the script could not be written", {}, ctx.actor);
                            } catch (const std::exception &) {
                            }
                            throw;
                        }
                    }
                    return out;
                }};
    m << Method{"toolkit.clock",
                "Records this workstation's clock in custody, so the times in the case can be weighed: the UTC time now, the time zone "
                "and its offset, whether the clock is kept in sync by NTP and from where, and how far off the sync service says it is. "
                "It reads `timedatectl show`, `timedatectl timesync-status` and `chronyc tracking` when they are there; what none of "
                "them says is \"unknown\". It never sets or adjusts the clock.",
                schema({}), Method::Write, true,
                [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
                    const QDateTime now = QDateTime::currentDateTime();
                    QJsonObject o{{"utc", now.toUTC().toString(Qt::ISODateWithMs)}, {"local", now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODateWithMs)},
                                  {"utc_offset_seconds", now.offsetFromUtc()}, {"timezone", QString::fromUtf8(QTimeZone::systemTimeZoneId())},
                                  {"ntp_enabled", "unknown"}, {"ntp_synchronized", "unknown"}, {"ntp_service", "unknown"}, {"ntp_server", "unknown"},
                                  {"ntp_offset", "unknown"}, {"rtc_in_local_time", "unknown"}};
                    if (o["timezone"].toString().isEmpty()) o["timezone"] = "unknown";
                    QStringList asked;
                    const auto ask = [&](const QString &tool, const QStringList &args) -> QStringList {
                        // one that is not there is "unknown", not an error; one that is runs like every other tool, so
                        // its run is in custody (tool.run) with its command, exit code and time
                        if (findTool(tool).isEmpty()) return {};
                        RunOptions ro;
                        ro.timeoutMs = 5000;
                        const RunResult r = runTool(ctx, tool, args, ro);
                        asked << QString("%1 %2 (exit %3)").arg(tool, args.join(' ')).arg(r.timedOut ? QStringLiteral("timed out") : QString::number(r.exitCode));
                        if (!r.ok()) return {};
                        return QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
                    };
                    // a value as it goes into the record: one short line
                    const auto value = [](const QString &v) { return visible(v.trimmed(), 120); };
                    const auto yesNo = [](const QString &v) { return v == "yes" ? QStringLiteral("yes") : v == "no" ? QStringLiteral("no") : QStringLiteral("unknown"); };
                    for (const QString &line : ask("timedatectl", {"show"})) {
                        const QString k = line.section('=', 0, 0), v = line.section('=', 1);
                        if (k == "Timezone" && !v.isEmpty()) o["timezone"] = value(v);
                        else if (k == "NTP") o["ntp_enabled"] = yesNo(v);
                        else if (k == "NTPSynchronized") o["ntp_synchronized"] = yesNo(v);
                        else if (k == "LocalRTC") o["rtc_in_local_time"] = yesNo(v);
                    }
                    const QStringList sync = ask("timedatectl", {"timesync-status"});
                    for (const QString &line : sync) {
                        const QString k = line.section(':', 0, 0).trimmed(), v = line.section(':', 1).trimmed();
                        if (k == "Server" && !v.isEmpty()) o["ntp_server"] = value(v);
                        else if (k == "Offset" && !v.isEmpty()) o["ntp_offset"] = value(v);
                    }
                    if (!sync.isEmpty()) o["ntp_service"] = "systemd-timesyncd";
                    const QStringList chrony = ask("chronyc", {"tracking"});
                    for (const QString &line : chrony) {
                        const QString k = line.section(':', 0, 0).trimmed(), v = line.section(':', 1).trimmed();
                        if (k == "Reference ID" && !v.isEmpty()) o["ntp_server"] = value(v);
                        else if (k == "System time" && !v.isEmpty()) o["ntp_offset"] = value(v);
                        else if (k == "Leap status" && o["ntp_synchronized"] == "unknown")
                            o["ntp_synchronized"] = v == "Normal" ? QStringLiteral("yes") : v == "Not synchronised" ? QStringLiteral("no") : QStringLiteral("unknown");
                    }
                    if (!chrony.isEmpty()) o["ntp_service"] = "chronyd";
                    o["sources"] = QJsonArray::fromStringList(asked);
                    return o;
                }};
    return m;
}

} // namespace Fx
