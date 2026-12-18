#include "android.h"
#include "case.h"
#include "patterns.h"
#include "runner.h"
#include "paths.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimeZone>
#include <QHash>
#include <QProcess>
#include <algorithm>

// --- pure pieces ------------------------------------------------------------------------------------------------

namespace Fx::Android {

namespace {
QString chompCr(QString s) {
    if (s.endsWith('\r')) s.chop(1);
    return s;
}
} // namespace

QList<AdbDevice> parseDevices(const QString &text) {
    static const QRegularExpression ws("\\s+");
    static const QRegularExpression attr("^(usb|product|model|device|transport_id):(.*)$");
    QList<AdbDevice> out;
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        // the daemon announces itself with "* daemon ..." lines, and a version mismatch with "adb server ..."
        if (line.isEmpty() || line.startsWith('*') || line.startsWith("List of devices") || line.startsWith("adb ")) continue;
        const QStringList parts = line.split(ws, Qt::SkipEmptyParts);
        if (parts.size() < 2) continue;
        AdbDevice d;
        d.serial = parts[0];
        // the state can be several words ("no permissions (...); see [...]"); attributes are key:value
        QStringList state;
        int i = 1;
        for (; i < parts.size() && !attr.match(parts[i]).hasMatch(); ++i) state << parts[i];
        for (; i < parts.size(); ++i) {
            const auto m = attr.match(parts[i]);
            if (m.hasMatch()) d.attrs[m.captured(1)] = m.captured(2);
        }
        d.state = state.join(' ');
        out << d;
    }
    return out;
}

QMap<QString, QString> parseGetprop(const QString &text) {
    static const QRegularExpression start("^\\[([^\\]]+)\\]: \\[(.*)$");
    QMap<QString, QString> out;
    QString key, value;
    bool open = false;
    for (const QString &raw : text.split('\n')) {
        const QString line = chompCr(raw);
        if (!open) {
            const auto m = start.match(line);
            if (!m.hasMatch()) continue;
            key = m.captured(1);
            value = m.captured(2);
            open = true;
        } else {
            value += '\n' + line;
        }
        if (value.endsWith(']')) {
            value.chop(1);
            out[key] = value;
            open = false;
        }
    }
    return out;
}

QList<PackageEntry> parsePackageList(const QString &text) {
    QList<PackageEntry> out;
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        if (!line.startsWith("package:")) continue;
        QStringList fields = line.mid(8).split(' ', Qt::SkipEmptyParts);
        if (fields.isEmpty()) continue;
        PackageEntry e;
        // "<path>=<package>" with -f; the path's folder names are base64 and may hold '=', a package never does
        const QString first = fields.takeFirst();
        const int eq = first.lastIndexOf('=');
        if (first.startsWith('/') && eq > 0) {
            e.path = first.left(eq);
            e.package = first.mid(eq + 1);
        } else {
            e.package = first;
        }
        for (const QString &f : std::as_const(fields)) {
            if (f.startsWith("versionCode:")) e.versionCode = f.mid(12);
            else if (f.startsWith("uid:")) e.uid = f.mid(4);
            else if (f.startsWith("installer=")) e.installer = f.mid(10);
        }
        if (!e.package.isEmpty()) out << e;
    }
    return out;
}

QString splitName(const QString &apkPath) {
    QString n = apkPath.section('/', -1);
    if (n.endsWith(".apk", Qt::CaseInsensitive)) n.chop(4);
    return n;
}

QStringList parsePmPath(const QString &text) {
    QStringList base, splits;
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        if (!line.startsWith("package:")) continue;
        const QString p = line.mid(8).trimmed();
        if (p.isEmpty()) continue;
        (splitName(p) == "base" && base.isEmpty() ? base : splits) << p;
    }
    // before split APKs (Android 5) the only APK has another name: it is the base all the same
    if (base.isEmpty() && !splits.isEmpty()) base << splits.takeFirst();
    return base + splits;
}

Badging parseBadging(const QString &text) {
    // aapt2 prints the manifest's values between single quotes and escapes nothing, so a versionName can carry
    // "' name='<another package>'". The package is the name right after "package: ": aapt2 writes it first, and a
    // package name holds no quote. versionCode follows it (digits). versionName runs up to the first key aapt2 writes
    // after it; a copy of such a key planted inside the value comes before aapt2's own, so each key counts at its
    // last occurrence.
    static const QRegularExpression head("^package: name='([^']*)'(?: versionCode='(\\d*)')?");
    static const QStringList after{" split='", " platformBuildVersionName='", " platformBuildVersionCode='", " compileSdkVersion='",
                                   " compileSdkVersionCodename='"};
    Badging b;
    for (const QString &raw : text.split('\n')) {
        const QString line = chompCr(raw);
        const auto m = head.match(line);
        if (!m.hasMatch()) continue;
        b.package = m.captured(1);
        b.versionCode = m.captured(2);
        const QString vnKey = " versionName='";
        const int vn = int(line.indexOf(vnKey, m.capturedEnd()));
        const int valueStart = vn < 0 ? int(m.capturedEnd()) : vn + int(vnKey.size());
        int stop = int(line.size());
        for (const QString &k : after) {
            const int at = int(line.lastIndexOf(k));
            if (at >= valueStart && at < stop) stop = at;
        }
        if (vn >= 0) {
            QString v = line.mid(valueStart, stop - valueStart);
            if (v.endsWith('\'')) v.chop(1);
            b.versionName = v;
        }
        const int sp = int(line.lastIndexOf(" split='"));
        if (sp >= stop) b.split = line.mid(sp + 8).section('\'', 0, 0);
        break;
    }
    return b;
}

QString parsePackageName(const QString &text) {
    for (const QString &raw : text.split('\n')) {
        const QString line = chompCr(raw).trimmed();
        if (!line.isEmpty()) return line;
    }
    return {};
}

QJsonObject parseDumpsysPackage(const QString &text, const QString &package) {
    const QStringList lines = text.split('\n');
    const QString head = "Package [" + package + "]";
    int i = 0;
    while (i < lines.size() && !lines[i].trimmed().startsWith(head)) ++i;
    QJsonObject o;
    if (i == lines.size()) return o;
    const auto indentOf = [](const QString &l) {
        int n = 0;
        while (n < l.size() && l[n] == ' ') ++n;
        return n;
    };
    const int indent = indentOf(lines[i]);
    QSet<QString> granted;
    const auto once = [&](const char *key, const QString &value) {
        if (!o.contains(key) && !value.isEmpty()) o[key] = value;
    };
    for (++i; i < lines.size(); ++i) {
        const QString line = chompCr(lines[i]);
        const QString t = line.trimmed();
        if (t.isEmpty()) continue;
        // the package's block ends at the next line indented no deeper than its header
        if (indentOf(line) <= indent) break;
        if (t.startsWith("userId=") || t.startsWith("appId=")) once("uid", t.section('=', 1).section(' ', 0, 0));
        else if (t.startsWith("versionCode=")) {
            for (const QString &kv : t.split(' ', Qt::SkipEmptyParts)) {
                if (kv.startsWith("versionCode=")) once("version_code", kv.mid(12));
                else if (kv.startsWith("minSdk=")) once("min_sdk", kv.mid(7));
                else if (kv.startsWith("targetSdk=")) once("target_sdk", kv.mid(10));
            }
        }
        else if (t.startsWith("versionName=")) once("version_name", t.mid(12));
        else if (t.startsWith("firstInstallTime=")) once("first_install", t.mid(17));
        else if (t.startsWith("lastUpdateTime=")) once("last_update", t.mid(15));
        else if (t.startsWith("installerPackageName=")) once("installer", t.mid(21));
        else if (t.startsWith("codePath=")) once("code_path", t.mid(9));
        else if (t.contains(": granted=true")) granted.insert(t.section(':', 0, 0));
    }
    o["granted_permissions"] = int(granted.size());
    return o;
}

QJsonObject logcatSummary(const QString &text) {
    // threadtime: "[YYYY-]MM-DD hh:mm:ss.mmm [+zone] PID TID L tag: message"
    static const QRegularExpression re("^((?:\\d{4}-)?\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d\\.\\d+)(?:\\s+[+-]\\d{4})?\\s+\\d+\\s+\\d+\\s+([VDIWEFAS])\\s");
    int entries = 0;
    QJsonObject levels;
    QString first, last;
    for (const QString &line : text.split('\n')) {
        const auto m = re.match(line);
        if (!m.hasMatch()) continue;
        ++entries;
        levels[m.captured(2)] = levels[m.captured(2)].toInt() + 1;
        if (first.isEmpty()) first = m.captured(1);
        last = m.captured(1);
    }
    return {{"entries", entries}, {"levels", levels}, {"first", first}, {"last", last}};
}

QString cleanDevicePath(const QString &path) {
    const QString p = path.trimmed();
    if (!p.startsWith('/') || p.contains(QChar(0)) || p.contains('\n')) return {};
    // by hand: QDir::cleanPath keeps a leading "/.." (and treats '\' as a separator on Windows), and the scope checks
    // must see the path exactly as the device's kernel will resolve it
    QStringList out;
    for (const QString &seg : p.split('/', Qt::SkipEmptyParts)) {
        if (seg == ".") continue;
        if (seg == "..") {
            if (!out.isEmpty()) out.removeLast();
            continue;
        }
        out << seg;
    }
    return "/" + out.join('/');
}

AppLocation appLocation(const QString &p) {
    static const QRegularExpression internal("^/data/(?:data|user/(\\d+))/([A-Za-z0-9_.]+)(?:/(.*))?$");
    static const QRegularExpression deviceEncrypted("^/data/user_de/(\\d+)/([A-Za-z0-9_.]+)(?:/.*)?$");
    static const QRegularExpression apk("^/data/app/(?:~~[^/]+/)?([A-Za-z0-9_.]+)-[^/]*(?:/.*)?$");
    // any view of shared storage (/sdcard, /storage/emulated/0, /data/media/0, /mnt/user/0/emulated/0, ...), which
    // ignores letter case: /sdcard/android/DATA/<pkg> is the same folder
    static const QRegularExpression external("/Android/(?:data|obb|media)/([A-Za-z0-9_.]+)(?:/.*)?$", QRegularExpression::CaseInsensitiveOption);
    // an Android user id, read with its range checked: a number past int would otherwise turn into user 0
    const auto userOf = [](const QString &digits) {
        if (digits.isEmpty()) return 0;
        bool ok = false;
        const qlonglong n = digits.toLongLong(&ok);
        return ok && n >= 0 && n <= kMaxAndroidUser ? int(n) : -1;
    };
    AppLocation l;
    const auto mi = internal.match(p), md = deviceEncrypted.match(p), ma = apk.match(p), me = external.match(p);
    if (mi.hasMatch()) {
        l.package = mi.captured(2);
        l.user = userOf(mi.captured(1));
        l.internal = true;
        l.relative = mi.captured(3).isEmpty() ? QStringLiteral(".") : mi.captured(3);
    } else if (md.hasMatch()) {
        l.package = md.captured(2);
        l.user = userOf(md.captured(1));
    } else if (ma.hasMatch()) {
        l.package = ma.captured(1);
    } else if (me.hasMatch()) {
        l.package = me.captured(1);
        l.shared = true;
    }
    return l;
}

bool holdsAppSecrets(const QString &p) {
    static const QList<QRegularExpression> rules = {
        QRegularExpression("^/data/misc/keystore(?:/.*)?$"),
        // accounts.db (Android 6 and older), accounts_ce.db and accounts_de.db, with their journals
        QRegularExpression("^/data/system(?:_ce|_de)?/(?:users/)?\\d+/accounts(?:_ce|_de)?\\.db(?:-[a-z]+)?$"),
    };
    for (const QRegularExpression &r : rules)
        if (r.match(p).hasMatch()) return true;
    return false;
}

bool holdsEveryApp(const QString &p) {
    static const QList<QRegularExpression> rules = {
        QRegularExpression("^/$"),
        QRegularExpression("^/data(?:/(?:data|user|user_de|app|media))?$"),
        QRegularExpression("^/data/(?:user|user_de|media)/\\d+$"),
        QRegularExpression("^/data/app/~~[^/]+$"),   // one app's folder, but whose cannot be told from the name
        // the roots of shared storage and the folders above them
        QRegularExpression("^/(?:sdcard|mnt/sdcard|storage/self/primary|storage/emulated/\\d+|data/media/\\d+)$"),
        QRegularExpression("^/(?:storage|storage/emulated|storage/self|mnt|mnt/[a-z_]+(?:/[a-z_0-9]+)?(?:/emulated(?:/\\d+)?)?)$"),
        // the app-specific folders of any storage view, in any letter case
        QRegularExpression("/Android(?:/(?:data|obb|media))?$", QRegularExpression::CaseInsensitiveOption),
        // the folder that holds the keystore
        QRegularExpression("^/data/misc$"),
        // the system's records of every app, all of them: the package list (packages.xml, packages.list), the
        // permissions and app ops, usage stats, notifications, task snapshots (screens of every recent app), the
        // account databases; their per-user folders; and the folders whose entries are named after every app
        QRegularExpression("^/data/(?:system|system_ce|system_de|misc_ce|misc_de|vendor_ce|vendor_de|dalvik-cache|app-lib|app-private|"
                           "app-asec|app-ephemeral|app-staging)(?:/.*)?$"),
        QRegularExpression("^/data/misc/profiles(?:/.*)?$"),
        // the traces and crash dumps of every app's processes
        QRegularExpression("^/data/(?:anr|tombstones)(?:/.*)?$"),
        // a block device holds a whole partition, every app's data with it
        QRegularExpression("^/dev/block(?:/.*)?$"),
        QRegularExpression("^/dev/(?:mapper(?:/.*)?|(?:sd|vd|hd|xvd|mmcblk|nvme|dm-|loop|md)[^/]*)$"),   // /dev/mapper/<name> too
    };
    if (holdsAppSecrets(p)) return true;
    for (const QRegularExpression &r : rules)
        if (r.match(p).hasMatch()) return true;
    return false;
}

bool isDeviceAlias(const QString &p) {
    static const QList<QRegularExpression> rules = {
        // a process's view of the file system or of its files: /proc/self/root/data is /data, /proc/<pid>/fd/3 is
        // whatever that process opened, /proc/<pid>/mem its memory (also under task/<tid>/)
        QRegularExpression("^/proc/(?:[^/]+/)*(?:root|cwd|fd|fdinfo|map_files|exe|mem|environ)(?:/.*)?$"),
        // every app's private data mounted a second time (Android 11 and later), and adopted storage's app data
        QRegularExpression("^/data_mirror(?:/.*)?$"),
        QRegularExpression("^/mnt/expand(?:/.*)?$"),
    };
    for (const QRegularExpression &r : rules)
        if (r.match(p).hasMatch()) return true;
    return false;
}

QStringList commandPaths(const QString &command) {
    // the shell joins 'a''b', "a"b and a\b into one word: the names it reads, not the ones written. A path starts
    // after a separator, '=', ':' or an opening brace or comma of a brace expansion ({/data/x,/dev/null} reads both),
    // and ends at the comma or closing brace that ends an alternative
    QString plain = command;
    plain.remove('\'').remove('"').remove('\\');
    static const QRegularExpression word("(?:^|[\\s;|&()<>=:,`{])(/[^\\s;|&()<>`,}]*)");
    QStringList out;
    for (auto it = word.globalMatch(plain); it.hasNext();) out << it.next().captured(1);
    return out;
}

namespace {
QStringList sortedList(const QSet<QString> &set) {
    QStringList l(set.begin(), set.end());
    l.sort();
    return l;
}

const QRegularExpression &packageNameRe() {
    static const QRegularExpression re("^[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+$");
    return re;
}
} // namespace

QList<QStringList> simpleCommands(const QString &command) {
    QString plain = command;
    plain.remove('\'').remove('"').remove('\\');
    static const QRegularExpression sep("[;|&()<>`{}\\n]");
    static const QRegularExpression ws("\\s+");
    QList<QStringList> out;
    for (const QString &part : plain.split(sep, Qt::SkipEmptyParts)) {
        const QStringList words = part.split(ws, Qt::SkipEmptyParts);
        if (!words.isEmpty()) out << words;
    }
    return out;
}

QStringList contentAuthorities(const QString &command) {
    QString plain = command;
    plain.remove('\'').remove('"').remove('\\');
    // content://[<user>@]<authority>/...: an authority is what the provider registered, letters, digits, '.', '_',
    // '-' and ';' between several
    static const QRegularExpression uri("content://(?:\\d+@)?([^/\\s;|&()<>`?#]*)", QRegularExpression::CaseInsensitiveOption);
    QStringList out;
    for (auto it = uri.globalMatch(plain); it.hasNext();) {
        const QString a = it.next().captured(1);
        if (!out.contains(a)) out << a;
    }
    return out;
}

QMap<QString, QString> parseProviderAuthorities(const QString &text) {
    static const QRegularExpression head("^\\s*\\[([^\\]]+)\\]:\\s*$");
    static const QRegularExpression provider("Provider\\{\\S+ ([A-Za-z0-9_.]+)/");
    QMap<QString, QString> out;
    bool inSection = false;
    QStringList pending;
    for (const QString &raw : text.split('\n')) {
        const QString line = chompCr(raw);
        if (!line.startsWith(' ') && !line.trimmed().isEmpty()) {
            inSection = line.trimmed() == "ContentProvider Authorities:";
            pending.clear();
            continue;
        }
        if (!inSection) continue;
        const auto h = head.match(line);
        if (h.hasMatch()) {
            pending = h.captured(1).split(';', Qt::SkipEmptyParts);
            continue;
        }
        const auto m = provider.match(line);
        if (m.hasMatch() && !pending.isEmpty()) {
            for (const QString &a : std::as_const(pending)) out[a.trimmed()] = m.captured(1);
            pending.clear();
        }
    }
    return out;
}

QString shellVerbProblem(const QString &command, const std::function<bool(const QString &)> &inScope) {
    const auto isPkg = [](const QString &w) { return packageNameRe().match(w).hasMatch(); };
    // the package a word names: a package name, or the package part of a component (pkg/.Cls, pkg/pkg.Cls)
    const auto pkgOf = [&](const QString &w) {
        const QString p = w.contains('/') ? w.section('/', 0, 0) : w;
        return isPkg(p) ? p : QString();
    };
    const auto namesInScope = [&](const QStringList &args) {
        for (const QString &a : args)
            if (!pkgOf(a).isEmpty() && inScope(pkgOf(a))) return true;
        return false;
    };
    // the value after one of the flags (-n com.x/.A, -p com.x)
    const auto valueAfter = [](const QStringList &args, const QStringList &flags) {
        for (int i = 0; i + 1 < args.size(); ++i)
            if (flags.contains(args[i])) return args[i + 1];
        return QString();
    };
    const auto firstWord = [](const QStringList &args) {
        for (const QString &a : args)
            if (!a.startsWith('-')) return a;
        return QString();
    };
    // services whose dump says nothing about apps, and services whose dump keeps to one app when it names one
    // most services name apps somewhere in their dump (wake locks, windows, layers, network requests, sensor clients,
    // listeners, per-app GPU stats, the settings' change history), so the ones read whole are few
    static const QSet<QString> deviceServices{"battery", "batteryproperties", "thermalservice", "hardware_properties", "uimode"};
    static const QSet<QString> appServices{"package", "activity", "meminfo", "gfxinfo", "dbinfo", "procstats", "jobscheduler", "batterystats", "appops"};
    // dumpsys activity keeps to an app in these sections (or with -p <package>)
    static const QSet<QString> activitySections{"package", "activities", "a", "services", "s", "providers", "prov", "broadcasts", "b",
                                                "processes", "p", "intents", "i", "service", "provider"};
    static const QSet<QString> intentSenders{"start", "start-activity", "startservice", "start-service", "start-foreground-service",
                                             "startforegroundservice", "broadcast", "instrument"};
    static const QSet<QString> processTools{"dumpheap", "profile", "attach-agent"};
    static const QSet<QString> pmQueries{"query-activities", "query-services", "query-receivers", "query-providers", "resolve-activity",
                                         "resolve-service"};

    const auto serviceProblem = [&](const QString &how, const QString &svc, const QStringList &args) -> QString {
        if (deviceServices.contains(svc)) return {};
        if (!appServices.contains(svc))
            return how + " " + svc + " is not among the services android.shell reads (its dump may name other apps). For device facts use "
                   "getprop, wm size, settings get <namespace> <key>. Device services: " +
                   sortedList(deviceServices).join(", ") + "; per app, naming an in-scope package: " + sortedList(appServices).join(", ") + ".";
        if (!namesInScope(args)) return how + " " + svc + " without an in-scope package dumps every app's state: name the package (" + how + " " + svc + " <package>).";
        if (svc == "activity" && !args.contains("-p") && !activitySections.contains(firstWord(args)))
            return how + " activity keeps to one app only in a section that takes a package (package, services, providers, broadcasts, processes, "
                         "activities, intents) or with -p <package>.";
        if (svc == "appops" && valueAfter(args, {"--package"}).isEmpty() && how == "dumpsys")
            return "dumpsys appops keeps to one app only with --package <package>.";
        return {};
    };
    const auto pmProblem = [&](const QStringList &args) -> QString {
        const QString sub = firstWord(args);
        const QStringList rest = args.mid(int(args.indexOf(sub)) + 1);
        if (sub == "list" && (firstWord(rest) == "packages" || firstWord(rest) == "package"))
            return "pm list packages lists every app on the device: android.packages lists them and keeps the list as evidence.";
        if ((sub == "dump" || pmQueries.contains(sub)) && !namesInScope(rest))
            return "pm " + sub + " without an in-scope package reaches every app: name the package or component (-n <package>/<class>).";
        return {};
    };
    const auto amProblem = [&](const QStringList &args) -> QString {
        const QString sub = firstWord(args);
        const QStringList rest = args.mid(int(args.indexOf(sub)) + 1);
        if (intentSenders.contains(sub)) {
            const QString component = valueAfter(rest, {"-n", "--component"}), package = valueAfter(rest, {"-p", "--package"});
            QString target = !pkgOf(component).isEmpty() ? pkgOf(component) : pkgOf(package);
            if (target.isEmpty() && sub == "instrument") target = pkgOf(rest.isEmpty() ? QString() : rest.last());
            if (target.isEmpty())
                return "am " + sub + " with an implicit intent can reach apps outside the case's scope: name the component (-n <package>/<class>) "
                                    "or the package (-p <package>).";
            if (!inScope(target)) return "am " + sub + " names " + target + ", an app outside the case's scope.";
        }
        if (processTools.contains(sub) && !namesInScope(rest))
            return "am " + sub + " reaches a process by pid or name: name the in-scope package as the process.";
        return {};
    };

    for (const QStringList &words : simpleCommands(command)) {
        for (int i = 0; i < words.size(); ++i) {
            const QString verb = words[i].section('/', -1);   // /system/bin/dumpsys too
            const QStringList rest = words.mid(i + 1);
            QString why;
            if (verb == "logcat")
                why = "android.shell does not run logcat: android.logcat acquires the device log as evidence (package= keeps to the app's process).";
            else if (verb == "bugreport" || verb == "bugreportz")
                why = "a bug report holds the state of every app on the device.";
            else if (verb == "dumpsys") {
                QStringList args = rest;
                // dumpsys's own options: -t/-T <timeout>, --pri <priority>, --proto, --dump; -l lists the services
                while (!args.isEmpty() && args.first().startsWith('-')) {
                    const QString f = args.takeFirst();
                    if ((f == "-t" || f == "-T" || f == "--pri") && !args.isEmpty()) args.removeFirst();
                    if (f == "--skip") return "dumpsys --skip dumps every other service, with every app's state.";
                    if (f == "-l" || f == "-h") args.clear();
                }
                if (args.isEmpty() && !rest.contains("-l") && !rest.contains("-h"))
                    why = "dumpsys with no service dumps the state of every app: name a service and the package (dumpsys package <package>).";
                else if (!args.isEmpty())
                    why = serviceProblem("dumpsys", args.first(), args.mid(1));
            } else if (verb == "pm") {
                why = pmProblem(rest);
            } else if (verb == "am") {
                why = amProblem(rest);
            } else if (verb == "cmd") {
                const QString svc = firstWord(rest);
                const QStringList args = rest.mid(int(rest.indexOf(svc)) + 1);
                if (svc == "package") why = pmProblem(args);
                else if (svc == "activity") why = amProblem(args);
                else if (!svc.isEmpty() && !rest.contains("-l")) why = serviceProblem("cmd", svc, args);
            } else if (verb == "service" && firstWord(rest) == "call") {
                why = "service call sends a raw binder transaction to any system service, which can reach every app's data: use the methods made for it.";
            }
            else if (verb == "content" && contentAuthorities(command).isEmpty())
                why = "content needs a content:// URI written out (content query --uri content://<authority>/...), so its provider can be checked "
                      "against the scope.";
            if (!why.isEmpty()) return why;
        }
    }
    return {};
}

QStringList shellIdentity(const QString &command) {
    for (const QStringList &words : simpleCommands(command)) {
        const QString verb = words.first().section('/', -1);
        if (verb == "su") return {"su", "0"};
        if (verb == "run-as") {
            for (int i = 1; i < words.size(); ++i) {
                if (words[i] == "--user" || words[i] == "-u") {
                    ++i;
                    continue;
                }
                if (packageNameRe().match(words[i]).hasMatch()) return {"run-as", words[i]};
                break;
            }
        }
    }
    return {};
}

QString resolveScript(const QStringList &paths) {
    QStringList quoted;
    for (const QString &p : paths) quoted << deviceQuote(p);
    // one line for each path, in order: its canonical name, or an empty line when it cannot be resolved
    return "for p in " + quoted.join(' ') + "; do readlink -f \"$p\" 2>/dev/null || echo; done";
}

PcapInfo pcapInfo(const QString &file) {
    PcapInfo info;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return info;
    info.size = f.size();
    const QByteArray head = f.read(24);
    if (head.size() < 4) return info;
    const quint32 magicLe = quint32(uchar(head[0])) | quint32(uchar(head[1])) << 8 | quint32(uchar(head[2])) << 16 | quint32(uchar(head[3])) << 24;
    if (magicLe == 0x0a0d0d0a) {   // pcapng: blocks of type, length; a packet is an enhanced, simple or obsolete packet block
        info.valid = true;
        info.ng = true;
        qint64 off = 0;
        bool little = true;
        while (off + 12 <= info.size) {
            f.seek(off);
            const QByteArray b = f.read(12);
            if (b.size() < 12) break;
            const auto u32 = [&](int at) {
                const quint32 v = quint32(uchar(b[at])) | quint32(uchar(b[at + 1])) << 8 | quint32(uchar(b[at + 2])) << 16 | quint32(uchar(b[at + 3])) << 24;
                return little ? v : ((v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24));
            };
            // a section header (0x0a0d0d0a reads the same either way) sets the byte order: its magic 0x1a2b3c4d
            if (quint32(uchar(b[0])) == 0x0a && uchar(b[1]) == 0x0d && uchar(b[2]) == 0x0d && uchar(b[3]) == 0x0a) little = uchar(b[8]) == 0x4d;
            const quint32 type = u32(0), len = u32(4);
            if (len < 12 || len % 4 || off + len > info.size) {
                info.cut = true;
                break;
            }
            if (type == 6 || type == 3 || type == 2) ++info.packets;
            off += len;
        }
        return info;
    }
    bool little;
    if (magicLe == 0xa1b2c3d4 || magicLe == 0xa1b23c4d) little = true;
    else if (magicLe == 0xd4c3b2a1 || magicLe == 0x4d3cb2a1) little = false;
    else return info;
    info.valid = head.size() == 24;
    if (!info.valid) {
        info.cut = true;
        return info;
    }
    qint64 off = 24;
    while (off < info.size) {
        f.seek(off);
        const QByteArray r = f.read(16);
        if (r.size() < 16) {
            info.cut = true;
            break;
        }
        const int at = 8;
        const quint32 incl = little ? quint32(uchar(r[at])) | quint32(uchar(r[at + 1])) << 8 | quint32(uchar(r[at + 2])) << 16 | quint32(uchar(r[at + 3])) << 24
                                    : quint32(uchar(r[at])) << 24 | quint32(uchar(r[at + 1])) << 16 | quint32(uchar(r[at + 2])) << 8 | quint32(uchar(r[at + 3]));
        if (off + 16 + qint64(incl) > info.size) {
            info.cut = true;
            break;
        }
        ++info.packets;
        off += 16 + qint64(incl);
    }
    return info;
}

QString fixedPrefix(const QString &path) {
    static const QRegularExpression special("[*?\\[{$`]");
    const auto m = special.match(path);
    if (!m.hasMatch()) return path;
    const int slash = int(path.lastIndexOf('/', m.capturedStart()));
    return slash <= 0 ? QStringLiteral("/") : path.left(slash);
}

QString deviceQuote(const QString &arg) {
    static const QRegularExpression plain("^[A-Za-z0-9_@%+=:,./-]+$");
    if (!arg.isEmpty() && plain.match(arg).hasMatch()) return arg;
    QString r = arg;
    r.replace('\'', "'\\''");
    return "'" + r + "'";
}

bool isTar(const QByteArray &head) { return head.size() >= 262 && head.mid(257, 5) == "ustar"; }

QList<TarEntry> tarEntries(const QString &file, int max, qint64 *count, qint64 *bytes) {
    QList<TarEntry> out;
    qint64 n = 0, total = 0;
    QFile f(file);
    if (f.open(QIODevice::ReadOnly)) {
        QString longName, paxPath;
        for (;;) {
            const QByteArray h = f.read(512);
            if (h.size() < 512 || h.count('\0') == 512) break;
            const auto field = [&](int off, int len) {
                const QByteArray b = h.mid(off, len);
                const int z = b.indexOf('\0');
                return z >= 0 ? b.left(z) : b;
            };
            qint64 size = 0;
            if (uchar(h[124]) & 0x80) {   // GNU base-256 for sizes beyond the octal field
                for (int i = 125; i < 136; ++i) size = (size << 8) | uchar(h[i]);
            } else {
                size = field(124, 12).trimmed().toLongLong(nullptr, 8);
            }
            const char type = h[156];
            const qint64 padded = (size + 511) / 512 * 512;
            if (type == 'L' || type == 'x' || type == 'g') {
                const QByteArray data = padded <= (1 << 20) ? f.read(padded).left(size) : QByteArray();
                if (data.isEmpty() && padded > 0 && !f.seek(f.pos() + padded)) break;
                if (type == 'L') longName = QString::fromUtf8(data.left(data.indexOf('\0') >= 0 ? data.indexOf('\0') : data.size()));
                if (type == 'x')
                    for (const QByteArray &rec : data.split('\n')) {
                        const int sp = rec.indexOf(' ');
                        if (sp > 0 && rec.mid(sp + 1).startsWith("path=")) paxPath = QString::fromUtf8(rec.mid(sp + 6));
                    }
                continue;
            }
            TarEntry e;
            e.type = type == '\0' ? '0' : type;
            e.size = size;
            if (!longName.isEmpty()) e.name = longName;
            else if (!paxPath.isEmpty()) e.name = paxPath;
            else {
                const QByteArray prefix = h.mid(257, 5) == "ustar" ? field(345, 155) : QByteArray();
                e.name = QString::fromUtf8(prefix.isEmpty() ? field(0, 100) : prefix + "/" + field(0, 100));
            }
            longName.clear();
            paxPath.clear();
            ++n;
            if (e.type == '0' || e.type == '7') total += size;
            if (out.size() < max) out << e;
            if (padded > 0 && !f.seek(f.pos() + padded)) break;
        }
    }
    if (count) *count = n;
    if (bytes) *bytes = total;
    return out;
}

bool isPng(const QByteArray &data) { return data.startsWith("\x89PNG\r\n\x1a\n"); }

QPair<int, int> pngSize(const QByteArray &data) {
    if (!isPng(data) || data.size() < 24 || data.mid(12, 4) != "IHDR") return {0, 0};
    const auto be32 = [&](int off) {
        return int((uint(uchar(data[off])) << 24) | (uint(uchar(data[off + 1])) << 16) | (uint(uchar(data[off + 2])) << 8) | uint(uchar(data[off + 3])));
    };
    return {be32(16), be32(20)};
}

QMap<QString, QString> parseIni(const QString &text) {
    QMap<QString, QString> out;
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#') || line.startsWith(';')) continue;
        const int eq = line.indexOf('=');
        if (eq <= 0) continue;
        out[line.left(eq).trimmed()] = line.mid(eq + 1).trimmed();
    }
    return out;
}

QList<SystemImage> systemImages(const QString &sdk) {
    QList<SystemImage> out;
    if (sdk.isEmpty()) return out;
    const QString root = sdk + "/system-images";
    const auto dirs = [](const QString &d) { return QDir(d).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name); };
    for (const QString &api : dirs(root))
        for (const QString &tag : dirs(root + "/" + api))
            for (const QString &abi : dirs(root + "/" + api + "/" + tag)) {
                SystemImage s;
                s.api = api;
                s.tag = tag;
                s.abi = abi;
                s.path = root + "/" + api + "/" + tag + "/" + abi;
                s.id = "system-images;" + api + ";" + tag + ";" + abi;
                QFile f(s.path + "/source.properties");
                if (f.open(QIODevice::ReadOnly)) s.description = parseIni(QString::fromUtf8(f.readAll())).value("SystemImage.TagDisplay");
                out << s;
            }
    return out;
}

QString systemImageDir(const QString &sdk, const QString &id) {
    static const QRegularExpression part("^[A-Za-z0-9._-]+$");
    const QStringList p = id.trimmed().split(';');
    if (p.size() != 4 || p[0] != "system-images") return {};
    for (const QString &s : p)
        if (!part.match(s).hasMatch() || s == "." || s == "..") return {};
    return sdk + "/system-images/" + p[1] + "/" + p[2] + "/" + p[3];
}

QStringList emulatorArgs(const EmulatorOptions &o) {
    QStringList a{"-avd", o.avd};
    if (o.port > 0) a << "-port" << QString::number(o.port);
    if (o.cold) a << "-no-snapshot-load";
    if (o.wipe) a << "-wipe-data";
    if (o.writableSystem) a << "-writable-system";
    if (o.headless) a << "-no-window";
    if (!o.proxy.isEmpty()) a << "-http-proxy" << (o.proxy.contains("://") ? o.proxy : "http://" + o.proxy);
    if (!o.tcpdumpFile.isEmpty()) a << "-tcpdump" << o.tcpdumpFile;
    a << o.extra;
    // everything after -qemu goes to QEMU itself, so it must come last; the gdbstub listens on loopback only
    if (o.gdbPort > 0) a << "-qemu" << "-gdb" << "tcp:127.0.0.1:" + QString::number(o.gdbPort);
    return a;
}

QStringList qemuArgs(const QemuOptions &o) {
    QStringList a;
    if (!o.name.isEmpty()) a << "-name" << o.name;
    const QString machine = o.arch == "aarch64" ? "virt" : "q35";
    a << "-machine" << (o.kvm ? machine + ",accel=kvm" : machine) << "-cpu" << (o.kvm ? "host" : "max");
    a << "-m" << QString::number(o.memoryMb) << "-smp" << QString::number(o.cpus);
    if (!o.drive.isEmpty()) {
        QString file = o.drive;
        file.replace(',', ",,");   // QEMU option values escape commas by doubling them
        a << "-drive" << "file=" + file + ",format=" + o.driveFormat + ",if=" + o.driveIf;
    }
    // an image under examination may hold anything: it gets no network unless asked
    a << "-nic" << (o.network == "user" ? "user,model=virtio-net-pci" : "none");
    if (o.headless) a << "-nographic";
    if (o.gdbPort > 0) a << "-gdb" << "tcp:127.0.0.1:" + QString::number(o.gdbPort);
    if (o.paused) a << "-S";
    a << o.extra;
    return a;
}

QStringList qemuImgOverlayArgs(const QString &backing, const QString &backingFormat, const QString &overlay) {
    return {"create", "-f", "qcow2", "-F", backingFormat, "-b", backing, overlay};
}

QSet<QString> emulatorOptionNames(const QString &helpAll) {
    static const QRegularExpression option("^\\s{2,}(-[A-Za-z0-9][A-Za-z0-9_-]*)(?:\\s|$)");
    QSet<QString> out;
    for (const QString &line : helpAll.split('\n')) {
        const auto m = option.match(line);
        if (m.hasMatch()) out.insert(m.captured(1));
    }
    return out;
}

EmulatorNetwork emulatorNetwork(const QString &mode, bool proxy, bool tcpdump, const QSet<QString> &options) {
    EmulatorNetwork n;
    n.mode = mode;
    const auto add = [&](const QString &flag, const QString &value) {
        if (!options.contains(flag)) {
            n.missing << flag;
            return;
        }
        n.args << flag << value;
    };
    // Wi-Fi through netsim (the WiFiPacketStream feature, on by default since the 33 emulators) bypasses the
    // emulator's own user-mode network, where -tcpdump, -http-proxy and restrict=on apply; turned off, Wi-Fi goes
    // through that network like the cellular radio
    if (mode != "full" || tcpdump || proxy) add("-feature", "-WiFiPacketStream");
    if (mode == "none") {
        // libslirp's restrict=on: the guest reaches neither this machine nor any network (no new TCP connection, no
        // UDP but DHCP and TFTP, so no DNS either); adb uses the emulator's own pipe, not the guest network
        add("-network-user-mode-options", "restrict=on");
        add("-wifi-user-mode-options", "restrict=on");
        n.notes << "no guest network: user-mode networking restricted (restrict=on) on the radio and on Wi-Fi";
    } else if (mode == "proxy") {
        n.notes << "TCP connections go through the HTTP proxy; DNS lookups and UDP (QUIC included) leave through this machine's network "
                   "without it";
    } else {
        n.notes << "full guest network: the guest reaches every network this machine reaches";
    }
    return n;
}

QStringList emulatorQuietArgs(const QSet<QString> &options) {
    QStringList a;
    if (options.contains("-no-metrics")) a << "-no-metrics";
    if (options.contains("-crash-report-mode")) a << "-crash-report-mode" << "disabled";
    return a;
}

namespace {
// A qemu-img info node, and the nodes below it (children, and backing images of a --backing-chain answer)
QString imageNodeProblem(const QJsonObject &o, int depth) {
    if (depth > 8) return "the image's description nests too deep to check";
    const QString format = o["format"].toString();
    const QString name = o["filename"].toString();
    // the protocol layer of a file (format "file", "host_device") is the file itself
    static const QSet<QString> allowed{"raw", "qcow2", "file"};
    if (!allowed.contains(format))
        return "its format is " + (format.isEmpty() ? QStringLiteral("unknown") : format) +
               ", which QEMU opens only through other files or sources it names (VMDK extents, VHDX and the like); convert it to raw "
               "or a standalone qcow2 in a derived artifact (qemu-img convert -O raw) and start that";
    for (const QString &k : {QStringLiteral("backing-filename"), QStringLiteral("full-backing-filename"), QStringLiteral("backing-filename-format")})
        if (o.contains(k)) return "its header names a backing file (" + o[k].toString() + "), which QEMU would open from this machine";
    const QJsonObject specific = o["format-specific"].toObject();
    const QJsonObject data = specific["data"].toObject();
    if (data.contains("data-file") || data.contains("data-file-raw"))
        return "its header names an external data file (" + data["data-file"].toString() + "), which QEMU would open from this machine";
    if (data.contains("extents")) return "it is made of extents in other files";
    for (const QJsonValue &c : o["children"].toArray()) {
        const QJsonObject child = c.toObject();
        const QString role = child["name"].toString();
        if (role != "file") return "it opens another image as its " + (role.isEmpty() ? QStringLiteral("child") : role) + " (" + name + ")";
        const QString why = imageNodeProblem(child["info"].toObject(), depth + 1);
        if (!why.isEmpty()) return why;
    }
    return {};
}
} // namespace

QString qemuImageProblem(const QJsonDocument &info) {
    QJsonArray chain;
    if (info.isArray()) chain = info.array();
    else if (info.isObject()) chain << info.object();
    if (chain.isEmpty()) return "qemu-img info gave no description of the image";
    const QString why = imageNodeProblem(chain.first().toObject(), 0);
    if (!why.isEmpty()) return why;
    if (chain.size() > 1) return "it is a chain of " + QString::number(chain.size()) + " images, which QEMU would open from this machine";
    return {};
}

namespace {
// key=value items of a QEMU option value (a,b=c,d), with ",," as a literal comma
QList<QPair<QString, QString>> qemuItems(const QString &value) {
    QList<QPair<QString, QString>> out;
    QString cur;
    for (int i = 0; i < value.size(); ++i) {
        if (value[i] == ',' && i + 1 < value.size() && value[i + 1] == ',') {
            cur += ',';
            ++i;
        } else if (value[i] == ',') {
            out << qMakePair(cur.section('=', 0, 0), cur.contains('=') ? cur.section('=', 1) : QString());
            cur.clear();
        } else {
            cur += value[i];
        }
    }
    out << qMakePair(cur.section('=', 0, 0), cur.contains('=') ? cur.section('=', 1) : QString());
    return out;
}
} // namespace

QString qemuExtraProblem(const QStringList &extra, const std::function<QString(const QString &)> &pathProblem) {
    // options that take no value, and are harmless
    static const QSet<QString> flags{"nographic", "no-reboot", "no-shutdown", "snapshot", "enable-kvm", "nodefaults", "no-hpet", "no-acpi",
                                     "full-screen", "usb", "no-user-config", "no-fd-bootchk", "alt-grab", "ctrl-grab", "no-quit"};
    // options whose value names nothing on this machine (checked further below where it could)
    static const QSet<QString> plain{"machine", "M", "cpu", "smp", "m", "accel", "boot", "vga", "k", "rtc", "uuid", "icount", "watchdog-action",
                                     "msg", "d", "append", "device", "global", "smbios", "audiodev", "display", "vnc", "serial", "parallel",
                                     "monitor", "qmp", "object", "sandbox"};
    // options whose value is a file this machine gives the guest (read-only)
    static const QSet<QString> files{"bios", "kernel", "initrd", "dtb"};
    // where each refused option's job is done instead
    static const QMap<QString, QString> instead{
        {"s", "gdb_port= (the gdbstub on 127.0.0.1)"}, {"gdb", "gdb_port= (the gdbstub on 127.0.0.1)"},
        {"nic", "network= (none, or user with the authorization)"}, {"net", "network="}, {"netdev", "network="},
        {"drive", "image= (attached through a copy-on-write overlay)"}, {"blockdev", "image="}, {"hda", "image="}, {"hdb", "image="},
        {"hdc", "image="}, {"hdd", "image="}, {"cdrom", "image="}, {"fda", "image="}, {"fdb", "image="}, {"sd", "image="}, {"mtdblock", "image="},
        {"pflash", "-bios"}, {"name", "nothing (nebula names the VM after the case)"}};
    // backends that reach this machine (files, sockets, terminals, devices) behind a character device
    const auto stdioOnly = [](const QString &v) {
        static const QSet<QString> ok{"stdio", "none", "null", "vc", "mon:stdio", "mon:none"};
        return ok.contains(v.section(',', 0, 0));
    };
    for (int i = 0; i < extra.size(); ++i) {
        const QString &arg = extra[i];
        if (!arg.startsWith('-')) return "extra argument " + arg + " is not an option (QEMU options start with -)";
        const QString name = arg.mid(arg.startsWith("--") ? 2 : 1);
        if (flags.contains(name) || name == "S") continue;
        if (instead.contains(name)) return "extra option " + arg + " is not allowed: use " + instead.value(name);
        if (!plain.contains(name) && !files.contains(name))
            return "extra option " + arg + " is not among those qemu.start allows (it could open files, sockets or devices of this machine, or "
                   "load code into QEMU). Allowed: " + sortedList(flags).join(", ") + ", -S, and with a value " + sortedList(plain).join(", ") + ", " +
                   sortedList(files).join(", ");
        if (i + 1 >= extra.size()) return "extra option " + arg + " needs a value";
        const QString value = extra[++i];
        if (files.contains(name)) {
            const QString why = pathProblem(value);
            if (!why.isEmpty()) return "extra option " + arg + ": " + why;
            continue;
        }
        const auto items = qemuItems(value);
        const auto has = [&](const QStringList &keys) {
            for (const auto &kv : items)
                if (keys.contains(kv.first)) return kv.first;
            return QString();
        };
        if (name == "serial" || name == "parallel" || name == "monitor" || name == "qmp") {
            if (!stdioOnly(value)) return "extra option " + arg + " " + value + " is not allowed: only stdio, none, null or vc (a socket, file or terminal reaches this machine)";
        } else if (name == "vnc") {
            static const QRegularExpression loopback("^(?:127\\.\\d+\\.\\d+\\.\\d+|localhost|\\[::1\\]):\\d+$");
            if (!loopback.match(items.first().first).hasMatch() && value != "none")
                return "extra option -vnc " + items.first().first + " is not allowed: the display would listen beyond this machine. Use 127.0.0.1:<n>";
            // each key on its own: has() names only the first match, so a harmless key before websocket= must not hide it
            for (const QString &bad : {QStringLiteral("websocket"), QStringLiteral("reverse")})
                if (!has({bad}).isEmpty()) return "extra option -vnc " + bad + "= is not allowed (it would listen or connect beyond the loopback display)";
        } else if (name == "display") {
            static const QSet<QString> kinds{"none", "gtk", "sdl", "curses", "egl-headless", "cocoa"};
            if (!kinds.contains(items.first().first)) return "extra option -display " + items.first().first + " is not allowed: none, gtk, sdl, curses, egl-headless or cocoa";
        } else if (name == "object") {
            const QString type = items.first().first;
            if (type == "secret") {
                if (!has({"data"}).isEmpty()) continue;   // refused below by the credential check, which says why
                for (const auto &kv : items)
                    if (kv.first == "file") {
                        const QString why = pathProblem(kv.second);
                        if (!why.isEmpty()) return "extra option -object secret file=: " + why;
                    }
            } else if (type != "rng-builtin") {
                return "extra option -object " + type + " is not allowed: only secret (file=) and rng-builtin";
            }
        } else if (name == "device") {
            static const QRegularExpression hostReach("^(?:vfio|vhost|usb-host|usb-redir|pci-assign|ivshmem|virtio-9p|u2f-passthru|ccid-card-passthru|"
                                                      "loader|nvdimm|pc-dimm|virtio-pmem|virtio-mem|xen|igd|guest-loader|vmcoreinfo)");
            const QString driver = items.first().first == "driver" ? items.first().second : items.first().first;
            if (hostReach.match(driver).hasMatch()) return "extra option -device " + driver + " is not allowed: it reaches this machine's devices, memory or files";
            const QString key = has({"chardev", "netdev", "drive", "fsdev", "memdev", "file", "host", "hostbus", "hostaddr", "hostdevice", "sysfsdev",
                                     "vhostfd", "fd", "socket", "path", "spice"});
            if (!key.isEmpty()) return "extra option -device " + driver + " " + key + "= is not allowed: it names a backend of this machine";
            for (const auto &kv : items)
                if (kv.first == "romfile" && !kv.second.isEmpty()) return "extra option -device romfile= is not allowed (romfile= alone turns the ROM off)";
        } else if (name == "machine" || name == "M") {
            const QString key = has({"dumpdtb", "memory-backend", "firmware", "pflash0", "pflash1", "dtb"});
            if (!key.isEmpty()) return "extra option -machine " + key + "= is not allowed: it reads or writes a file of this machine";
        } else if (name == "boot") {
            if (!has({"splash"}).isEmpty()) return "extra option -boot splash= is not allowed: it reads a file of this machine";
        } else if (name == "smbios") {
            if (!has({"file"}).isEmpty()) return "extra option -smbios file= is not allowed: it reads a file of this machine";
        } else if (name == "global") {
            if (value.contains("chardev") || value.contains("drive") || value.contains("netdev") || value.contains("file") || value.contains("romfile"))
                return "extra option -global " + value + " is not allowed: it names a backend or a file of this machine";
        } else if (name == "audiodev") {
            static const QSet<QString> drivers{"none", "pa", "pipewire", "alsa", "sdl", "coreaudio", "dsound"};
            const QString driver = items.first().first == "driver" ? items.first().second : items.first().first;
            if (!drivers.contains(driver) || !has({"path"}).isEmpty()) return "extra option -audiodev " + driver + " is not allowed (a wav or a path writes files)";
        } else if (name == "d") {
            // logging to stderr is fine; the file it would go to is -D, refused
        } else if (name == "sandbox") {
            // on, with its options, only narrows what QEMU may do
        }
    }
    return {};
}

QString qemuNetworkOf(const QStringList &argv) {
    QStringList seen;
    for (int i = 0; i + 1 < argv.size(); ++i) {
        const QString a = argv[i];
        if (a == "-nic" || a == "-net" || a == "-netdev" || a == "--nic") seen << argv[i + 1].section(',', 0, 0);
    }
    if (seen.isEmpty()) return "user";   // QEMU's default NIC, on its user-mode network
    if (seen == QStringList{"none"}) return "none";
    if (seen.size() == 1 && seen.first() == "user") return "user";
    return seen.join('+');
}

QStringList parsePackageComponents(const QString &dumpsys, const QString &package, QMap<QString, QString> *types) {
    static const QRegularExpression entry("^\\s+(?:[0-9a-f]+ )?([A-Za-z0-9_.]+/[A-Za-z0-9_.$]+)(?: filter [0-9a-f]+)?:?$");
    static const QRegularExpression provider("Provider\\{[0-9a-f]+ ([A-Za-z0-9_.]+/[A-Za-z0-9_.$]+)\\}");
    QStringList out;
    QString type;
    for (const QString &raw : dumpsys.split('\n')) {
        const QString line = chompCr(raw);
        if (!line.startsWith(' ')) {
            const QString head = line.trimmed();
            type = head.startsWith("Activity Resolver Table") ? QStringLiteral("activity")
                   : head.startsWith("Receiver Resolver Table") ? QStringLiteral("receiver")
                   : head.startsWith("Service Resolver Table")  ? QStringLiteral("service")
                   : head.startsWith("Provider Resolver Table") || head.startsWith("Registered ContentProviders") ? QStringLiteral("provider")
                                                                                                                  : QString();
            continue;
        }
        if (type.isEmpty()) continue;
        auto m = entry.match(line);
        if (!m.hasMatch()) m = provider.match(line);
        if (!m.hasMatch()) continue;
        const QString component = m.captured(1);
        if (component.section('/', 0, 0) != package) continue;
        if (!out.contains(component)) out << component;
        if (types && !types->contains(component)) types->insert(component, type);
    }
    return out;
}

QString fullComponent(const QString &component) {
    const QString pkg = component.section('/', 0, 0), cls = component.section('/', 1);
    return pkg + "/" + (cls.startsWith('.') ? pkg + cls : cls);
}

QMap<QString, bool> parseComponentSettings(const QString &dumpsys, int user) {
    static const QRegularExpression userHead("^\\s+User (\\d+):");
    static const QRegularExpression className("^\\s+([A-Za-z0-9_.$]+)$");
    QMap<QString, bool> out;
    int current = -1, listIndent = -1;
    int state = 0;   // 1: disabledComponents, 2: enabledComponents
    for (const QString &raw : dumpsys.split('\n')) {
        const QString line = chompCr(raw);
        const int indent = int(line.size() - line.trimmed().size());
        const auto u = userHead.match(line);
        if (u.hasMatch()) {
            current = u.captured(1).toInt();
            state = 0;
            continue;
        }
        const QString t = line.trimmed();
        if (t == "disabledComponents:" || t == "enabledComponents:") {
            state = t.startsWith("disabled") ? 1 : 2;
            listIndent = indent;
            continue;
        }
        if (state && indent > listIndent && className.match(line).hasMatch()) {
            if (current == user) out[t] = state == 2;
            continue;
        }
        state = 0;
    }
    return out;
}

ComponentInfo parseResolveInfo(const QString &text) {
    static const QRegularExpression flags("\\benabled=(true|false) exported=(true|false)");
    static const QRegularExpression permission("^\\s+permission=(\\S+)");
    static const QRegularExpression name("^\\s+name=(\\S+)");
    ComponentInfo c;
    for (const QString &raw : text.split('\n')) {
        const QString line = chompCr(raw);
        if (line.contains("ActivityInfo:") || line.contains("ServiceInfo:") || line.contains("ProviderInfo:")) {
            if (c.found) break;   // the first match only
            c.found = true;
            continue;
        }
        if (!c.found) continue;
        const auto f = flags.match(line);
        if (f.hasMatch()) {
            c.enabled = f.captured(1) == "true";
            c.exported = f.captured(2) == "true";
        }
        const auto p = permission.match(line);
        if (p.hasMatch() && p.captured(1) != "null") c.permission = p.captured(1);
        const auto n = name.match(line);
        if (n.hasMatch() && c.name.isEmpty()) c.name = n.captured(1);
    }
    return c;
}

// A device time as dumpsys prints it (device local time, "2024-01-02 03:04:05") with the device's time zone, in ISO
// 8601 with its offset; "" when either cannot be read
QString deviceTimeIso(const QString &local, const QString &zone) {
    const QTimeZone tz(zone.toUtf8());
    if (!tz.isValid()) return {};
    const QDateTime naive = QDateTime::fromString(local.trimmed(), "yyyy-MM-dd HH:mm:ss");
    if (!naive.isValid()) return {};
    return QDateTime(naive.date(), naive.time(), tz).toString(Qt::ISODate);
}

} // namespace Fx::Android

// --- methods ----------------------------------------------------------------------------------------------------

namespace Fx {

namespace {

using namespace Android;

constexpr int kListCap = 100;
constexpr int kShellCap = 64 * 1024;
constexpr qint64 kSummaryCap = 32ll << 20;   // how much of a log is counted and scanned for an answer

QString stamp() { return QDateTime::currentDateTimeUtc().toString("yyyyMMdd'T'HHmmss'Z'"); }

// The serial form adb gives an emulator it found on a console port
bool emulatorSerial(const QString &serial) {
    static const QRegularExpression re("^emulator-\\d+$");
    return re.match(serial).hasMatch();
}

// What a refusal says when only the authorization could allow the step: who decides, never the command that widens
// the scope (an agent would run it)
const QString kAskLead = QStringLiteral("If the authorization covers it, ask the lead to check the authorization and the case's scope.");

QString checkSerial(const QString &s) {
    static const QRegularExpression re("^[A-Za-z0-9._:\\[\\]-]+$");
    if (!re.match(s).hasMatch() || s.startsWith('-')) throw Error("not a device serial: " + s + " (android.devices lists them)");
    return s;
}

// A package name as given goes into device command lines (pm path, pidof, run-as): Android's own rule, the one the
// scope uses (segments of letters, digits and _ that start with a letter, at least two). Never changed in case:
// com.Example.App is another app than com.example.app.
QString checkPackage(const QString &p) {
    static const QRegularExpression re("^[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+$");
    if (!re.match(p).hasMatch()) throw Error("not an Android package name: " + p + " (segments of letters, digits and _ that start with a letter, as in com.example.app)");
    return p;
}

// An evidence id as given, or a file the caller names ("~/x.apk", or relative to the caller's directory)
QString evidenceRef(const Ctx &ctx, const QString &given) {
    static const QRegularExpression id("^E-\\d+$");
    const QString g = given.trimmed();
    return id.match(g).hasMatch() ? g : absPath(ctx, g);
}

RunOptions timeout(int ms) {
    RunOptions o;
    o.timeoutMs = ms;
    return o;
}

// adb, aimed at one device when a serial is given. record: through runTool, so the run is in the case's custody log
// (every step that reaches a device is); discovery outside a case runs it plainly.
RunResult adb(Ctx &ctx, const QString &serial, const QStringList &args, const RunOptions &o = timeout(60000), bool record = true) {
    QStringList a;
    if (!serial.isEmpty()) a << "-s" << serial;
    a << args;
    return record ? runTool(ctx, "adb", a, o) : run(requireTool("adb"), a, o);
}

QString adbText(Ctx &ctx, const QString &serial, const QStringList &args, bool record = true, int timeoutMs = 60000) {
    const RunResult r = adb(ctx, serial, args, timeout(timeoutMs), record);
    // the command as records show it, and what the device answered masked like its output: either can carry a
    // credential, and the message reaches the caller as it is
    if (!r.ok()) throw Error(commandLine("adb", r.args).left(300) + " failed: " + Patterns::redactText(r.errText(800)));
    QString t = QString::fromUtf8(r.out);
    t.replace("\r\n", "\n");
    return t;
}

struct DeviceInfo {
    QString serial;
    QMap<QString, QString> props;
    QString model() const { return props.value("ro.product.model"); }
    QString fingerprint() const { return props.value("ro.build.fingerprint"); }
    int sdk() const { return props.value("ro.build.version.sdk").toInt(); }
    // what the device says it is: a serial can be set to anything ("emulator-5554" on a phone), the build cannot
    // claim the emulator's kernel without being one; the serial's form only when the device was not asked
    bool emulator() const {
        if (props.isEmpty()) return emulatorSerial(serial);
        return props.value("ro.kernel.qemu") == "1" || props.value("ro.boot.qemu") == "1";
    }
    // what an acquisition came from: "<serial> <model> <fingerprint>"
    QString label() const {
        QStringList l{serial};
        if (!model().isEmpty()) l << model();
        if (!fingerprint().isEmpty()) l << fingerprint();
        return l.join(' ');
    }
    QJsonObject summary() const {
        QJsonObject o;
        const QList<QPair<const char *, const char *>> keys = {
            {"model", "ro.product.model"}, {"manufacturer", "ro.product.manufacturer"}, {"release", "ro.build.version.release"},
            {"sdk", "ro.build.version.sdk"}, {"abilist", "ro.product.cpu.abilist"}, {"fingerprint", "ro.build.fingerprint"},
            {"build_type", "ro.build.type"}, {"security_patch", "ro.build.version.security_patch"}, {"debuggable", "ro.debuggable"},
            {"timezone", "persist.sys.timezone"}, {"kernel_qemu", "ro.kernel.qemu"}, {"boot_qemu", "ro.boot.qemu"}};
        for (const auto &k : keys)
            if (props.contains(k.second)) o[k.first] = props.value(k.second);
        return o;
    }
};

DeviceInfo identify(Ctx &ctx, const QString &serial, bool record = true) {
    DeviceInfo d;
    d.serial = serial;
    d.props = parseGetprop(adbText(ctx, serial, {"shell", "getprop"}, record));
    return d;
}

// adb's version as `adb version` gives it: the protocol line and the platform-tools release ("Android Debug Bridge
// version 1.0.41; Version 35.0.2-12147458"), read once for each adb binary
QString adbVersion() {
    static QHash<QString, QString> known;
    const QString path = findTool("adb");
    if (path.isEmpty()) return {};
    const QFileInfo fi(path);
    const QString key = path + "|" + QString::number(fi.lastModified().toMSecsSinceEpoch()) + "|" + QString::number(fi.size());
    if (!known.contains(key)) {
        QStringList lines;
        for (const QString &l : QString::fromUtf8(run(path, {"version"}, timeout(20000)).out).split('\n')) {
            const QString t = l.trimmed();
            if (t.startsWith("Android Debug Bridge") || t.startsWith("Version ")) lines << t;
        }
        known[key] = lines.isEmpty() ? toolVersion("adb") : lines.join("; ");
    }
    return known.value(key);
}

QJsonObject acquisitionMeta(const QString &source, const QString &method, const DeviceInfo &d, const QString &description) {
    return {{"source", source}, {"method", method}, {"tool", "adb"}, {"tool_version", adbVersion()},
            {"acquired_from", d.label()}, {"description", description}};
}

QString stateHint(const QString &state) {
    if (state == "unauthorized") return "accept the USB debugging prompt (RSA key) on the device, then list again";
    if (state == "offline") return "the device does not answer: reconnect it, or restart adb (adb kill-server)";
    if (state.startsWith("no permissions")) return "this user cannot open the USB device: install udev rules for it (Arch: android-udev) and reconnect";
    if (state == "recovery" || state == "sideload" || state == "bootloader") return "the device is in " + state + " mode, not booted into Android";
    return "not online (" + state + ")";
}

// The apps installed on the device, system apps too (theirs hold contacts, messages, accounts)
QStringList installedPackages(Ctx &ctx, const QString &serial) {
    QStringList out;
    for (const PackageEntry &e : parsePackageList(adbText(ctx, serial, {"shell", "pm list packages"}))) out << e.package;
    return out;
}

// Package names are case-sensitive, but shared storage is not: the app-specific folder a path names there is also the
// folder of every installed app whose name differs only in letter case. Those apps the scope does not cover.
QStringList sameFolderApps(const Case &c, const QStringList &installed, const QString &package) {
    QStringList out;
    for (const QString &p : installed)
        if (p != package && p.compare(package, Qt::CaseInsensitive) == 0 && !c.packageInScope(p)) out << p;
    return out;
}

// Apps installed on the device that a shell command reaches and the scope does not cover
struct AppsReached {
    QStringList named;        // by name, as written and as the shell joins it ("com.oth''er.app")
    QStringList sameFolder;   // through an app folder of shared storage that is theirs too (see sameFolderApps)
    bool isEmpty() const { return named.isEmpty() && sameFolder.isEmpty(); }
};
AppsReached outOfScopeAppsReached(Ctx &ctx, const QString &serial, const QString &command) {
    static const QRegularExpression token("[A-Za-z0-9_.]+");
    QString joined = command;
    joined.remove('\'').remove('"').remove('\\');
    QSet<QString> words;
    for (const QString &text : {command, joined})
        for (auto it = token.globalMatch(text); it.hasNext();) {
            QString w = it.next().captured(0);
            words.insert(w);
            while (w.endsWith('.')) w.chop(1);   // "com.other.app." ends a sentence
            while (w.startsWith('.')) w.remove(0, 1);
            words.insert(w);
        }
    QStringList shared;   // packages named by app folders of shared storage, as checkShellPaths reads the paths
    for (const QString &raw : commandPaths(command)) {
        const AppLocation loc = appLocation(cleanDevicePath(fixedPrefix(raw)));
        if (loc.shared) shared << loc.package;
    }
    const Case &c = ctx.kase();
    const QStringList installed = installedPackages(ctx, serial);
    AppsReached out;
    for (const QString &p : installed)
        // "android" (the framework) is a word in every other command, and not an app's storage
        if (p.contains('.') && words.contains(p) && !c.packageInScope(p)) out.named << p;
    for (const QString &s : std::as_const(shared))
        for (const QString &p : sameFolderApps(c, installed, s))
            if (!out.named.contains(p) && !out.sameFolder.contains(p)) out.sameFolder << p;
    return out;
}

// The paths a device shell command names, against the same rules as android.pull: an app's storage needs the app in
// scope, a pattern or variable over the folders of every app is refused (it would match apps outside the scope), and
// so are the keystore and the account databases. Runs before any tool. A best effort on the command's text; the
// device's scope is the guarantee.
// One device path against the scope rules android.pull and android.shell share. shown: the path as the caller wrote it
// (a pattern, or the name it resolved from).
void checkDevicePath(const Case &c, const QString &path, const QString &shown) {
    const QString from = shown == path ? QString() : " (" + shown + ")";
    if (isDeviceAlias(path))
        throw Refused("refused: " + path + from + " reaches the device's files under another name (a process's root, working directory or "
                      "open files, /data_mirror, adopted storage), where the scope rules cannot follow it. Name the path itself.");
    if (holdsAppSecrets(path))
        throw Refused("refused: " + path + from + " holds the keys or accounts of every app on the device, including apps outside the case's scope.");
    if (holdsEveryApp(path))
        throw Refused("refused: " + path + from + " holds data of every app on the device (their storage, the system's records of them, or a "
                      "partition), including apps outside the case's scope. Name the authorized app's folders (/data/data/<package>/..., "
                      "/sdcard/Android/data/<package>/...) or user folders (/sdcard/Download, ...).");
    const AppLocation loc = appLocation(path);
    if (loc.user < 0) throw Refused("refused: " + path + from + " names a user id outside Android's range (0 to " + QString::number(kMaxAndroidUser) + ").");
    if (!loc.package.isEmpty()) c.requirePackage(loc.package);
}

// The paths a device shell command names, against the same rules as android.pull: an app's storage needs the app in
// scope; folders that hold every app's data (a pattern over them too), the keystore, the account databases and names
// that reach files under another name are refused. Runs before any tool. A best effort on the command's text; the
// device's scope is the guarantee.
void checkShellPaths(const Case &c, const QString &command) {
    for (const QString &raw : commandPaths(command)) {
        const QString path = cleanDevicePath(raw);
        if (path.isEmpty()) continue;
        const QString fixed = cleanDevicePath(fixedPrefix(raw));
        if (fixed == path) {
            checkDevicePath(c, path, raw);
            continue;
        }
        // a pattern: refused where it could match a process's view of the files or every app's folders; otherwise
        // what it is fixed to is checked (a pattern inside one app's folder stays in it)
        if (isDeviceAlias(path) || fixed == "/proc" || fixed.startsWith("/proc/"))
            throw Refused("refused: " + raw + " is a pattern under /proc, which can match a process's root, working directory or open files, "
                          "where the scope rules cannot follow it.");
        if (holdsEveryApp(fixed))
            throw Refused("refused: " + raw + " is a pattern over " + fixed + ", which holds data of every app on the device, including apps "
                          "outside the case's scope. Name the authorized app's folder (/data/data/<package>/..., /sdcard/Android/data/<package>/...).");
        checkDevicePath(c, fixed, raw);
    }
}

// Device paths as the device names them: each resolved with readlink -f as identity (the shell user, su 0, run-as
// <package>), in one adb call. "" for a path the device cannot resolve (missing, or not visible to that identity).
QStringList resolveOnDevice(Ctx &ctx, const QString &serial, const QStringList &paths, const QStringList &identity) {
    if (paths.isEmpty()) return {};
    const QString script = resolveScript(paths);
    const QString line = identity.isEmpty() ? script : identity.join(' ') + " sh -c " + deviceQuote(script);
    const RunResult r = adb(ctx, serial, {"shell", line}, timeout(30000));
    QStringList lines = QString::fromUtf8(r.out).split('\n');
    for (QString &l : lines) l = chompCr(l).trimmed();
    QStringList out;
    for (int i = 0; i < paths.size(); ++i) out << (r.started && i < lines.size() ? cleanDevicePath(lines[i]) : QString());
    return out;
}

// The paths of a shell command, resolved on the device as the command's identity, against the scope rules: a link
// (or /sdcard, /data/user/0, ...) leads where its target is, and the target is what is checked
void checkResolvedShellPaths(Ctx &ctx, const QString &serial, const QString &command) {
    QStringList paths;
    for (const QString &raw : commandPaths(command)) {
        const QString fixed = cleanDevicePath(fixedPrefix(raw));
        if (!fixed.isEmpty() && fixed != "/" && !paths.contains(fixed)) paths << fixed;
    }
    const QStringList resolved = resolveOnDevice(ctx, serial, paths, shellIdentity(command));
    for (int i = 0; i < paths.size(); ++i)
        if (!resolved[i].isEmpty() && resolved[i] != paths[i]) checkDevicePath(ctx.kase(), resolved[i], paths[i]);
}

// authority -> package, for the content providers registered on the device
QMap<QString, QString> providerAuthorities(Ctx &ctx, const QString &serial) {
    return parseProviderAuthorities(adbText(ctx, serial, {"shell", "dumpsys package providers"}, true, 120000));
}

// The emulator sends every connection through its HTTP proxy: one on this machine (the case's proxy.start) or a host
// the scope covers, never a third party. Returns the proxy as the emulator gets it, built from the host that was
// checked.
QString emulatorProxy(const Case &c, const QString &given) {
    static const QRegularExpression re("^(https?://)?([A-Za-z0-9.-]+):(\\d{1,5})$", QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(given.trimmed());
    const int port = m.captured(3).toInt();
    if (!m.hasMatch() || port < 1 || port > 65535) throw Error("proxy must be host:port (127.0.0.1:8080)");
    const QString host = Case::normalizedHost(m.captured(2));
    static const QRegularExpression loopback("^(?:localhost|127\\.\\d+\\.\\d+\\.\\d+)$");
    if (host.isEmpty() || (!loopback.match(host).hasMatch() && !c.hostInScope(host)))
        throw Refused("refused: the emulator would send all of its traffic through " + (host.isEmpty() ? m.captured(2) : host) +
                      ", which is neither this machine nor a host in the case's scope. Use the case's proxy (proxy.start, 127.0.0.1:8080)" +
                      (host.isEmpty() ? QString(".") : ". " + kAskLead));
    return m.captured(1).toLower() + host + ":" + QString::number(port);
}

// QEMU arguments the caller adds. They are typed into a pane and kept in the record, so none may carry a credential
// (QEMU reads secrets from files: -object secret,id=...,file=), and none may name the case's evidence, which QEMU would
// open directly instead of through the overlay.
void checkQemuExtra(const Case &c, const QStringList &extra) {
    static const QRegularExpression inlineSecret("(?:^|,)data=");
    static const QRegularExpression secretId("(?:^|,)id=([A-Za-z][A-Za-z0-9._-]*)(?:,|$)");
    // how QEMU options name a secret: by the id of its -object secret (password-secret=vnc0, key-secret=luks0)
    static const QRegularExpression reference("(^|,)[a-z][a-z0-9-]*-secret=([A-Za-z][A-Za-z0-9._-]*)(?=,|$)");
    const QString evDir = QDir(c.path("evidence")).canonicalPath();
    const auto isObject = [&](int i) { return i > 0 && (extra[i - 1] == "-object" || extra[i - 1] == "--object") && extra[i].startsWith("secret,"); };
    // the ids of the file secrets extra declares: a reference to one of those holds no credential, though its name
    // says "secret", and is taken out of what the credential check reads (a reference to anything else is not)
    QSet<QString> declared;
    for (int i = 0; i < extra.size(); ++i)
        if (isObject(i) && !inlineSecret.match(extra[i]).hasMatch()) {
            const auto m = secretId.match(extra[i]);
            if (m.hasMatch()) declared.insert(m.captured(1));
        }
    QStringList checked = extra;
    for (QString &a : checked) {
        QString kept;
        qsizetype last = 0;
        for (auto it = reference.globalMatch(a); it.hasNext();) {
            const auto m = it.next();
            if (!declared.contains(m.captured(2))) continue;
            kept += a.mid(last, m.capturedStart() - last) + m.captured(1);
            last = m.capturedEnd();
        }
        a = kept + a.mid(last);
    }
    // read as a command, the way records show it: a credential flag's value in the next argument counts too
    const QStringList shown = Patterns::redactArgv(QStringList{"qemu"} + checked).mid(1);
    for (int i = 0; i < extra.size(); ++i) {
        const QString &a = extra[i];
        const bool secretObject = isObject(i) && inlineSecret.match(a).hasMatch();
        const QString masked = i < shown.size() ? shown[i] : Patterns::redactText(checked[i]);
        if (secretObject || masked != checked[i])
            throw Refused("refused: " + (secretObject ? QStringLiteral("an -object secret with data= in extra") : "extra argument " + masked.left(200) + " (masked here)") +
                          " carries a credential, which would be typed into the pane and kept in the record. Give QEMU secrets as files: "
                          "-object secret,id=<id>,file=<path>, named by their id (password-secret=<id>).");
        // read with ./ and // taken out, as the file system reads a path
        QString plain = a;
        plain.replace('\\', '/');
        while (plain.contains("/./")) plain.replace("/./", "/");
        while (plain.contains("//")) plain.replace("//", "/");
        if (plain.contains("evidence/E-") || (!evDir.isEmpty() && plain.contains(evDir)))
            throw Refused("refused: extra arguments must not name the case's evidence (" + a + "): QEMU would open the original. "
                          "Give the disk as image=, which attaches it through a copy-on-write overlay.");
    }
    // then what each option does: an allowlist, and the files it names checked by their canonical path
    const auto pathProblem = [&](const QString &value) -> QString {
        if (!QDir::isAbsolutePath(value)) return value + " is not an absolute path (a relative one would be read from the pane's folder, inside the case)";
        const QString canon = QFileInfo(value).canonicalFilePath();
        const QString path = canon.isEmpty() ? QDir::cleanPath(value) : canon;
        if (!evDir.isEmpty() && (path == evDir || path.startsWith(evDir + "/")))
            return value + " is the case's evidence, which QEMU would open directly. Give the disk as image=, which attaches it through a copy-on-write overlay.";
        return {};
    };
    const QString why = qemuExtraProblem(extra, pathProblem);
    if (!why.isEmpty()) throw Refused("refused: " + why + ".");
}

// The package an APK declares: aapt2's badging, checked against the manifest's package attribute (aapt2 dump
// packagename), or apkanalyzer's application id without aapt2. Two names that disagree are refused: the scope check
// would not know which app it checked.
Badging readBadging(Ctx &ctx, const QString &apk, const QString &shownAs) {
    if (!findTool("aapt2").isEmpty()) {
        const RunResult r = runTool(ctx, "aapt2", {"dump", "badging", apk}, timeout(120000));
        const Badging b = parseBadging(QString::fromUtf8(r.out));
        if (!b.package.isEmpty()) {
            const RunResult n = runTool(ctx, "aapt2", {"dump", "packagename", apk}, timeout(120000));
            const QString manifest = parsePackageName(QString::fromUtf8(n.out));
            if (n.ok() && !manifest.isEmpty() && manifest != b.package)
                throw Refused("refused: aapt2 reads two package names from " + shownAs + ": " + b.package + " (badging) and " + manifest +
                              " (the manifest's package), so its scope cannot be checked.");
            return b;
        }
    }
    if (!findTool("apkanalyzer").isEmpty()) {
        const RunResult r = runTool(ctx, "apkanalyzer", {"manifest", "application-id", apk}, timeout(120000));
        Badging b;
        b.package = QString::fromUtf8(r.out).trimmed().section('\n', 0, 0).trimmed();
        return b;
    }
    return {};
}

QString avdHome() {
    const QString direct = qEnvironmentVariable("ANDROID_AVD_HOME");
    if (!direct.isEmpty()) return direct;
    const QString user = qEnvironmentVariable("ANDROID_USER_HOME");
    if (!user.isEmpty()) return user + "/avd";
    const QString legacy = qEnvironmentVariable("ANDROID_SDK_HOME");
    if (!legacy.isEmpty()) return legacy + "/.android/avd";
    return QDir::homePath() + "/.android/avd";
}

QString readText(const QString &path) { return QString::fromUtf8(readCapped(path, 1 << 20)); }

// The AVDs described by <avd home>/<name>.ini and their config.ini
QJsonArray avdRecords() {
    QJsonArray out;
    const QString home = avdHome();
    for (const QString &ini : QDir(home).entryList({"*.ini"}, QDir::Files, QDir::Name)) {
        const QMap<QString, QString> top = parseIni(readText(home + "/" + ini));
        QString path = top.value("path");
        if (path.isEmpty() || !QFileInfo(path).isDir()) path = home + "/" + top.value("path.rel", ini.chopped(4) + ".avd").section('/', -1);
        const QMap<QString, QString> cfg = parseIni(readText(path + "/config.ini"));
        QStringList sysdir = cfg.value("image.sysdir.1").split('/', Qt::SkipEmptyParts);
        QJsonObject o{{"name", ini.chopped(4)}, {"path", path}, {"target", top.value("target")}, {"abi", cfg.value("abi.type")},
                      {"device", cfg.value("hw.device.name")}, {"tag", cfg.value("tag.id")}};
        if (sysdir.size() == 4) o["image"] = sysdir.join(';');
        if (cfg.value("PlayStore.enabled") == "yes" || cfg.value("PlayStore.enabled") == "true") o["play_store"] = true;
        out << o;
    }
    return out;
}

QStringList emulatorListAvds() {
    const QString emu = findTool("emulator");
    if (emu.isEmpty()) return {};
    static const QRegularExpression name("^[A-Za-z0-9._-]+$");
    QStringList out;
    for (const QString &l : QString::fromUtf8(run(emu, {"-list-avds"}, timeout(20000)).out).split('\n'))
        if (name.match(l.trimmed()).hasMatch()) out << l.trimmed();
    return out;
}

QStringList onlineEmulators() {
    QStringList out;
    const QString path = findTool("adb");
    if (path.isEmpty()) return out;
    for (const AdbDevice &d : parseDevices(QString::fromUtf8(run(path, {"devices"}, timeout(20000)).out)))
        if (d.serial.startsWith("emulator-")) out << d.serial;
    return out;
}

QString emulatorAvdName(Ctx &ctx, const QString &serial, bool record) {
    const RunResult r = adb(ctx, serial, {"emu", "avd", "name"}, timeout(15000), record);
    if (!r.ok()) return {};
    const QString first = QString::fromUtf8(r.out).split('\n').value(0).trimmed();
    return first == "OK" ? QString() : first;
}

QString derivedIdOf(const QString &dir) { return QFileInfo(dir).fileName().section('-', 0, 1); }

// Closes an artifact whose step stopped (failDerived) without hiding why the step stopped: a failure to record that
// is left for case.verify, which lists the artifact as open.
void failQuietly(Case &c, const QString &dir, const QString &why, const QString &actor) {
    try {
        c.failDerived(dir, why, {}, actor);
    } catch (const std::exception &) {
    }
}

// A parameter the caller set: clients send null or "" for a field they leave empty
bool given(const QJsonObject &p, const QString &key) {
    const QJsonValue v = p[key];
    return !v.isUndefined() && !v.isNull() && !(v.isString() && v.toString().trimmed().isEmpty());
}

int intParam(const QJsonObject &p, const QString &key, int def, int lo, int hi) {
    if (!given(p, key)) return def;
    const QJsonValue v = p[key];
    bool ok = v.isDouble();
    const int n = ok ? int(v.toDouble()) : v.toString().toInt(&ok);
    if (!ok || n < lo || n > hi) throw Error(QString("%1 must be a number from %2 to %3").arg(key).arg(lo).arg(hi));
    return n;
}

QJsonArray capped(const QJsonArray &a, int cap, QJsonObject &out, const QString &key, const QString &where) {
    if (a.size() <= cap) return a;
    QJsonArray first;
    for (int i = 0; i < cap; ++i) first << a[i];
    out["truncated"] = QString("%1 more %2, see %3").arg(a.size() - cap).arg(key, where);
    return first;
}

// --- the emulators nebula started, machine-wide ----------------------------------------------------------------
//
// <state dir>/emulators/<serial>.json: which case started the emulator on that serial (its folder), the AVD, the
// process when nebula started it itself, and the session folder. A case stops only the emulators it started, or one
// whose serial its scope lists by name; another case's emulator, booting or running, is not its to stop.

QString registryFile(const QString &serial) { return Paths::stateDir() + "/emulators/" + safeName(serial) + ".json"; }

QJsonObject registryEntry(const QString &serial) {
    return QJsonDocument::fromJson(readCapped(registryFile(serial), 1 << 16)).object();
}

void writeRegistry(const QString &serial, const QJsonObject &o) {
    QDir().mkpath(QFileInfo(registryFile(serial)).absolutePath());
    writeFile(registryFile(serial), QJsonDocument(o).toJson());
}

QString canonicalDir(const QString &dir) {
    const QString c = QFileInfo(dir).canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath(dir) : c;
}

// A registry entry whose emulator is still there: listed by adb (in any state), or started in the last two minutes
// (an emulator that boots is not listed for its first seconds)
bool registryLive(const QJsonObject &e, const QStringList &listed) {
    if (e.isEmpty() || !e["stopped_by"].toObject().isEmpty()) return false;
    if (listed.contains(e["serial"].toString())) return true;
    const QDateTime started = QDateTime::fromString(e["started"].toString(), Qt::ISODateWithMs);
    return started.isValid() && started.secsTo(QDateTime::currentDateTimeUtc()) < 120;
}

// The options this emulator binary lists in -help-all, read once for each binary (it starts no emulator)
QSet<QString> emulatorOptions(const QString &emulator) {
    static QHash<QString, QSet<QString>> known;
    const QFileInfo fi(emulator);
    const QString key = emulator + "|" + QString::number(fi.lastModified().toMSecsSinceEpoch()) + "|" + QString::number(fi.size());
    if (!known.contains(key)) known[key] = emulatorOptionNames(QString::fromUtf8(run(emulator, {"-help-all"}, timeout(30000)).out));
    return known.value(key);
}

// Pkg.Revision of the source.properties an SDK package keeps at its root ("" when there is none, or when pathPrefix
// is given and the file belongs to another package: Pkg.Path names it, "emulator", "cmdline-tools;latest")
QString sdkRevision(const QString &packageDir, const QString &pathPrefix = {}) {
    const QMap<QString, QString> props = parseIni(readText(packageDir + "/source.properties"));
    if (!pathPrefix.isEmpty() && props.contains("Pkg.Path") && !props.value("Pkg.Path").startsWith(pathPrefix)) return {};
    return props.value("Pkg.Revision");
}

// The emulator package's revision, from the source.properties next to the binary that runs
QString emulatorRevision(const QString &emulator) {
    const QString real = QFileInfo(emulator).canonicalFilePath();
    const QString rev = sdkRevision(QFileInfo(real.isEmpty() ? emulator : real).absolutePath(), "emulator");
    return rev.isEmpty() ? toolVersion("emulator") : rev;
}

// avdmanager's command-line tools revision (cmdline-tools/<v>/bin/avdmanager -> cmdline-tools/<v>/source.properties):
// avdmanager has no version option
QString avdmanagerRevision() {
    const QString path = findTool("avdmanager");
    if (path.isEmpty()) return {};
    const QString real = QFileInfo(path).canonicalFilePath();
    QDir bin = QFileInfo(real.isEmpty() ? path : real).absoluteDir();
    return sdkRevision(bin.absolutePath() + "/..", "cmdline-tools");
}

// What an AVD is made of, for the lab record: its config.ini (hash and path) and the system image it boots, with the
// image's revision from its source.properties
QJsonObject avdLabRecord(const QString &avd) {
    QJsonObject o{{"avd", avd}};
    QString path;
    for (const QJsonValue &v : avdRecords())
        if (v.toObject()["name"].toString() == avd) path = v.toObject()["path"].toString();
    if (path.isEmpty()) return o;
    o["avd_path"] = path;
    const QByteArray config = readCapped(path + "/config.ini", 1 << 20);
    if (config.isEmpty()) return o;
    o["avd_config_sha256"] = sha256Hex(config);
    const QMap<QString, QString> cfg = parseIni(QString::fromUtf8(config));
    const QString sysdir = cfg.value("image.sysdir.1");
    const QStringList parts = sysdir.split('/', Qt::SkipEmptyParts);
    if (parts.size() == 4 && parts[0] == "system-images") {
        o["image_id"] = parts.join(';');
        const QString sdk = androidSdk();
        const QString dir = sdk.isEmpty() ? QString() : systemImageDir(sdk, parts.join(';'));
        if (!dir.isEmpty()) {
            const QMap<QString, QString> props = parseIni(readText(dir + "/source.properties"));
            if (props.contains("Pkg.Revision")) o["image_revision"] = props.value("Pkg.Revision");
            if (props.contains("AndroidVersion.ApiLevel")) o["image_api"] = props.value("AndroidVersion.ApiLevel");
            if (props.contains("Pkg.Desc")) o["image_description"] = props.value("Pkg.Desc");
        }
    }
    for (const char *k : {"hw.device.name", "abi.type", "tag.id", "PlayStore.enabled"})
        if (cfg.contains(k)) o[QString("config_") + QString(k).replace('.', '_')] = cfg.value(k);
    return o;
}

// The environment an emulator gets from nebula: every https download it would make (its daily update check, crash
// reports) goes to a closed port on this machine, connections to this machine go direct, and http_proxy, which the
// emulator would take as the guest's proxy, is the proxy of network=proxy or nothing
QStringList emulatorEnv(const QString &proxy) {
    QStringList env{"https_proxy=http://127.0.0.1:9", "HTTPS_PROXY=http://127.0.0.1:9", "no_proxy=127.0.0.1,localhost,::1",
                    "NO_PROXY=127.0.0.1,localhost,::1"};
    if (!proxy.isEmpty()) env << "http_proxy=" + (proxy.contains("://") ? proxy : "http://" + proxy);
    return env;
}

} // namespace

QList<Method> androidMethods() {
    QList<Method> m;
    const QJsonObject serialProp = str("device serial, from android.devices (emulator-5554, R58M12345, 192.168.1.20:5555)");

    // --- devices ----------------------------------------------------------------------------------------------

    m << Method{
        "android.devices",
        "Connected Android devices and emulators (`adb devices -l`). For each online one: its identity from getprop (model, "
        "manufacturer, Android release and SDK, ABIs, build fingerprint and type, security patch, time zone, emulator flags), "
        "the SELinux mode, whether an su binary exists (looked up with `which`, never run) and the device clock's offset from "
        "this machine in seconds. Inside a case, in_scope says whether the case covers the device; devices outside it are "
        "listed but not queried.",
        schema({}), Method::Read, false,
        [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
            const QString path = requireTool("adb");
            const bool inCase = ctx.hasCase();
            QJsonArray out;
            for (const AdbDevice &d : parseDevices(adbText(ctx, {}, {"devices", "-l"}, false))) {
                QJsonObject o{{"serial", d.serial}, {"state", d.state}, {"emulator", emulatorSerial(d.serial)}};
                for (auto it = d.attrs.begin(); it != d.attrs.end(); ++it) o[it.key()] = it.value();
                const bool inScope = inCase && ctx.kase().deviceInScope(d.serial);
                if (inCase) o["in_scope"] = inScope;
                if (d.state != "device") {
                    o["note"] = stateHint(d.state);
                } else if (inCase && !inScope) {
                    o["note"] = "outside the case's scope, so not queried. If it is an examiner-controlled device the authorization covers, ask the lead "
                                "to check the authorization and the case's scope.";
                } else {
                    try {
                        const DeviceInfo info = identify(ctx, d.serial, false);
                        o["props"] = info.summary();
                        o["emulator"] = info.emulator();
                        const RunResult se = adb(ctx, d.serial, {"shell", "getenforce"}, timeout(20000), false);
                        o["selinux"] = se.ok() ? QString::fromUtf8(se.out).trimmed() : QStringLiteral("unknown");
                        const RunResult su = adb(ctx, d.serial, {"shell", "which su"}, timeout(20000), false);
                        const QString suPath = QString::fromUtf8(su.out).trimmed();
                        o["su"] = su.ok() && suPath.startsWith('/') ? QJsonValue(suPath) : QJsonValue(false);
                        const RunResult date = adb(ctx, d.serial, {"shell", "date +%s"}, timeout(20000), false);
                        bool ok = false;
                        const qint64 secs = QString::fromUtf8(date.out).trimmed().toLongLong(&ok);
                        if (date.ok() && ok) o["clock_offset_s"] = double(secs - QDateTime::currentSecsSinceEpoch());
                    } catch (const Error &e) {
                        o["error"] = e.message();
                    }
                }
                out << o;
            }
            QJsonObject r{{"adb", path}, {"adb_version", adbVersion()}, {"count", out.size()}, {"devices", out}};
            if (out.isEmpty())
                r["hint"] = "no device: start an emulator (emulator.list shows the AVDs, emulator.start boots one) or connect a device with USB debugging on";
            return r;
        }};

    m << Method{
        "android.packages",
        "The apps installed on a device (`pm list packages -f -U --show-versioncode`): package, APK path, uid, versionCode and "
        "whether the case covers it (in-scope apps first). third_party=false includes system apps. The raw list is kept as "
        "evidence (save=false skips that); the answer holds the first 100.",
        schema({{"serial", serialProp}, {"filter", str("only packages whose name contains this")},
                {"third_party", boolean("only apps the user installed (pm -3), default true")},
                {"save", boolean("keep the raw list as evidence, default true")}},
               {"serial"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            const bool third = p["third_party"].toBool(true);
            QStringList cmd{"pm", "list", "packages", "-f", "-U", "--show-versioncode"};
            if (third) cmd << "-3";
            QString text = adbText(ctx, serial, {"shell", cmd.join(' ')});
            QList<PackageEntry> list = parsePackageList(text);
            if (list.isEmpty() && text.contains("Unknown option")) {   // pm before Android 9 knows neither -U nor --show-versioncode
                cmd = QStringList{"pm", "list", "packages", "-f"};
                if (third) cmd << "-3";
                text = adbText(ctx, serial, {"shell", cmd.join(' ')});
                list = parsePackageList(text);
            }
            std::sort(list.begin(), list.end(), [&](const PackageEntry &a, const PackageEntry &b) {
                const bool sa = c.packageInScope(a.package), sb = c.packageInScope(b.package);
                return sa != sb ? sa : a.package < b.package;
            });
            const QString filter = p["filter"].toString().trimmed();
            QJsonArray rows;
            int inScope = 0;
            for (const PackageEntry &e : std::as_const(list)) {
                if (!filter.isEmpty() && !e.package.contains(filter, Qt::CaseInsensitive)) continue;
                const bool s = c.packageInScope(e.package);
                inScope += s;
                QJsonObject o{{"package", e.package}, {"in_scope", s}};
                if (!e.path.isEmpty()) o["path"] = e.path;
                if (!e.uid.isEmpty()) o["uid"] = e.uid;
                if (!e.versionCode.isEmpty()) o["version_code"] = e.versionCode;
                rows << o;
            }
            QJsonObject out{{"serial", serial}, {"third_party", third}, {"count", rows.size()}, {"in_scope", inScope}};
            QString where = "the device (save=true keeps the list)";
            if (p["save"].toBool(true)) {
                const DeviceInfo info = identify(ctx, serial);
                const QJsonObject e = c.addEvidenceData(text.toUtf8(), "packages-" + serial + "-" + stamp() + ".txt",
                                                        acquisitionMeta("device " + serial + ": " + cmd.join(' '), "adb shell pm list packages", info,
                                                                        QString("installed %1apps listed on %2").arg(third ? "third-party " : "", info.label())),
                                                        ctx.actor);
                out["evidence"] = e["id"];
                where = "evidence " + e["id"].toString();
            }
            out["packages"] = capped(rows, kListCap, out, "packages", where);
            return out;
        }};

    // --- acquisition ------------------------------------------------------------------------------------------

    m << Method{
        "android.pull_apk",
        "Acquires an installed app from a device: `pm path` finds the base APK and its splits, each is pulled with "
        "`adb pull -a` (keeping its times) and added as evidence (splits name the base as parent), and `dumpsys package` is "
        "kept as text evidence of the package state (versions, install and update times, installer, granted permissions). "
        "The device and the package must be in scope. Returns the evidence ids; continue with apk.* on the base.",
        schema({{"serial", serialProp}, {"package", str("package name (com.example.app)")}}, {"serial", "package"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            const QString pkg = checkPackage(reqStr(p, "package"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            c.requirePackage(pkg);
            const DeviceInfo info = identify(ctx, serial);
            // pm path exits 1 for a package that is not installed
            const RunResult where = adb(ctx, serial, {"shell", "pm path " + pkg});
            const QStringList paths = parsePmPath(QString::fromUtf8(where.out));
            if (paths.isEmpty())
                throw Error(where.started && !where.timedOut && where.error.isEmpty() && where.err.isEmpty()
                                ? pkg + " is not installed on " + serial + " (android.packages lists what is)"
                                : "adb shell pm path " + pkg + " on " + serial + " failed: " + Patterns::redactText(where.errText(800)));
            QTemporaryDir tmp;
            if (!tmp.isValid()) throw Error("cannot create a temporary folder: " + tmp.errorString());
            QString baseId;
            QJsonArray apks, ids;
            for (int i = 0; i < paths.size(); ++i) {
                const QString remote = paths[i];
                if (!remote.startsWith('/') || !remote.endsWith(".apk")) throw Error("unexpected answer from pm path: " + remote);
                const QString split = i == 0 ? QStringLiteral("base") : splitName(remote);
                const QString local = tmp.path() + "/" + safeName(pkg + "-" + split + ".apk");
                const RunResult r = adb(ctx, serial, {"pull", "-a", remote, local}, timeout(1800000));
                if (!r.ok() || !QFileInfo(local).isFile()) throw Error("adb pull " + remote + " failed: " + Patterns::redactText(r.errText()));
                QJsonObject meta = acquisitionMeta("device " + serial + ":" + remote, "adb pull", info,
                                                   QString("APK of %1 (%2) from %3").arg(pkg, split, info.label()));
                meta["package"] = pkg;
                meta["split"] = split;
                if (i > 0 && !baseId.isEmpty()) meta["parent"] = baseId;
                const QJsonObject e = c.addEvidenceFile(local, meta, ctx.actor);
                if (i == 0) baseId = e["id"].toString();
                QJsonObject row{{"id", e["id"]}, {"split", split}, {"remote", remote}, {"sha256", e["sha256"]}, {"size", e["size"]}};
                if (e["duplicate"].toBool()) row["duplicate"] = true;
                apks << row;
                ids << e["id"];
            }
            const QString dumpsys = adbText(ctx, serial, {"shell", "dumpsys package " + pkg}, true, 120000);
            QJsonObject dmeta = acquisitionMeta("device " + serial + ": dumpsys package " + pkg, "adb shell dumpsys package", info,
                                                "package state of " + pkg + ": versions, install and update times (device local time), installer, permissions");
            dmeta["package"] = pkg;
            dmeta["parent"] = baseId;
            const QJsonObject de = c.addEvidenceData(dumpsys.toUtf8(), "dumpsys-package-" + pkg + "-" + stamp() + ".txt", dmeta, ctx.actor);
            ids << de["id"];
            QJsonObject state = parseDumpsysPackage(dumpsys, pkg);
            if (info.props.contains("persist.sys.timezone")) {
                const QString zone = info.props.value("persist.sys.timezone");
                state["device_timezone"] = zone;
                // the device's local times, also with their offset (ISO 8601) where the zone is known
                for (const char *key : {"first_install", "last_update"}) {
                    const QString iso = Android::deviceTimeIso(state[key].toString(), zone);
                    if (!iso.isEmpty()) state[QString(key) + "_iso"] = iso;
                }
            }
            return QJsonObject{{"serial", serial}, {"package", pkg}, {"device", info.label()}, {"base", baseId}, {"apks", apks},
                               {"dumpsys", de["id"]}, {"package_state", state}, {"evidence", ids},
                               {"next", "apk.triage evidence=" + baseId}};
        }};

    m << Method{
        "android.pull",
        "Acquires a file or folder from a device as one tar evidence item (times, modes and owners kept), streamed with "
        "`adb shell -T [run-as <pkg>|su 0] tar -cf - <path>` so tar's own warnings stay apart from the archive. as=shell reads "
        "what the shell user can; run-as reads a debuggable app's private data (give a path under /data/data/<pkg>); root uses "
        "su on a lab device. App storage (/data/data/<pkg>, /data/user/<n>/<pkg>, /sdcard/Android/data/<pkg>, ...) needs the "
        "package in scope (exactly: package names are case-sensitive; an app folder of shared storage, which ignores letter case, "
        "is refused while an app outside the scope has a name that differs only in case), and folders that hold data of every app "
        "(/, /data, /sdcard, .../Android/data, the keystore, the account databases) are refused.",
        schema({{"serial", serialProp}, {"path", str("absolute path on the device, file or folder")},
                {"as", str("shell (default) | run-as (the app's own user, debuggable apps) | root (su 0, lab devices)")}},
               {"serial", "path"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            const QString path = cleanDevicePath(reqStr(p, "path"));
            if (path.isEmpty()) throw Error("path must be an absolute device path (/data/data/com.example.app)");
            const QString as = p["as"].toString("shell").trimmed();
            if (as != "shell" && as != "run-as" && as != "root") throw Error("as must be shell, run-as or root");
            // the path as written: names that reach files under another name, every app's folders, keys and accounts are
            // refused, and app storage needs the app in scope
            checkDevicePath(c, path, path);
            const AppLocation loc = appLocation(path);
            if (as == "run-as" && (loc.package.isEmpty() || !loc.internal))
                throw Error("run-as reads only an app's private data: give a path under /data/data/<package> or /data/user/<n>/<package>");
            QStringList installed;   // read once, when an app folder of shared storage needs it
            const auto checkSharedFolder = [&](const AppLocation &l, const QString &shown) {
                if (!l.shared) return;
                if (installed.isEmpty()) installed = installedPackages(ctx, serial);
                const QStringList others = sameFolderApps(c, installed, l.package);
                if (!others.isEmpty())
                    throw Refused("refused: shared storage does not tell letter case apart, so " + shown + " is also the folder of " + others.join(", ") +
                                  ", installed on " + serial + " and outside the case's scope. " + kAskLead);
            };
            checkSharedFolder(loc, path);
            const DeviceInfo info = identify(ctx, serial);
            // run-as takes --user from Android 7 (API 24) on: given always there, user 0 included, so the app's data of
            // exactly that user is read
            const auto runAs = [&](const AppLocation &l) {
                QStringList a{"run-as"};
                const int sdk = info.sdk();
                if (sdk == 0 || sdk >= 24) a << "--user" << QString::number(l.user);
                else if (l.user != 0) throw Error("run-as on Android before 7 (API " + QString::number(sdk) + ") reads only user 0");
                return a << checkPackage(l.package);
            };
            const QStringList identity = as == "run-as" ? runAs(loc) : as == "root" ? QStringList{"su", "0"} : QStringList{};
            // and as the device names it, read as the identity that will read it: a link, /sdcard or /data/user/0 lead
            // elsewhere, and the scope rules apply to where they lead
            const QString resolved = resolveOnDevice(ctx, serial, {path}, identity).value(0);
            if (resolved.isEmpty())
                throw Error("could not resolve " + path + " on " + serial + " as " + as + ": it does not exist there, or " +
                            (as == "shell" ? QStringLiteral("the shell user") : as) + " cannot see it" +
                            (as == "shell" ? QStringLiteral(" (app private data needs as=run-as or as=root)") : QString()));
            if (resolved != path) checkDevicePath(c, resolved, path);
            const AppLocation rloc = appLocation(resolved);
            QStringList remote;
            if (as == "run-as") {
                if (rloc.package != loc.package || !rloc.internal)
                    throw Refused("refused: " + path + " leads to " + resolved + ", outside the private data of " + loc.package + ", which run-as reads.");
                // run-as starts in the app's data folder
                remote << runAs(rloc) << "tar" << "-cf" << "-" << deviceQuote(rloc.relative);
            } else {
                remote << identity;
                // members relative to / keep their full path, without tar's "removing leading /" notice
                remote << "tar" << "-cf" << "-" << "-C" << "/" << deviceQuote(resolved.mid(1));
            }
            if (resolved != path && (rloc.package != loc.package || rloc.shared != loc.shared)) checkSharedFolder(rloc, resolved);
            QTemporaryDir tmp;
            if (!tmp.isValid()) throw Error("cannot create a temporary folder: " + tmp.errorString());
            QString name = serial + path;
            name.replace('/', '_').replace(':', '_');
            const QString local = tmp.path() + "/" + safeName(name + ".tar");
            RunOptions o = timeout(3600000);
            o.stdoutFile = local;
            const RunResult r = adb(ctx, serial, QStringList{"shell", "-T"} + remote, o);
            const QByteArray head = readCapped(local, 512);
            if (!r.started || r.timedOut || !isTar(head)) {
                QString why = QString::fromUtf8(r.err).trimmed();
                if (!r.error.isEmpty() || r.timedOut) why = r.errText();
                if (why.isEmpty()) why = QString::fromUtf8(head.left(300)).trimmed();
                if (why.isEmpty()) why = "nothing came back (does the path exist?)";
                why = Patterns::redactText(why.left(800));   // what the device printed, which may quote a file
                const QString hint = as == "run-as" ? " run-as works only for debuggable builds of the app."
                                     : as == "root" ? " su 0 works on emulator images without Google Play (google_apis) and rooted lab devices."
                                                    : " The shell user cannot read app private data: as=run-as (debuggable app) or as=root (lab device).";
                throw Error("could not acquire " + path + " from " + serial + " as " + as + ": " + why + "." + hint);
            }
            // tar's notices name files of the device; the record and the answer get them like any text nebula keeps
            const QString warnings = Patterns::redactText(QString::fromUtf8(r.err).trimmed().left(4000));
            QJsonObject meta = acquisitionMeta("device " + serial + ":" + resolved, "adb shell -T tar -cf - (" + as + ")", info,
                                               "tar archive of " + path + (resolved == path ? QString() : " (" + resolved + " on the device)") + " from " +
                                                   info.label() + (as == "shell" ? QString() : " read as " + as));
            meta["device_path"] = path;
            if (resolved != path) meta["resolved_path"] = resolved;
            meta["as"] = as;
            meta["device_command"] = remote.join(' ');
            if (!loc.package.isEmpty()) meta["package"] = loc.package;
            if (r.exitCode != 0) meta["partial"] = true;
            if (!warnings.isEmpty()) meta["warnings"] = warnings;
            const QJsonObject e = c.addEvidenceFile(local, meta, ctx.actor);
            qint64 count = 0, bytes = 0;
            const QList<TarEntry> entries = tarEntries(local, 50, &count, &bytes);
            QJsonArray names;
            // file names inside an app's storage can carry a value (a cache file named after its URL): shown masked
            for (const TarEntry &t : entries) names << Patterns::redactText(t.name);
            QJsonObject out{{"evidence", e["id"]}, {"path", path}, {"resolved_path", resolved}, {"as", as}, {"size", e["size"]}, {"sha256", e["sha256"]},
                            {"entries", double(count)}, {"content_bytes", double(bytes)}, {"members", names}};
            if (count > entries.size()) out["truncated"] = QString("%1 more members, see evidence %2").arg(count - entries.size()).arg(e["id"].toString());
            if (!loc.package.isEmpty()) out["package"] = loc.package;
            if (r.exitCode != 0) out["partial"] = true;
            if (!warnings.isEmpty()) out["warnings"] = warnings.left(1000);
            if (e["duplicate"].toBool()) out["duplicate"] = true;
            return out;
        }};

    m << Method{
        "android.logcat",
        "Acquires the device log as text evidence: `logcat -d -v threadtime -v UTC -v year` (the buffers as they are now), only "
        "the app's process when package is given (its pid from pidof; the package must be in scope), or a live capture for "
        "`seconds` (up to 600) while you exercise the app, which ends when the time is up. The whole log is kept, whatever its size. "
        "Returns counts by level, the time span and credentials seen in the log (masked, with keyed fingerprints; the evidence "
        "holds them).",
        schema({{"serial", serialProp}, {"package", str("only this app's process (must be running)")},
                {"seconds", num("capture live for this long instead of dumping the buffers")},
                {"buffers", str("logcat buffers: all, or a list such as main,system,crash,events (default: logcat's)")}},
               {"serial"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            const QString pkg = p["package"].toString().trimmed();
            if (!pkg.isEmpty()) {
                checkPackage(pkg);
                c.requirePackage(pkg);
            }
            const int seconds = intParam(p, "seconds", 0, 0, 600);
            const QString buffers = p["buffers"].toString().trimmed();
            static const QRegularExpression bufRe("^[a-z]+(,[a-z]+)*$");
            if (!buffers.isEmpty() && !bufRe.match(buffers).hasMatch()) throw Error("buffers is a comma-separated list such as main,system,crash or all");
            const DeviceInfo info = identify(ctx, serial);
            QStringList args{"logcat"};
            if (!buffers.isEmpty()) args << "-b" << buffers;
            args << "-v" << "threadtime" << "-v" << "UTC" << "-v" << "year";
            QString pid;
            if (!pkg.isEmpty()) {
                const RunResult pr = adb(ctx, serial, {"shell", "pidof " + pkg}, timeout(20000));
                pid = QString::fromUtf8(pr.out).trimmed().section(' ', 0, 0);
                if (!pr.ok() || pid.isEmpty()) throw Error(pkg + " is not running on " + serial + ": start it first, or capture the whole log without package=");
                // the device's answer goes back into a device command line: a pid, or nothing
                static const QRegularExpression pidRe("^\\d{1,10}$");
                if (!pidRe.match(pid).hasMatch()) throw Error("pidof " + pkg + " on " + serial + " did not answer with a process id");
                args << "--pid=" + pid;
            }
            RunOptions o = timeout(300000);
            if (seconds > 0) {
                args << "-T" << "1";   // follow from the newest line on, until the timeout ends the capture
                o.timeoutMs = seconds * 1000;
                o.timeoutEndsRun = true;
            } else {
                args << "-d";
            }
            // streamed to a file and acquired whole: a busy log can be larger than what a step keeps in memory
            QTemporaryDir tmp;
            if (!tmp.isValid()) throw Error("cannot create a temporary folder: " + tmp.errorString());
            const QString local = tmp.path() + "/" + safeName("logcat-" + serial + (pkg.isEmpty() ? QString() : "-" + pkg) + "-" + stamp() + ".txt");
            o.stdoutFile = local;
            const RunResult r = adb(ctx, serial, args, o);
            if (!r.ok()) throw Error("adb logcat failed: " + Patterns::redactText(r.errText()));   // a log quotes what apps print
            const qint64 size = QFileInfo(local).size();
            if (size <= 0) throw Error("logcat returned nothing" + QString(pid.isEmpty() ? "" : " for pid " + pid));
            const QString method = seconds > 0 ? QString("adb logcat -T (live, %1 s)").arg(seconds) : QStringLiteral("adb logcat -d");
            QJsonObject meta = acquisitionMeta("device " + serial + ": " + args.join(' '), method, info,
                                               "device log" + QString(pkg.isEmpty() ? "" : " of " + pkg + " (pid " + pid + ")") + " from " + info.label() + ", times in UTC");
            if (!pkg.isEmpty()) meta["package"] = pkg;
            const QJsonObject e = c.addEvidenceFile(local, meta, ctx.actor);
            const QString text = QString::fromUtf8(readCapped(local, kSummaryCap));
            QJsonObject out = logcatSummary(text);
            out["evidence"] = e["id"];
            out["serial"] = serial;
            out["bytes"] = double(size);
            if (!pid.isEmpty()) out["pid"] = pid;
            if (size > kSummaryCap)
                out["truncated"] = QString("the counts and the credential scan cover the first %1 MiB of %2 bytes; evidence %3 holds all of it")
                                       .arg(kSummaryCap >> 20).arg(size).arg(e["id"].toString());
            if (e["duplicate"].toBool()) out["duplicate"] = true;
            const QList<Patterns::Hit> secrets = Patterns::secrets(text, 1000);
            QJsonArray hits;
            for (const Patterns::Hit &h : secrets) {
                if (hits.size() >= 20) break;
                hits << Patterns::toJson(h);   // the mask and a keyed fingerprint, never the value or its plain hash
            }
            out["secrets"] = QJsonObject{{"count", int(secrets.size())}, {"hits", hits}};
            return out;
        }};

    m << Method{
        "android.screenshot",
        "Acquires what the device shows now (`adb exec-out screencap -p`) as PNG evidence. Returns its id and size in pixels.",
        schema({{"serial", serialProp}}, {"serial"}), Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            const DeviceInfo info = identify(ctx, serial);
            const RunResult r = adb(ctx, serial, {"exec-out", "screencap", "-p"}, timeout(60000));
            if (!r.ok() || !isPng(r.out)) throw Error("screencap did not return a PNG: " + Patterns::redactText(r.ok() ? QString::fromUtf8(r.out.left(200)) : r.errText()));
            const QJsonObject e = c.addEvidenceData(r.out, "screenshot-" + serial + "-" + stamp() + ".png",
                                                    acquisitionMeta("device " + serial + ": screen", "adb exec-out screencap -p", info,
                                                                    "screenshot of " + info.label()),
                                                    ctx.actor);
            const auto size = pngSize(r.out);
            return QJsonObject{{"evidence", e["id"]}, {"width", size.first}, {"height", size.second}, {"size", e["size"]}, {"sha256", e["sha256"]}};
        }};

    m << Method{
        "android.shell",
        "Runs a command in the device's shell (`adb shell <command>`) and keeps its output as evidence, a record of the live "
        "examination (save=false skips that). Refused, before it runs: a command that names an installed app outside the scope "
        "(system apps too; package names are case-sensitive), a path into the storage of an app outside it (also an app folder "
        "of shared storage, which ignores letter case, that is the folder of such an app too), a pattern over the folders of "
        "every app (/data/data/*), the keystore or the account databases. Returns up to 64 KB of output and the "
        "stderr with credentials masked: values the secret rules find, values after names such as password= or "
        "Authorization:, URL user info and query values, and the values of credential flags such as curl -u, -H or --cookie "
        "(secrets_masked counts them all). Records show the command masked the same way; the evidence keeps the output as "
        "the device gave it.",
        schema({{"serial", serialProp}, {"command", str("the command line for the device's shell")},
                {"save", boolean("keep the output as evidence, default true")}, {"timeout", num("seconds, default 120")}},
               {"serial", "command"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            const QString command = reqStr(p, "command");
            const int secs = intParam(p, "timeout", 120, 1, 3600);
            // what the command runs, then the paths and names it gives, then where those lead on the device
            const QString verb = shellVerbProblem(command, [&](const QString &pkg) { return c.packageInScope(pkg); });
            if (!verb.isEmpty()) throw Refused("refused: " + verb);
            checkShellPaths(c, command);
            const AppsReached reached = outOfScopeAppsReached(ctx, serial, command);
            if (!reached.isEmpty()) {
                QStringList why;
                if (!reached.named.isEmpty()) why << "names apps outside the case's scope (" + reached.named.join(", ") + ")";
                if (!reached.sameFolder.isEmpty())
                    why << "names a folder of shared storage that is also the folder of " + reached.sameFolder.join(", ") +
                               ", outside the case's scope (shared storage does not tell letter case apart)";
                throw Refused("refused: the command " + why.join(" and ") + ". " + kAskLead);
            }
            const QStringList authorities = contentAuthorities(command);
            if (!authorities.isEmpty()) {
                const QMap<QString, QString> providers = providerAuthorities(ctx, serial);
                for (const QString &a : authorities) {
                    const QString owner = providers.value(a);
                    if (owner.isEmpty())
                        throw Refused("refused: no content provider on " + serial + " registers the authority " + a +
                                      ", so the app it reaches cannot be checked against the case's scope.");
                    if (!c.packageInScope(owner))
                        throw Refused("refused: content://" + a + " is a provider of " + owner + ", an app outside the case's scope. " + kAskLead);
                }
            }
            checkResolvedShellPaths(ctx, serial, command);
            const bool save = p["save"].toBool(true);
            DeviceInfo info;
            if (save) info = identify(ctx, serial);
            // streamed to a file: the evidence holds all of it, the answer the first 64 KB
            QTemporaryDir tmp;
            if (!tmp.isValid()) throw Error("cannot create a temporary folder: " + tmp.errorString());
            const QString local = tmp.path() + "/" + safeName("shell-" + serial + "-" + stamp() + ".txt");
            RunOptions o = timeout(secs * 1000);
            o.stdoutFile = local;
            const RunResult r = adb(ctx, serial, {"shell", command}, o);
            if (!r.started) throw Error(r.errText());
            const qint64 size = QFileInfo(local).size();
            QJsonObject out{{"serial", serial}, {"exit", r.exitCode}, {"bytes", double(size)}};
            if (r.timedOut) {
                out["timed_out"] = true;
                out["partial"] = "the command was stopped at its timeout; the output is what it printed until then";
            }
            // what the device printed, for the answer and the record, masked like any text nebula keeps (curl -v shows
            // the request's Authorization and Cookie headers there); the counts are every value masked
            int masked = 0, maskedErr = 0;
            const QString stderrShown = Patterns::redactText(QString::fromUtf8(r.err.left(4000)), &maskedErr);
            const QString shownCommand = Patterns::redactCommandLine(command).left(300);
            if (save && size > 0) {
                QJsonObject meta = acquisitionMeta("device " + serial + ": shell", "adb shell", info,
                                                   "output of `" + shownCommand + "` on " + info.label() + (r.timedOut ? " (stopped at its timeout)" : ""));
                // the command masked as the custody log has it (curl -u, -H, --cookie, password=, ...)
                meta["command"] = r.commandLine();
                meta["exit"] = r.exitCode;
                if (r.timedOut) meta["partial"] = true;
                if (!stderrShown.isEmpty()) meta["stderr"] = stderrShown;
                out["evidence"] = c.addEvidenceFile(local, meta, ctx.actor)["id"];
            }
            // a little more than is shown, so a value cut at the edge is still seen whole by the masking
            QByteArray shown = Patterns::redactText(QString::fromUtf8(readCapped(local, kShellCap + 4096)), &masked).toUtf8();
            if (size > kShellCap || shown.size() > kShellCap) {
                out["truncated"] = QString("the answer holds the first %1 bytes of %2; %3")
                                       .arg(kShellCap)
                                       .arg(size)
                                       .arg(out.contains("evidence") ? "evidence " + out["evidence"].toString() + " holds all of it"
                                                                     : QStringLiteral("save=true keeps all of it as evidence"));
                shown.truncate(kShellCap);
                while (!shown.isEmpty() && (uchar(shown.back()) & 0xc0) == 0x80) shown.chop(1);   // not in the middle of a character
                if (!shown.isEmpty() && uchar(shown.back()) >= 0xc0) shown.chop(1);
            }
            out["output"] = QString::fromUtf8(shown);
            if (!stderrShown.isEmpty()) out["stderr"] = stderrShown;
            if (masked + maskedErr) out["secrets_masked"] = masked + maskedErr;
            return out;
        }};

    m << Method{
        "android.components",
        "The state of an app's components (activities, services, receivers, providers) on a device, without starting any: "
        "`dumpsys package <package>` names them and the enabled state set for the user (pm enable/disable, the app itself), and "
        "`cmd package query-activities|query-services|query-receivers -n <package>/<class>` gives each one's manifest flags "
        "(enabled, exported) and the permission that guards it. Only the package's own components (up to 50); the package must be "
        "in scope. Every output is kept together as one text evidence item. Providers show their authorities; their exported flag "
        "is in the manifest (apk.manifest).",
        schema({{"serial", serialProp}, {"package", str("package name (com.example.app)")},
                {"components", arr("classes to check: .MainActivity, com.example.app.MainActivity or com.example.app/.MainActivity "
                                   "(default: those dumpsys names)")},
                {"user", num("Android user, default 0")}},
               {"serial", "package"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            const QString pkg = checkPackage(reqStr(p, "package"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            c.requirePackage(pkg);
            const int user = intParam(p, "user", 0, 0, kMaxAndroidUser);
            const DeviceInfo info = identify(ctx, serial);
            const QString dumpsys = adbText(ctx, serial, {"shell", "dumpsys package " + pkg}, true, 120000);
            if (!dumpsys.contains("Package [" + pkg + "]")) throw Error(pkg + " is not installed on " + serial + " (android.packages lists what is)");
            QMap<QString, QString> types;
            const QStringList listed = parsePackageComponents(dumpsys, pkg, &types);
            const QMap<QString, bool> settings = parseComponentSettings(dumpsys, user);
            static const QRegularExpression clsRe("^[A-Za-z0-9_.$]+$");
            QStringList wanted;
            const auto want = [&](const QString &given) {
                QString comp = given.trimmed();
                if (comp.startsWith('.')) comp = pkg + "/" + comp;
                else if (!comp.contains('/')) comp = pkg + "/" + comp;
                if (comp.section('/', 0, 0) != pkg)
                    throw Refused("refused: " + given + " is a component of another app; android.components reads only " + pkg + "'s.");
                if (!clsRe.match(comp.section('/', 1)).hasMatch()) throw Error("not a component class: " + given);
                comp = fullComponent(comp);
                if (!wanted.contains(comp)) wanted << comp;
            };
            const QStringList given = strList(p, "components");
            for (const QString &g : given) want(g);
            if (given.isEmpty()) {
                for (const QString &l : listed) want(l);
                for (auto it = settings.begin(); it != settings.end(); ++it) want(it.key());
            }
            QMap<QString, QString> typeOf;
            for (auto it = types.begin(); it != types.end(); ++it) typeOf[fullComponent(it.key())] = it.value();
            QMap<QString, QStringList> authoritiesOf;   // provider component -> its authorities
            {
                static const QRegularExpression head("^\\s*\\[([^\\]]+)\\]:\\s*$");
                static const QRegularExpression provider("Provider\\{\\S+ ([A-Za-z0-9_.]+/[A-Za-z0-9_.$]+)\\}");
                QStringList pending;
                for (const QString &line : dumpsys.split('\n')) {
                    const auto h = head.match(line);
                    if (h.hasMatch()) {
                        pending = h.captured(1).split(';', Qt::SkipEmptyParts);
                        continue;
                    }
                    const auto m = provider.match(line);
                    if (m.hasMatch() && !pending.isEmpty()) {
                        authoritiesOf[fullComponent(m.captured(1))] << pending;
                        pending.clear();
                    }
                }
            }
            QString record = "$ dumpsys package " + pkg + "\n" + dumpsys + "\n";
            QJsonArray rows;
            QJsonObject out{{"serial", serial}, {"package", pkg}, {"user", user}};
            if (wanted.size() > 50) {
                out["truncated"] = QString("%1 components; the first 50 are checked (components= names others)").arg(wanted.size());
                wanted = wanted.mid(0, 50);
            }
            bool flagsKnown = true;   // --query-flags (Android 11 and later) also finds disabled components
            for (const QString &comp : std::as_const(wanted)) {
                const QString type = typeOf.value(comp);
                QJsonObject row{{"component", comp}};
                if (!type.isEmpty()) row["type"] = type;
                const QString cls = comp.section('/', 1);
                if (settings.contains(cls)) row["user_setting"] = settings.value(cls) ? "enabled" : "disabled";
                QStringList kinds;
                if (type == "activity") kinds << "activities";
                else if (type == "service") kinds << "services";
                else if (type == "receiver") kinds << "receivers";
                else if (type.isEmpty()) kinds << "activities" << "services" << "receivers";
                for (const QString &kind : std::as_const(kinds)) {
                    QStringList cmd{"cmd", "package", "query-" + kind, "--user", QString::number(user)};
                    if (flagsKnown) cmd << "--query-flags" << "0x000c0200";   // disabled components, direct boot aware and unaware
                    cmd << "-n" << comp;
                    // the package manager writes its errors to stderr, which adb keeps apart
                    const auto query = [&] {
                        const RunResult r = adb(ctx, serial, {"shell", cmd.join(' ')}, timeout(30000));
                        return QString::fromUtf8(r.out + r.err);
                    };
                    QString text = query();
                    if (flagsKnown && text.contains("Unknown option")) {
                        flagsKnown = false;
                        cmd = QStringList{"cmd", "package", "query-" + kind, "--user", QString::number(user), "-n", comp};
                        text = query();
                    }
                    record += "$ " + cmd.join(' ') + "\n" + text + "\n";
                    const ComponentInfo ci = parseResolveInfo(text);
                    if (!ci.found) continue;
                    row["type"] = kind == "activities" ? "activity" : kind == "services" ? "service" : "receiver";
                    if (ci.exported >= 0) row["exported"] = ci.exported == 1;
                    if (ci.enabled >= 0) row["manifest_enabled"] = ci.enabled == 1;
                    row["permission"] = ci.permission.isEmpty() ? QJsonValue() : QJsonValue(ci.permission);
                    break;
                }
                // what the package manager does with it now: the user's setting wins over the manifest
                if (row.contains("user_setting")) row["enabled"] = row["user_setting"].toString() == "enabled";
                else if (row.contains("manifest_enabled")) row["enabled"] = row["manifest_enabled"];
                if (authoritiesOf.contains(comp)) row["authorities"] = QJsonArray::fromStringList(authoritiesOf.value(comp));
                if (!row.contains("exported") && row["type"].toString() != "provider") row["found"] = false;
                rows << row;
            }
            QJsonObject meta = acquisitionMeta("device " + serial + ": dumpsys package " + pkg + "; cmd package query-*", "adb shell dumpsys package; cmd package query-*", info,
                                               "component state of " + pkg + " (user " + QString::number(user) + ") on " + info.label() + ", no component started");
            meta["package"] = pkg;
            out["evidence"] = c.addEvidenceData(record.toUtf8(), "components-" + pkg + "-" + stamp() + ".txt", meta, ctx.actor)["id"];
            out["count"] = rows.size();
            out["components"] = rows;
            if (!flagsKnown) out["note"] = "this Android's package manager has no --query-flags: disabled components show as not found";
            return out;
        }};

    // --- lab setup --------------------------------------------------------------------------------------------

    m << Method{
        "android.install",
        "Installs an APK from the case's evidence on a lab device (`adb install -r -t`, or install-multiple for a base and its "
        "splits). The package name is read from the APK (aapt2 dump badging, or apkanalyzer) and must be in scope; without "
        "those tools the install is refused, since its scope cannot be checked. The evidence itself is only read.",
        schema({{"serial", serialProp}, {"evidence", arr("APK evidence ids or files: one, or a base and its splits")}}, {"serial", "evidence"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            c.requireDevice(serial);
            const QStringList given = strList(p, "evidence");
            if (given.isEmpty()) throw Error("missing parameter: evidence");
            QStringList ids, files;
            for (const QString &g : given) {
                const QString id = c.resolveEvidence(evidenceRef(ctx, g), {{"description", "APK to install on a lab device"}}, ctx.actor, ctx.cwd);
                ids << id;
                files << c.evidenceFile(id);
            }
            QString pkg;
            Badging base;
            for (int i = 0; i < files.size(); ++i) {
                const Badging b = readBadging(ctx, files[i], ids[i]);
                if (b.package.isEmpty()) {
                    // an install whose app cannot be named is refused (fail closed), and the examiner learns why: a pin
                    // that leads nowhere, or a tool that is there but cannot run (a wrapper whose jar is gone)
                    QStringList broken;
                    for (const QString &t : {QStringLiteral("aapt2"), QStringLiteral("apkanalyzer")}) {
                        const QString problem = probeTool(t).problem;
                        if (!problem.isEmpty()) broken << problem;   // it names the tool's path
                    }
                    throw Refused("refused: cannot read the package name of " + ids[i] + ", so its scope cannot be checked. It needs aapt2 or apkanalyzer "
                                  "from the Android SDK (sdkmanager \"build-tools;36.0.0\"); is " + ids[i] + " an APK?" +
                                  (broken.isEmpty() ? QString() : " " + broken.join("; ")));
                }
                if (!pkg.isEmpty() && b.package != pkg) throw Error("the APKs belong to different packages: " + pkg + " and " + b.package);
                pkg = b.package;
                if (b.split.isEmpty() && base.package.isEmpty()) base = b;
            }
            // the name the APK declares, exactly: one that is not a package name cannot be checked, so it is refused
            c.requirePackage(pkg);
            QStringList args{files.size() == 1 ? "install" : "install-multiple", "-r", "-t"};
            args << files;
            const RunResult r = adb(ctx, serial, args, timeout(600000));
            const QString text = QString::fromUtf8(r.out + r.err);
            if (!r.ok() || !text.contains("Success")) throw Error("adb install failed: " + Patterns::redactText(text.trimmed().right(800)));
            QJsonObject out{{"serial", serial}, {"package", pkg}, {"evidence", QJsonArray::fromStringList(ids)}, {"installed", true}};
            // the device's word on what was installed: the package manager knows the package by that name now
            const RunResult where = adb(ctx, serial, {"shell", "pm path " + pkg}, timeout(30000));
            const QStringList paths = parsePmPath(QString::fromUtf8(where.out));
            out["confirmed"] = !paths.isEmpty();
            if (paths.isEmpty())
                out["warning"] = "adb install said Success, but pm path " + pkg + " finds no APK: check android.packages before relying on the install";
            if (!base.versionCode.isEmpty()) out["version_code"] = base.versionCode;
            if (!base.versionName.isEmpty()) out["version_name"] = base.versionName;
            return out;
        }};

    m << Method{
        "android.install_ca",
        "Installs the interception proxy's CA certificate on a lab device (an emulator, or a serial listed in the scope), the "
        "standard MASTG test-lab setup. Default: pushes it to /sdcard/Download and returns the steps to add it to the user store "
        "by hand. system=true (Android 13 and older, emulator started with writable_system=true): adb root, adb remount, push "
        "to /system/etc/security/cacerts/<subject_hash_old>.0 and chmod 644. Android 14 and later keep system CAs in the "
        "conscrypt APEX; there, use an image with API 33 or lower, or a test build that trusts user CAs. A file that holds a "
        "private key is refused.",
        schema({{"serial", serialProp}, {"cert", str("CA certificate, PEM (default ~/.mitmproxy/mitmproxy-ca-cert.pem)")},
                {"system", boolean("install into the system store (needs root and a writable system), default false")}},
               {"serial"}),
        Method::Active, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            Case &c = ctx.kase();
            // the lab rule: listed serials, and emulators while the scope allows lab devices
            c.requireDevice(serial);
            const QString given = p["cert"].toString().trimmed();   // clients send "" for a field left empty
            const QString cert = absPath(ctx, given.isEmpty() ? QStringLiteral("~/.mitmproxy/mitmproxy-ca-cert.pem") : given);
            const QByteArray pem = readCapped(cert, 1 << 20);
            if (pem.isEmpty()) throw Error("cannot read " + cert + ": start the proxy once to create its CA (proxy.start), or pass cert=");
            if (pem.contains("PRIVATE KEY"))
                throw Refused("refused: " + cert + " holds a private key. Install only the CA certificate (mitmproxy-ca-cert.pem), never its key.");
            if (!pem.contains("-----BEGIN CERTIFICATE-----")) throw Error(cert + " is not a PEM certificate");
            const QString sha = sha256Hex(pem);
            const bool system = p["system"].toBool(false);
            const DeviceInfo info = identify(ctx, serial);
            const int sdk = info.sdk();
            QJsonObject out{{"serial", serial}, {"cert", cert}, {"cert_sha256", sha}, {"sdk", sdk}};
            if (!system) {
                const QString remote = "/sdcard/Download/" + safeName(QFileInfo(cert).completeBaseName()) + ".crt";
                const RunResult r = adb(ctx, serial, {"push", cert, remote});
                if (!r.ok()) throw Error("adb push failed: " + r.errText());
                out["store"] = "user";
                out["pushed"] = remote;
                out["steps"] = QJsonArray{
                    "On the device: Settings > Security & privacy > More security settings > Encryption & credentials > Install a certificate > CA certificate (older versions: Settings > Security > Install from storage)",
                    "Pick Download/" + remote.section('/', -1) + " and confirm",
                    "Check it under Trusted credentials > User"};
                out["note"] = "Apps that target API 24 or later trust user CAs only when their network security config allows it; for those, "
                              "use a test build that does, as the authorization allows, or system=true on an emulator with API 33 or lower.";
                return out;
            }
            if (sdk == 0) throw Error("cannot read the device's API level (ro.build.version.sdk)");
            if (sdk >= 34)
                throw Error(QString("Android %1 (API %2) keeps the system CAs in the conscrypt APEX (/apex/com.android.conscrypt/cacerts), so "
                                    "/system/etc/security/cacerts does not apply there. Use an emulator image with API 33 or lower for a system CA, or, "
                                    "as the authorization allows, a test build of the app whose network security config trusts user CAs (then "
                                    "android.install_ca without system=true).")
                                .arg(info.props.value("ro.build.version.release"))
                                .arg(sdk));
            const RunResult h = runTool(ctx, "openssl", {"x509", "-inform", "PEM", "-subject_hash_old", "-noout", "-in", cert}, timeout(30000));
            const QString hash = QString::fromUtf8(h.out).trimmed().section('\n', 0, 0).trimmed();
            static const QRegularExpression hashRe("^[0-9a-f]{8}$");
            if (!h.ok() || !hashRe.match(hash).hasMatch()) throw Error("openssl could not hash the certificate's subject: " + h.errText());
            QJsonArray done;
            const RunResult root = adb(ctx, serial, {"root"});
            const QString rootText = QString::fromUtf8(root.out + root.err);
            if (!root.ok() || rootText.contains("cannot run as root", Qt::CaseInsensitive))
                throw Error("adbd cannot run as root on this image (" + rootText.trimmed() + "). Production images (Google Play) do not allow it: use a google_apis or AOSP image.");
            done << "adb root";
            adb(ctx, serial, {"wait-for-device"}, timeout(120000));
            const RunResult rm = adb(ctx, serial, {"remount"}, timeout(120000));
            const QString rmText = QString::fromUtf8(rm.out + rm.err).trimmed();
            if (!rm.ok() || rmText.contains("reboot", Qt::CaseInsensitive))
                throw Error("adb remount did not make /system writable: " + rmText.left(600) +
                            ". Start the emulator with emulator.start writable_system=true; when remount asks for a reboot, reboot the emulator "
                            "(adb -s " + serial + " reboot), wait for it and call android.install_ca again.");
            done << "adb remount";
            const QString target = "/system/etc/security/cacerts/" + hash + ".0";
            const RunResult push = adb(ctx, serial, {"push", cert, target});
            if (!push.ok()) throw Error("adb push to " + target + " failed: " + push.errText());
            done << "pushed " + target;
            const RunResult mode = adb(ctx, serial, {"shell", "chmod 644 " + target});
            if (!mode.ok()) throw Error("chmod 644 " + target + " failed: " + mode.errText());
            done << "chmod 644";
            const RunResult ls = adb(ctx, serial, {"shell", "ls -l " + target});
            out["store"] = "system";
            out["path"] = target;
            out["subject_hash_old"] = hash;
            out["done"] = done;
            out["check"] = QString::fromUtf8(ls.out).trimmed();
            out["note"] = "Check it under Settings > Security > Trusted credentials > System. It stays while the emulator starts with writable_system=true.";
            return out;
        }};

    // --- the emulator -----------------------------------------------------------------------------------------

    m << Method{
        "emulator.list",
        "The Android Emulator setup: AVDs (with their image, ABI and device profile), installed system images "
        "(<sdk>/system-images), running emulators and their AVD, and whether KVM is available.",
        schema({}), Method::Read, false,
        [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
            const QString sdk = androidSdk();
            QJsonArray avds = avdRecords();
            QStringList known;
            for (const QJsonValue &v : std::as_const(avds)) known << v.toObject()["name"].toString();
            for (const QString &n : emulatorListAvds())
                if (!known.contains(n)) avds << QJsonObject{{"name", n}, {"note", "listed by the emulator, no .ini under " + avdHome()}};
            QJsonArray images;
            for (const SystemImage &s : systemImages(sdk))
                images << QJsonObject{{"id", s.id}, {"api", s.api}, {"tag", s.tag}, {"abi", s.abi}, {"description", s.description}, {"path", s.path}};
            QJsonArray running;
            for (const QString &serial : onlineEmulators()) running << QJsonObject{{"serial", serial}, {"avd", emulatorAvdName(ctx, serial, false)}};
            const QFileInfo kvm("/dev/kvm");
            QJsonArray hints;
            if (images.isEmpty())
                hints << "no system image installed: sdkmanager \"system-images;android-33;google_apis;x86_64\" (API 33 google_apis allows root and a system CA)";
            if (avds.isEmpty()) hints << "no AVD: emulator.create name=lab image=<an installed image id>";
            else hints << "emulator.start avd=<name> (proxy=127.0.0.1:8080 tcpdump=true for network capture)";
            return QJsonObject{{"sdk", sdk}, {"avd_home", avdHome()}, {"emulator", findTool("emulator")}, {"avds", avds}, {"images", images},
                               {"running", running}, {"kvm", QJsonObject{{"present", kvm.exists()}, {"usable", kvm.isReadable() && kvm.isWritable()}}},
                               {"hints", hints}};
        }};

    m << Method{
        "emulator.create",
        "Creates an Android Virtual Device from an installed system image (`avdmanager create avd`). A missing image is not "
        "downloaded: the answer gives the sdkmanager command to install it. google_apis images allow adb root (needed for a "
        "system CA); Google Play images do not.",
        schema({{"name", str("AVD name (letters, digits, . _ -)")}, {"image", str("system image id, e.g. system-images;android-33;google_apis;x86_64")},
                {"device", str("hardware profile, default pixel_6 (avdmanager list device)")}, {"force", boolean("replace an AVD of that name")}},
               {"name", "image"}),
        Method::Write, false,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            static const QRegularExpression nameRe("^[A-Za-z0-9._-]+$");
            static const QRegularExpression deviceRe("^[A-Za-z0-9._ -]+$");
            const QString name = reqStr(p, "name");
            if (!nameRe.match(name).hasMatch() || name.startsWith('.')) throw Error("not a valid AVD name: " + name + " (letters, digits, . _ -)");
            const QString image = reqStr(p, "image");
            const QString device = p["device"].toString("pixel_6").trimmed();
            if (!deviceRe.match(device).hasMatch()) throw Error("not a device profile: " + device);
            const QString sdk = androidSdk();
            if (sdk.isEmpty()) throw Error("no Android SDK found (set ANDROID_HOME, or install it under ~/Android/Sdk)");
            const QString dir = systemImageDir(sdk, image);
            if (dir.isEmpty()) throw Error("not a system image id: " + image + " (system-images;android-33;google_apis;x86_64)");
            if (!QFileInfo(dir).isDir())
                throw Error("the system image " + image + " is not installed. Install it with: sdkmanager \"" + image +
                            "\" (nebula does not download it); emulator.list shows the installed ones.");
            if (QFileInfo::exists(avdHome() + "/" + name + ".ini") && !p["force"].toBool())
                throw Error("an AVD named " + name + " exists (force=true replaces it)");
            QStringList args{"create", "avd", "-n", name, "-k", image, "-d", device};
            if (p["force"].toBool()) args << "--force";
            RunOptions o = timeout(300000);
            o.input = "no\n";   // the "custom hardware profile?" question
            const RunResult r = runTool(ctx, "avdmanager", args, o);
            if (!r.ok()) throw Error("avdmanager failed: " + r.errText());
            QJsonObject out{{"avd", name}, {"image", image}, {"device", device}, {"path", avdHome() + "/" + name + ".avd"},
                            {"next", "emulator.start avd=" + name}};
            // avdmanager has no version option: its command-line tools revision, and the image's, for the record
            const QString toolsRev = avdmanagerRevision();
            if (!toolsRev.isEmpty()) out["avdmanager_revision"] = toolsRev;
            const QString imageRev = sdkRevision(dir);
            if (!imageRev.isEmpty()) out["image_revision"] = imageRev;
            const QJsonObject lab = avdLabRecord(name);
            if (lab.contains("avd_config_sha256")) out["avd_config_sha256"] = lab["avd_config_sha256"];
            if (image.contains("playstore"))
                out["warning"] = "Google Play images are production builds: no adb root, su or system CA. A test lab usually wants google_apis.";
            return out;
        }};

    m << Method{
        "emulator.start",
        "Boots an AVD for the case's lab. Its network: none by default (the guest reaches no network: user-mode networking "
        "restricted on the radio and Wi-Fi), proxy (TCP through proxy=, a host:port on this machine, e.g. the case's mitmdump, or a "
        "host in the scope; DNS and UDP leave without it) or full (every network this machine reaches; only with the "
        "authorization in force, and recorded). Wi-Fi through netsim is turned off whenever the network is restricted or proxied "
        "or a capture runs, since netsim bypasses all three. Always -no-metrics and -crash-report-mode disabled where the emulator "
        "has them, and its downloads (the daily update check) go to a closed port. headless=true runs the emulator as its own "
        "process with no window and no pane, its output in the session folder; otherwise it opens in a nebula pane. Every start "
        "opens a derived session folder with emulator.json, the lab record: the AVD's config.ini hash, the system image and its "
        "revision, the emulator's revision, the network flags and the command. Options: writable_system (for a system CA), wipe "
        "(factory reset of the AVD), cold (default true: no snapshot), tcpdump (a pcap of the emulator's network, acquired by "
        "emulator.stop) and gdb_port (QEMU's gdbstub on 127.0.0.1).",
        schema({{"avd", str("AVD name (emulator.list)")},
                {"network", str("none (default) | proxy (needs proxy=) | full (needs the authorization in force)")},
                {"proxy", str("HTTP proxy host:port on this machine or in the scope, e.g. 127.0.0.1:8080 (network=proxy)")},
                {"writable_system", boolean("-writable-system (needed for a system CA)")}, {"wipe", boolean("-wipe-data: start from a clean AVD")},
                {"headless", boolean("no window and no pane: the emulator runs as its own process, its output in the session folder")},
                {"cold", boolean("cold boot, no snapshot (default true)")},
                {"tcpdump", boolean("capture the emulator's traffic into a pcap acquired by emulator.stop")},
                {"gdb_port", num("QEMU gdbstub port on 127.0.0.1")}, {"port", num("console port, even, 5554-5682 (default: the first free)")}},
               {"avd"}),
        Method::Write, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            static const QRegularExpression nameRe("^[A-Za-z0-9._-]+$");
            Case &c = ctx.kase();
            const QString avd = reqStr(p, "avd");
            if (!nameRe.match(avd).hasMatch()) throw Error("not a valid AVD name: " + avd);
            QStringList known;
            for (const QJsonValue &v : avdRecords()) known << v.toObject()["name"].toString();
            if (!known.contains(avd)) known += emulatorListAvds();
            if (!known.contains(avd)) throw Error("no AVD named " + avd + (known.isEmpty() ? QString() : " (there are: " + known.join(", ") + ")") + ". emulator.create makes one.");
            const QString emulator = requireTool("emulator");
            EmulatorOptions o;
            o.avd = avd;
            // a port is taken while an emulator is listed there, or another case's emulator boots there
            const QStringList listed = onlineEmulators();
            const auto busy = [&](int port) {
                const QString s = "emulator-" + QString::number(port);
                return listed.contains(s) || registryLive(registryEntry(s), listed);
            };
            if (given(p, "port")) {
                o.port = intParam(p, "port", 5554, 5554, 5682);
                if (o.port % 2) throw Error("port must be even (the adb port is the next one)");
                if (busy(o.port)) throw Error(QString("emulator-%1 is taken: an emulator runs there, or one started by nebula is booting there").arg(o.port));
            } else {
                for (int port = 5554; port <= 5682 && o.port == 0; port += 2)
                    if (!busy(port)) o.port = port;
                if (o.port == 0) throw Error("no free console port from 5554 to 5682");
            }
            const QString serial = "emulator-" + QString::number(o.port);
            const QString proxy = p["proxy"].toString().trimmed();
            QString network = p["network"].toString().trimmed();
            if (network.isEmpty()) network = proxy.isEmpty() ? QStringLiteral("none") : QStringLiteral("proxy");
            if (network != "none" && network != "proxy" && network != "full") throw Error("network must be none, proxy or full");
            if (network == "proxy" && proxy.isEmpty()) throw Error("network=proxy needs proxy=host:port (the case's proxy, e.g. 127.0.0.1:8080)");
            if (network != "proxy" && !proxy.isEmpty()) throw Error("proxy= goes with network=proxy (network=" + network + " takes none)");
            if (network == "full") {
                const QString why = c.authorizationProblem();
                if (!why.isEmpty())
                    throw Refused("refused: network=full lets the guest reach every network this machine reaches, which needs the authorization in force (" +
                                  why + "). Use network=none or network=proxy. " + kAskLead);
            }
            if (!proxy.isEmpty()) o.proxy = emulatorProxy(c, proxy);
            o.writableSystem = p["writable_system"].toBool();
            o.wipe = p["wipe"].toBool();
            o.headless = p["headless"].toBool();
            o.cold = p["cold"].toBool(true);
            o.gdbPort = intParam(p, "gdb_port", 0, 1, 65535);
            const bool tcpdump = p["tcpdump"].toBool();
            const QSet<QString> options = emulatorOptions(emulator);
            const QString emuRev = emulatorRevision(emulator);
            const EmulatorNetwork net = emulatorNetwork(network, !o.proxy.isEmpty(), tcpdump, options);
            if (network == "none" && net.missing.contains("-network-user-mode-options") && net.missing.contains("-wifi-user-mode-options"))
                throw Error("this emulator (" + emuRev + ") lists neither -network-user-mode-options nor -wifi-user-mode-options (emulator -help-all), so it "
                            "cannot start without a guest network. Update it (sdkmanager emulator), or use network=proxy, or network=full under the authorization.");
            o.extra = net.args + emulatorQuietArgs(options);
            const QJsonObject lab = avdLabRecord(avd);
            const QString dir = c.beginDerived("emulator", {{"inputs", QJsonArray()}, {"tool", "emulator"}, {"tool_version", emuRev},
                                                            {"avd", avd}, {"serial", serial}, {"network", network}});
            const QString sessionId = derivedIdOf(dir);
            if (tcpdump) o.tcpdumpFile = dir + "/capture.pcap";
            const QStringList args = emulatorArgs(o);
            const QString command = commandLine(emulator, args);   // for the records; the pane gets it quoted for its shell
            const QStringList env = emulatorEnv(o.proxy);
            int pane = -1;
            qint64 pid = 0;
            QString logFile;
            try {
                if (o.headless) {
                    // its own process, not a pane: it runs with nebula's window closed, and its output stays in the folder
                    logFile = dir + "/emulator.log";
                    QProcess proc;
                    proc.setProgram(emulator);
                    proc.setArguments(args);
                    proc.setWorkingDirectory(dir);
                    proc.setStandardInputFile(QProcess::nullDevice());
                    proc.setStandardOutputFile(logFile, QIODevice::Append);
                    proc.setStandardErrorFile(logFile, QIODevice::Append);
                    QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
                    pe.remove("http_proxy");   // the emulator would take it as the guest's proxy
                    pe.remove("HTTP_PROXY");
                    for (const QString &kv : env) pe.insert(kv.section('=', 0, 0), kv.section('=', 1));
                    proc.setProcessEnvironment(pe);
                    if (!proc.startDetached(&pid)) throw Error("the emulator did not start: " + proc.errorString());
                    c.log(ctx.actor, "process.started",
                          {{"command", redactEnv(env).join(' ') + " " + command}, {"pid", double(pid)}, {"cwd", dir}, {"log", logFile}});
                } else {
                    pane = openPane(ctx, QStringList{emulator} + args, dir, "right", env);
                }
            } catch (...) {
                // nothing ran: the folder goes, its id stays taken and the custody log says so
                try {
                    c.discardDerived(dir, ctx.actor);
                } catch (const std::exception &) {
                    // case.verify lists the artifact as open; the launch's error is the one to report
                }
                throw;
            }
            const QString started = nowUtc();
            QJsonObject record = lab;
            record["serial"] = serial;
            record["started"] = started;
            record["command"] = command;
            record["environment"] = QJsonArray::fromStringList(redactEnv(env));
            record["network"] = network;
            record["network_flags"] = net.args.join(' ');
            record["network_notes"] = QJsonArray::fromStringList(net.notes);
            if (!net.missing.isEmpty()) record["network_flags_missing"] = QJsonArray::fromStringList(net.missing);
            record["emulator"] = emulator;
            record["emulator_revision"] = emuRev;
            record["headless"] = o.headless;
            record["tcpdump"] = tcpdump;
            if (pane >= 0) record["pane"] = pane;
            if (pid > 0) record["pid"] = double(pid);
            writeFile(dir + "/emulator.json", QJsonDocument(record).toJson());
            writeRegistry(serial, {{"serial", serial}, {"avd", avd}, {"case", c.id()}, {"case_dir", canonicalDir(c.dir())}, {"started", started},
                                   {"pid", double(pid)}, {"session", sessionId}});
            QJsonObject st{{"avd", avd}, {"serial", serial}, {"port", o.port}, {"started", started}, {"command", command}, {"session_id", sessionId},
                           {"session_dir", dir}, {"network", network}, {"tcpdump", tcpdump}, {"emulator_revision", emuRev}};
            if (pane >= 0) st["pane"] = pane;
            if (pid > 0) st["pid"] = double(pid);
            if (o.gdbPort) st["gdb_port"] = o.gdbPort;
            if (!o.proxy.isEmpty()) st["proxy"] = o.proxy;
            QJsonObject all = c.state()["emulators"].toObject();
            all[serial] = st;
            c.setState("emulators", all);
            // flat, so the custody record of the call keeps them
            QJsonObject out{{"avd", avd}, {"serial", serial}, {"port", o.port}, {"command", command}, {"network", network},
                            {"network_flags", net.args.join(' ')}, {"network_notes", net.notes.join("; ")}, {"session", sessionId},
                            {"emulator_revision", emuRev}, {"headless", o.headless}};
            for (const char *k : {"avd_config_sha256", "image_id", "image_revision", "image_api"})
                if (lab.contains(k)) out[k] = lab[k];
            if (pane >= 0) out["pane"] = pane;
            if (pid > 0) {
                out["pid"] = double(pid);
                out["log"] = logFile;
            }
            QJsonArray hints{"booting takes a minute or more: `adb -s " + serial + " wait-for-device`, then android.devices shows it online",
                             "emulator.stop serial=" + serial + " stops it and closes the session" + QString(tcpdump ? ", acquiring the capture as evidence" : "")};
            if (tcpdump) out["pcap"] = QJsonObject{{"id", sessionId}, {"file", o.tcpdumpFile}};
            if (o.gdbPort) {
                out["gdb_port"] = o.gdbPort;
                hints << QString("QEMU's gdbstub listens on 127.0.0.1:%1 (gdb: target remote 127.0.0.1:%1)").arg(o.gdbPort);
            }
            if (!o.proxy.isEmpty()) hints << "HTTPS through the proxy needs its CA on the device: android.install_ca serial=" + serial;
            if (!net.missing.isEmpty()) hints << "this emulator lacks " + net.missing.join(", ") + ": the network is only as restricted as the flags it has (see emulator.json)";
            out["hints"] = hints;
            return out;
        }};

    m << Method{
        "emulator.stop",
        "Stops an emulator (`adb emu kill`): one this case started (nebula keeps a machine-wide record of who started which), or "
        "one whose serial the case's scope lists by name; another case's emulator is refused even when lab devices are allowed. "
        "The stop counts only once the emulator has left adb's list and its capture has stopped growing; until then nothing is "
        "sealed, the case keeps it and the failure is recorded. Then the session folder is sealed, and with tcpdump the capture "
        "is acquired as evidence (method emulator -tcpdump). A capture with no packet (a pcap header only: the traffic went "
        "through netsim) or none at all is not acquired and the folder is marked failed. After the authorization ended, the stop "
        "still runs as cleanup (recorded with cleanup and after_authorization) and acquires nothing.",
        schema({{"serial", str("emulator serial (emulator-5554)")}, {"wait", num("seconds to wait for it to leave adb's list, default 30")}}, {"serial"}),
        Method::Write, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            const QString serial = checkSerial(reqStr(p, "serial"));
            if (!emulatorSerial(serial)) throw Error(serial + " is not an emulator serial (emulator-<port>)");
            const int wait = intParam(p, "wait", 30, 1, 600);
            Case &c = ctx.kase();
            QJsonObject all = c.state()["emulators"].toObject();
            const QJsonObject st = all[serial].toObject();
            QJsonObject reg = registryEntry(serial);
            const QString here = canonicalDir(c.dir());
            const bool regOurs = !reg.isEmpty() && reg["case_dir"].toString() == here;
            // the process this case started: the record says so, or the case's state when the record is gone
            const bool ourProcess = regOurs || (!st.isEmpty() && reg.isEmpty());
            const bool listed = c.scope()["targets"].toObject()["devices"].toArray().contains(serial);
            if (!ourProcess && !listed && st.isEmpty())
                throw Refused("refused: " + serial + " is not an emulator this case started" +
                              (reg.isEmpty() ? QString() : QStringLiteral(" (another case started it)")) +
                              ", and the case's scope does not list it by name. " + kAskLead);
            const bool expired = !c.authorizationProblem().isEmpty();
            const QString recordedAvd = st.isEmpty() ? reg["avd"].toString() : st["avd"].toString();
            const QString avdName = emulatorAvdName(ctx, serial, true);   // "" once it no longer answers
            // the serial may belong to another emulator by now: then this case's has exited, and that one is not its own
            const bool sameEmulator = avdName.isEmpty() || recordedAvd.isEmpty() || avdName == recordedAvd;
            const bool mayKill = (ourProcess && sameEmulator) || listed;
            QJsonObject out{{"serial", serial}, {"avd", recordedAvd.isEmpty() ? avdName : recordedAvd}};
            if (expired) {
                out["cleanup"] = true;
                out["after_authorization"] = true;
            }
            const auto fail = [&](const QString &why) {
                c.log(ctx.actor, "emulator.stop_failed", {{"serial", serial}, {"why", why}, {"session", st["session_id"]}});
                throw Error(serial + ": " + why + ". Nothing was sealed: the case still records the emulator and its session folder stays open. Close it "
                                                  "(its window, or its pane), then call emulator.stop again.");
            };
            const bool running = onlineEmulators().contains(serial);
            if (running && mayKill) {
                const RunResult kill = adb(ctx, serial, {"emu", "kill"}, timeout(30000));
                // gone from adb's list, three checks in a row
                int gone = 0;
                for (int i = 0; i < wait * 5 / 2 && gone < 3; ++i) {
                    QThread::msleep(400);
                    gone = onlineEmulators().contains(serial) ? 0 : gone + 1;
                }
                if (gone < 3)
                    fail(QString("still listed by adb %1 s after adb emu kill").arg(wait) +
                         (kill.ok() ? QString() : " (which failed: " + Patterns::redactText(kill.errText(300)) + ")"));
                out["killed"] = true;
            } else if (running) {
                out["note"] = serial + " now runs " + (avdName.isEmpty() ? QStringLiteral("another emulator") : "AVD " + avdName) +
                              ", not this case's: it was left running";
            }
            const QString sessionId = st["session_id"].toString();
            QString dir;
            if (!sessionId.isEmpty()) {
                try {
                    dir = c.derivedDir(sessionId);
                } catch (const Error &e) {
                    out["warning"] = "the session folder is gone: " + e.message();
                }
            }
            const bool open = !dir.isEmpty() && c.derivedItem(sessionId)["status"].toString("open") == "open";
            const QString file = dir + "/capture.pcap";
            if (open && st["tcpdump"].toBool()) {
                // complete once its size holds still: three checks in a row
                qint64 last = -2;
                int still = 0;
                for (int i = 0; i < 40 && still < 3; ++i) {
                    const QFileInfo fi(file);
                    const qint64 now = fi.exists() ? fi.size() : -1;
                    still = now == last ? still + 1 : 0;
                    last = now;
                    if (still < 3) QThread::msleep(300);
                }
                if (still < 3) fail("the capture was still growing after the emulator left adb's list (is it still running?)");
            }
            // stopped: the machine-wide record and the case's state let it go
            if (ourProcess) QFile::remove(registryFile(serial));
            else if (!reg.isEmpty() && mayKill && running) {
                reg["stopped_by"] = QJsonObject{{"case", c.id()}, {"case_dir", here}, {"time", nowUtc()}};
                writeRegistry(serial, reg);
            }
            out["stopped"] = true;
            if (open) {
                const QString stopped = nowUtc();
                QJsonObject rec = QJsonDocument::fromJson(readCapped(dir + "/emulator.json", 1 << 20)).object();
                rec["stopped"] = stopped;
                if (expired) rec["after_authorization"] = true;
                const QString version = rec["emulator_revision"].toString(st["emulator_revision"].toString());
                const QJsonObject meta{{"command", st["command"]}, {"tool", "emulator"}, {"tool_version", version}};
                QString failure;
                if (st["tcpdump"].toBool()) {
                    const PcapInfo pi = pcapInfo(file);
                    rec["pcap_bytes"] = double(pi.size);
                    rec["pcap_packets"] = double(pi.packets);
                    out["pcap_packets"] = double(pi.packets);
                    out["pcap_derived"] = sessionId;
                    if (expired) {
                        failure = QString("stopped as cleanup after the authorization ended: the capture (%1 packets) was not acquired and stays in this folder").arg(pi.packets);
                    } else if (!pi.valid || pi.size == 0) {
                        // a pcap starts with its header: no file means tcpdump never ran (the emulator did not boot, or failed)
                        failure = "the emulator left no capture (capture.pcap is empty, missing or not a pcap)";
                    } else if (pi.packets == 0) {
                        failure = "the capture holds a pcap header and no packet: the emulator's traffic did not pass through -tcpdump (Wi-Fi "
                                  "through netsim bypasses it), so nothing was acquired";
                        out["pcap_header_only"] = true;
                        out["warning"] = failure;
                    } else {
                        QJsonObject em{{"source", "emulator -tcpdump of AVD " + recordedAvd + " (" + serial + ")"},
                                       {"method", "emulator -tcpdump"}, {"tool", "emulator"}, {"tool_version", version},
                                       {"acquired_from", "AVD " + recordedAvd + " (" + serial + ")"}, {"packets", double(pi.packets)},
                                       {"description", QString("network capture of the emulator's virtual network from %1 to %2, %3 packets%4")
                                                           .arg(st["started"].toString(), stopped)
                                                           .arg(pi.packets)
                                                           .arg(pi.cut ? ", its last record cut short" : "")}};
                        if (pi.cut) em["partial"] = true;
                        const QJsonObject e = c.addEvidenceFile(file, em, ctx.actor);
                        out["pcap_evidence"] = e["id"];
                        out["next"] = "examine the capture: evidence " + e["id"].toString() + " (tshark, or the network tools)";
                    }
                }
                writeFile(dir + "/emulator.json", QJsonDocument(rec).toJson());
                if (failure.isEmpty()) {
                    QJsonObject sealMeta = meta;
                    sealMeta["summary"] = out.contains("pcap_evidence") ? "emulator session; its network capture acquired as " + out["pcap_evidence"].toString()
                                                                        : QStringLiteral("emulator session record (AVD, system image, network, command)");
                    if (expired) sealMeta["after_authorization"] = true;
                    out["session_sealed"] = c.sealDerived(dir, sealMeta, ctx.actor)["id"];
                } else {
                    c.failDerived(dir, failure, meta, ctx.actor);
                    out["session_failed"] = failure.left(200);
                    if (st["tcpdump"].toBool()) out["pcap_failed"] = true;
                }
            }
            if (!st.isEmpty()) {
                all.remove(serial);
                c.setState("emulators", all);
            }
            return out;
        }};

    // --- raw QEMU ---------------------------------------------------------------------------------------------

    m << Method{
        "qemu.start",
        "Boots a disk image from the evidence in QEMU (qemu-system-x86_64 or -aarch64) in a nebula pane, without ever writing "
        "to it: the image is the read-only backing file of a qcow2 overlay (qemu-img create -b) in a derived folder, and every "
        "write of the guest lands in the overlay. Only raw images and standalone qcow2 (no backing file, no data file; checked "
        "over the whole chain qemu-img info describes): other formats open files their header names. No network unless "
        "network=user, which needs the authorization in force. gdb_port opens QEMU's gdbstub on 127.0.0.1, paused starts with "
        "the CPU halted (-S) until a debugger continues. Seal the overlay with derived.seal when QEMU exits; an overlay that "
        "could not be made, or a QEMU that did not start, leaves the folder failed. extra is an allowlist: firmware and kernel "
        "files by absolute path (-bios, -kernel, -initrd, -dtb), machine, CPU, memory, boot, display (-vnc on 127.0.0.1 only), "
        "devices that reach nothing of this machine, serial and monitor on stdio, none, null or vc, and file secrets "
        "(-object secret,id=<id>,file=<path>, named by id: password-secret=<id>). Refused: the gdbstub flags (gdb_port= instead), "
        "networks, disks, sockets, logs and pid files, plugins, migration, and anything that names the case's evidence or "
        "carries a credential.",
        schema({{"arch", str("x86_64 | aarch64")}, {"image", str("evidence id (or file) of a disk image")},
                {"format", str("raw | qcow2 (default: what qemu-img info finds; other formats are refused)")},
                {"memory", num("MB, default 4096")}, {"cpus", num("default 4")},
                {"kvm", boolean("hardware acceleration (default: x86_64 on an x86-64 host with /dev/kvm)")},
                {"gdb_port", num("QEMU gdbstub port on 127.0.0.1")}, {"paused", boolean("start halted (-S)")},
                {"headless", boolean("-nographic: serial console in the pane")},
                {"network", str("none (default) | user (needs the authorization in force)")},
                {"drive_if", str("virtio (default) | ide | scsi")}, {"extra", arr("more QEMU arguments (-bios, -kernel, ...)")}},
               {"arch"}),
        Method::Write, true,
        [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
            Case &c = ctx.kase();
            QemuOptions o;
            o.arch = reqStr(p, "arch");
            if (o.arch != "x86_64" && o.arch != "aarch64") throw Error("arch must be x86_64 or aarch64");
            o.extra = strList(p, "extra");
            checkQemuExtra(c, o.extra);
            const QString qemu = requireTool("qemu-system-" + o.arch);
            o.memoryMb = intParam(p, "memory", 4096, 128, 1 << 20);
            o.cpus = intParam(p, "cpus", 4, 1, 256);
            QString host = QSysInfo::currentCpuArchitecture();
            if (host == "arm64") host = "aarch64";   // Qt's name for it
            const bool kvmHere = QFileInfo::exists("/dev/kvm") && host == o.arch;
            o.kvm = p["kvm"].isBool() ? p["kvm"].toBool() : kvmHere;
            if (o.kvm && !kvmHere) throw Error("KVM is not available for " + o.arch + " guests on this machine (kvm=false emulates)");
            o.gdbPort = intParam(p, "gdb_port", 0, 1, 65535);
            o.paused = p["paused"].toBool();
            o.headless = p["headless"].toBool();
            // clients send "" for a field left empty: the default
            const QString network = p["network"].toString().trimmed(), driveIf = p["drive_if"].toString().trimmed();
            if (!network.isEmpty()) o.network = network;
            if (o.network != "none" && o.network != "user") throw Error("network must be none or user");
            if (o.network == "user") {
                // a guest under examination may hold anything: it reaches a network only under an authorization in force
                const QString why = c.authorizationProblem();
                if (!why.isEmpty())
                    throw Refused("refused: network=user lets the guest reach every network this machine reaches, which needs the authorization in force (" +
                                  why + "). " + kAskLead);
            }
            if (!driveIf.isEmpty()) o.driveIf = driveIf;
            if (o.driveIf != "virtio" && o.driveIf != "ide" && o.driveIf != "scsi") throw Error("drive_if must be virtio, ide or scsi");
            o.name = "nebula-" + c.id();
            QString image, format, overlayDir, overlayId;
            if (given(p, "image")) {
                const QString given = p["image"].toString().trimmed();
                image = c.resolveEvidence(evidenceRef(ctx, given), {{"description", "disk image"}}, ctx.actor, ctx.cwd);
                const QString path = c.evidenceFile(image);
                format = p["format"].toString().trimmed();
                static const QRegularExpression fmtRe("^[a-z0-9]+$");
                if (!format.isEmpty() && format != "raw" && format != "qcow2")
                    throw Refused("refused: format=" + format + ": qemu.start boots raw images and standalone qcow2 only, since other formats (VMDK and the like) "
                                  "open files their header names. Convert it in a derived artifact (qemu-img convert -O raw) and start that.");
                overlayDir = c.beginDerived("qemu-overlay", {{"inputs", QJsonArray{image}}, {"tool", "qemu-img"}, {"tool_version", toolVersion("qemu-img")}});
                overlayId = derivedIdOf(overlayDir);
                try {
                    // the whole chain the header describes, each node checked (format, backing, data file, children)
                    QStringList infoArgs{"info", "--output=json", "--backing-chain"};
                    if (!format.isEmpty()) infoArgs << "-f" << format;
                    const RunResult info = runTool(ctx, "qemu-img", infoArgs << path, timeout(120000));
                    if (!info.ok()) throw Error("qemu-img info failed: " + info.errText());
                    writeFile(overlayDir + "/image-info.json", info.out);
                    const QJsonDocument doc = QJsonDocument::fromJson(info.out);
                    const QString why = qemuImageProblem(doc);
                    if (!why.isEmpty())
                        throw Refused("refused: the image cannot be booted as it is: " + why + ". If it is a raw disk, pass format=raw.");
                    const QJsonObject ij = doc.isArray() ? doc.array().first().toObject() : doc.object();
                    if (format.isEmpty()) format = ij["format"].toString();
                    if (!fmtRe.match(format).hasMatch()) throw Error("qemu-img info did not name the image's format; pass format=");
                    const QString overlay = overlayDir + "/overlay.qcow2";
                    const RunResult cr = runTool(ctx, "qemu-img", qemuImgOverlayArgs(path, format, overlay), timeout(120000), overlayDir);
                    if (!cr.ok() || !QFileInfo::exists(overlay)) throw Error("qemu-img create failed: " + cr.errText());
                    o.drive = overlay;
                } catch (const std::exception &e) {
                    // the folder is named in the custody log already (the qemu-img runs): it stays, failed, with why
                    failQuietly(c, overlayDir, "no overlay: " + QString::fromUtf8(e.what()).left(300), ctx.actor);
                    throw;
                }
            }
            const QStringList args = qemuArgs(o);
            const QString command = commandLine(qemu, args);   // for the records; the pane gets it quoted for its shell
            int pane = -1;
            try {
                pane = openPane(ctx, QStringList{qemu} + args, overlayDir.isEmpty() ? c.dir() : overlayDir);
            } catch (const std::exception &e) {
                if (!overlayDir.isEmpty()) failQuietly(c, overlayDir, "QEMU did not start: " + QString::fromUtf8(e.what()).left(300), ctx.actor);
                throw;
            }
            const QString started = nowUtc();
            if (!overlayDir.isEmpty())
                writeFile(overlayDir + "/qemu.json", QJsonDocument(QJsonObject{{"command", command}, {"image", image}, {"format", format}, {"started", started}}).toJson());
            QJsonObject st{{"arch", o.arch}, {"pane", pane}, {"started", started}, {"command", command}, {"network", qemuNetworkOf(args)}};
            if (!image.isEmpty()) {
                st["image"] = image;
                st["overlay"] = o.drive;
                st["overlay_id"] = overlayId;
            }
            if (o.gdbPort) st["gdb_port"] = o.gdbPort;
            c.setState("qemu", st);
            // the network as the command line gives it, read back from the arguments that ran
            QJsonObject out{{"pane", pane}, {"arch", o.arch}, {"kvm", o.kvm}, {"paused", o.paused}, {"network", qemuNetworkOf(args)}, {"command", command}};
            QJsonArray hints;
            if (!image.isEmpty()) {
                out["image"] = image;
                out["format"] = format;
                out["overlay"] = o.drive;
                out["overlay_id"] = overlayId;
                hints << "the guest writes into " + o.drive + "; the evidence is its read-only backing file. When QEMU exits: derived.seal id=" + overlayId;
            }
            if (o.gdbPort) {
                out["gdb_port"] = o.gdbPort;
                hints << QString("gdbstub on 127.0.0.1:%1 (gdb: target remote 127.0.0.1:%1)%2").arg(o.gdbPort).arg(o.paused ? "; the CPU waits for `continue`" : "");
            }
            if (o.arch == "aarch64" && o.extra.isEmpty())
                hints << "the aarch64 'virt' machine needs firmware or a kernel: extra=[\"-bios\",\"/usr/share/edk2/aarch64/QEMU_EFI.fd\"]";
            out["hints"] = hints;
            return out;
        }};

    return m;
}

} // namespace Fx
