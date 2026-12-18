#pragma once
#include "fx.h"
#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>

// Android devices, live acquisition, the Android Emulator and raw QEMU (android.cpp). The methods are offered through
// androidMethods(); what follows are the pure pieces they are built from (parsers of adb output, device path rules and
// command builders), kept apart so they can be tested without a device.
namespace Fx::Android {

// --- adb output ---------------------------------------------------------------------------------------------------

struct AdbDevice {
    QString serial;
    QString state;                  // device, offline, unauthorized, recovery, sideload, "no permissions (...)"
    QMap<QString, QString> attrs;   // usb, product, model, device, transport_id
};
// `adb devices -l`. Skips the header and the daemon's "* ..." lines.
QList<AdbDevice> parseDevices(const QString &text);

// `adb shell getprop`: "[key]: [value]" lines; values may span lines.
QMap<QString, QString> parseGetprop(const QString &text);

struct PackageEntry {
    QString package, path, uid, versionCode, installer;
};
// `pm list packages -f -U --show-versioncode`: "package:<path>=<package> versionCode:<n> uid:<uid>"
QList<PackageEntry> parsePackageList(const QString &text);
// `pm path <package>`: the APK paths, base first
QStringList parsePmPath(const QString &text);
// "/data/app/.../split_config.arm64_v8a.apk" -> "split_config.arm64_v8a"; base.apk -> "base"
QString splitName(const QString &apkPath);

struct Badging {
    QString package, versionCode, versionName, split;   // split: empty for a base APK
};
// The first line of `aapt2 dump badging`: package: name='…' versionCode='…' versionName='…' [split='…']. aapt2
// escapes nothing, so the package is the name='…' right after "package: " (a versionName such as
// "1.0' name='com.other" cannot replace it), and versionName ends where the keys aapt2 writes after it begin.
Badging parseBadging(const QString &text);
// `aapt2 dump packagename`: the manifest's package attribute, exactly as stored (its first non-empty line)
QString parsePackageName(const QString &text);

// The package's own block of `dumpsys package <pkg>`: version_code, version_name, first_install, last_update
// (device local time, as printed), installer, uid, target_sdk, granted_permissions (count).
QJsonObject parseDumpsysPackage(const QString &text, const QString &package);

// Lines of a `logcat -v threadtime` text: {lines, levels: {I: n, ...}, first, last} (first and last are timestamps)
QJsonObject logcatSummary(const QString &text);

// --- device paths -------------------------------------------------------------------------------------------------

// A device path made absolute and canonical ("/sdcard/../data/x/" -> "/data/x"); "" when it is not absolute.
QString cleanDevicePath(const QString &path);

// The largest Android user id: an app's uid is user * 100000 + its app id, and uids are 32-bit signed
constexpr int kMaxAndroidUser = 21474;

// Where a device path sits relative to app storage.
struct AppLocation {
    QString package;     // the app whose storage holds the path ("" when none)
    int user = 0;        // Android user (0 for the owner); -1 when the path's user id is not one (out of range)
    bool internal = false;   // under the app's private data dir (/data/data, /data/user/N), where run-as works
    // An app-specific folder of shared storage. Its file system ignores letter case, so the folder also belongs to
    // every installed app whose name differs from package only in case (com.Example.App and com.example.app).
    bool shared = false;
    QString relative;    // the path relative to the app's private data dir ("." for the dir itself), when internal
};
// /data/data/<pkg>, /data/user/<n>/<pkg>, /data/user_de/<n>/<pkg>, /data/app/[~~x/]<pkg>-<suffix>, and the
// app-specific folders of shared storage (/sdcard, /storage/emulated/<n>, /storage/self/primary, /data/media/<n>:
// Android/data|obb|media/<pkg>, in any letter case: shared storage does not tell cases apart). package is the name as
// the path writes it, never changed in case: package names are case-sensitive everywhere else.
AppLocation appLocation(const QString &cleanPath);
// True when the path holds data of every app: their storage (/, /data, /data/data, /sdcard, /sdcard/Android/data,
// ...), their keys or their accounts (see holdsAppSecrets), the system's records of every app (/data/system*,
// /data/misc_ce, /data/misc_de, packages.xml, task snapshots, ...), a block device, or a folder above those. Pulling
// it would take apps outside the scope along.
bool holdsEveryApp(const QString &cleanPath);
// True for the keystore (/data/misc/keystore and everything in it) and the account databases
// (/data/system_ce/<n>/accounts_ce.db, ...): the credentials of every app on the device.
bool holdsAppSecrets(const QString &cleanPath);
// True for a path that reaches other places under another name, so rules on its text would read the wrong name:
// /proc/<pid>/root, cwd, fd, map_files, exe, mem and environ (self, thread-self and tasks too), /data_mirror (every
// app's private data mounted again) and /mnt/expand (adopted storage). Refused outright.
bool isDeviceAlias(const QString &cleanPath);

// The device paths a shell command line names: its words that start with '/', read after its quotes and backslashes
// are taken out, as the device's shell reads simple quoting ("cat '/data/da''ta/x' >/sdcard/o" -> /data/data/x,
// /sdcard/o), and the alternatives of a brace expansion ({/data/x,/dev/null} -> /data/x, /dev/null). A best effort on
// the text: variables and substitutions are seen only as the characters they are.
QStringList commandPaths(const QString &command);
// The simple commands of a command line as words, read as commandPaths reads it (quotes and backslashes out), split
// at ; | & ( ) < > ` { } and newlines
QList<QStringList> simpleCommands(const QString &command);
// The authorities of the content:// URIs a command names (content://sms/inbox -> sms; a "<user>@" prefix dropped)
QStringList contentAuthorities(const QString &command);
// `dumpsys package providers`: authority -> the package whose provider registered it
QMap<QString, QString> parseProviderAuthorities(const QString &text);
// Why android.shell refuses a command for what it runs, before any path or name check: logcat (android.logcat keeps
// the log), bug reports, dumpsys and cmd of services that hold every app's state unless they name an in-scope package
// (and of services not on the list), pm list packages, pm dump and queries without an in-scope package, am intents
// that do not name an in-scope component or package (an implicit broadcast reaches every app), am dumpheap, profile
// and attach-agent without an in-scope package, and service call. "" when none applies. A best effort on the text.
QString shellVerbProblem(const QString &command, const std::function<bool(const QString &)> &packageInScope);
// The identity a shell command runs its file access as: {"su", "0"} when it calls su, {"run-as", <package>} when it
// runs run-as for a package, {} for the shell user. Paths are resolved on the device as that identity.
QStringList shellIdentity(const QString &command);
// A device shell script that prints the canonical name of each path (readlink -f), one line each in order, and an
// empty line for a path that cannot be resolved
QString resolveScript(const QStringList &paths);
// The folder part of a path before its first pattern or expansion character (* ? [ { $ `): "/data/data/com.x*/db"
// -> "/data/data"; the path itself when it holds none.
QString fixedPrefix(const QString &path);

// One argument for the device's shell (adb joins its arguments into one sh command line): 'single quotes'
QString deviceQuote(const QString &arg);

// --- files --------------------------------------------------------------------------------------------------------

bool isTar(const QByteArray &head);   // a ustar header (POSIX or GNU) at the start

struct TarEntry {
    QString name;
    qint64 size = 0;
    char type = '0';   // '0' file, '5' directory, '2' symlink, ...
};
// The members of a tar file (ustar, GNU long names, pax paths), at most `max` of them; *count gets the number of
// members and *bytes the size of their contents, all of them.
QList<TarEntry> tarEntries(const QString &file, int max, qint64 *count = nullptr, qint64 *bytes = nullptr);
bool isPng(const QByteArray &data);
// width and height from a PNG's IHDR, {0, 0} when it is not one
QPair<int, int> pngSize(const QByteArray &data);

// --- the emulator and QEMU ----------------------------------------------------------------------------------------

// "key = value" lines (AVD .ini files, source.properties)
QMap<QString, QString> parseIni(const QString &text);

struct SystemImage {
    QString id;      // "system-images;android-34;google_apis;x86_64"
    QString api, tag, abi, path, description;
};
// The installed system images under <sdk>/system-images/<api>/<tag>/<abi>
QList<SystemImage> systemImages(const QString &sdk);
// <sdk>/system-images/<api>/<tag>/<abi> for an id; "" when the id is malformed
QString systemImageDir(const QString &sdk, const QString &id);

struct EmulatorOptions {
    QString avd;
    int port = 0;              // console port (serial emulator-<port>), 0: the emulator picks
    QString proxy;             // host:port or http://host:port
    bool writableSystem = false, wipe = false, headless = false, cold = true;
    QString tcpdumpFile;       // -tcpdump <file>
    QStringList extra;         // emulator options before the QEMU passthrough (network and quiet flags)
    int gdbPort = 0;           // QEMU gdbstub on 127.0.0.1
};
// Arguments for `emulator`. The QEMU passthrough (-qemu ...) comes last, as the emulator requires.
QStringList emulatorArgs(const EmulatorOptions &o);

// The options an emulator lists in `emulator -help-all` (lines that start with two spaces and the option)
QSet<QString> emulatorOptionNames(const QString &helpAll);
// The guest network of an emulator.start, as flags for this emulator. mode: none (the guest reaches no network:
// user-mode networking with restrict=on on the radio and Wi-Fi), proxy (TCP through -http-proxy; DNS and UDP leave
// without it) or full. Wi-Fi through netsim (feature WiFiPacketStream) is turned off whenever the mode restricts or
// proxies the network or a capture runs, since netsim's Wi-Fi bypasses -tcpdump, -http-proxy and restrict=on.
struct EmulatorNetwork {
    QString mode;
    QStringList args;      // flags to add
    QStringList missing;   // flags the mode needs that this emulator does not list
    QStringList notes;     // what the mode covers and what it does not, for the record
};
EmulatorNetwork emulatorNetwork(const QString &mode, bool proxy, bool tcpdump, const QSet<QString> &options);
// -no-metrics and -crash-report-mode disabled, those of them this emulator lists
QStringList emulatorQuietArgs(const QSet<QString> &options);

// A pcap or pcapng file: whether it is one, how many packets it holds and whether its last record is cut. A pcap with
// a header and no packet is what -tcpdump leaves when the traffic went elsewhere (netsim's Wi-Fi).
struct PcapInfo {
    bool valid = false, ng = false, cut = false;
    qint64 packets = 0, size = 0;
};
PcapInfo pcapInfo(const QString &file);

struct QemuOptions {
    QString arch;              // x86_64 | aarch64
    QString drive;             // disk file (the overlay), empty for none
    QString driveFormat = "qcow2";
    QString driveIf = "virtio";
    int memoryMb = 4096, cpus = 4;
    bool kvm = false, paused = false, headless = false;
    QString network = "none";  // none | user
    int gdbPort = 0;           // gdbstub on 127.0.0.1
    QString name;              // -name
    QStringList extra;
};
QStringList qemuArgs(const QemuOptions &o);
// qemu-img create -f qcow2 -F <format> -b <backing> <overlay>
QStringList qemuImgOverlayArgs(const QString &backing, const QString &backingFormat, const QString &overlay);
// Why an image described by `qemu-img info --output=json --backing-chain` may not be booted, or "": only raw and a
// qcow2 with no backing file and no external data file, since every other format, a backing chain, a data file or a
// child node other than the file itself makes QEMU open files of this machine that the header names.
QString qemuImageProblem(const QJsonDocument &info);
// Why the extra QEMU arguments of qemu.start are refused, or "": an allowlist of options. Refused: the gdbstub (-s,
// -gdb: gdb_port= instead), networks (-nic, -net, -netdev: network=), disks (-drive, -hd*, -cdrom, ...: image=),
// monitors, serial and parallel ports except stdio, none, null and vc, character devices, logs, pid files, traces,
// migration, snapshots, config files, plugins and every other option not listed; -vnc only on loopback; devices that
// pass host hardware, memory or files through; backends named by id. pathProblem judges each file an option names
// (-bios, -kernel, -initrd, -dtb, -object secret file=).
QString qemuExtraProblem(const QStringList &extra, const std::function<QString(const QString &)> &pathProblem);
// The guest network a QEMU command line gives: none, user (also QEMU's default NIC when none is named), or the kinds
// named, joined with '+'
QString qemuNetworkOf(const QStringList &argv);

// The components `dumpsys package <package>` names for the package (resolver tables and registered providers), as
// package/class in the dump's form; types gets activity, receiver, service or provider for each
QStringList parsePackageComponents(const QString &dumpsys, const QString &package, QMap<QString, QString> *types = nullptr);
// package/.Cls -> package/package.Cls
QString fullComponent(const QString &component);
// The enabled state a user set for components (pm enable/disable, the app itself): full class name -> enabled, from the
// disabledComponents and enabledComponents lists of `dumpsys package <package>` for that user
QMap<QString, bool> parseComponentSettings(const QString &dumpsys, int user);
// The first ActivityInfo or ServiceInfo of `cmd package query-activities|query-services|query-receivers`: the
// manifest's enabled and exported flags and its permission
struct ComponentInfo {
    bool found = false;
    QString name, permission;
    int enabled = -1, exported = -1;   // -1: not shown
};
ComponentInfo parseResolveInfo(const QString &text);

// A device time as dumpsys prints it (device local time, "2024-01-02 03:04:05") with the device's time zone (an IANA
// name), in ISO 8601 with its offset; "" when either cannot be read
QString deviceTimeIso(const QString &local, const QString &zone);

} // namespace Fx::Android
