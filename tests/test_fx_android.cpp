#include "forensics/android.h"
#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/runner.h"
#include "platform.h"
#include "paths.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;
using namespace Fx::Android;

static void write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

static QByteArray read(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// The files under dir (hidden ones and the case's own .nebula too) that hold any of the values in clear, relative
// to dir
static QStringList filesHolding(const QString &dir, const QStringList &values) {
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString f = it.next();
        const QByteArray data = read(f);
        for (const QString &v : values)
            if (data.contains(v.toUtf8())) {
                out << QDir(dir).relativeFilePath(f);
                break;
            }
    }
    return out;
}

static QString shq(const QString &s) {
    QString r = s;
    r.replace('\'', "'\\''");
    return "'" + r + "'";
}

// --- pure pieces --------------------------------------------------------------------------------------------------

static QByteArray tarHeader(const QByteArray &name, qint64 size, char type) {
    QByteArray h(512, '\0');
    h.replace(0, qMin<int>(int(name.size()), 100), name.left(100));
    const QByteArray sz = QByteArray::number(size, 8).rightJustified(11, '0');
    h.replace(124, 11, sz);
    h[156] = type;
    h.replace(257, 6, QByteArray("ustar\0", 6));
    h.replace(263, 2, "00");
    return h;
}

static QByteArray padded(const QByteArray &data) { return data + QByteArray((512 - data.size() % 512) % 512, '\0'); }

static void parsers() {
    // adb devices -l, with the daemon's chatter, a CRLF and a multi-word state
    const QList<AdbDevice> devs = parseDevices(
        "* daemon not running; starting now at tcp:5037\n* daemon started successfully\nList of devices attached\n"
        "emulator-5554          device product:sdk_gphone64_x86_64 model:sdk_gphone64_x86_64 device:emu64xa transport_id:1\r\n"
        "R58M12345              unauthorized usb:1-4 transport_id:2\n"
        "0123456789ABCDEF       no permissions (missing udev rules? user is in the plugdev group); see [http://developer.android.com/tools/device.html] usb:1-5 transport_id:3\n\n");
    CHECK(devs.size() == 3);
    if (devs.size() == 3) {
        CHECK_EQ(devs[0].serial, "emulator-5554");
        CHECK_EQ(devs[0].state, "device");
        CHECK_EQ(devs[0].attrs.value("model"), "sdk_gphone64_x86_64");
        CHECK_EQ(devs[0].attrs.value("transport_id"), "1");
        CHECK_EQ(devs[1].state, "unauthorized");
        CHECK(devs[2].state.startsWith("no permissions"));
        CHECK_EQ(devs[2].attrs.value("usb"), "1-5");
    }

    const auto props = parseGetprop("[ro.product.model]: [Pixel 6]\r\n[ro.build.fingerprint]: [google/oriole/oriole:14/AP1A/1:user/release-keys]\n"
                                    "[ro.multi]: [one\ntwo]\n[empty]: []\ngarbage\n");
    CHECK_EQ(props.value("ro.product.model"), "Pixel 6");
    CHECK_EQ(props.value("ro.build.fingerprint"), "google/oriole/oriole:14/AP1A/1:user/release-keys");
    CHECK_EQ(props.value("ro.multi"), "one\ntwo");
    CHECK(props.contains("empty") && props.value("empty").isEmpty());

    const auto pk = parsePackageList("package:/data/app/~~QmFzZTY0==/com.example.app-cGtnMQ==/base.apk=com.example.app versionCode:42 uid:10123\n"
                                     "package:com.plain\n\nWARNING: linker: noise\n");
    CHECK(pk.size() == 2);
    if (pk.size() == 2) {
        CHECK_EQ(pk[0].path, "/data/app/~~QmFzZTY0==/com.example.app-cGtnMQ==/base.apk");
        CHECK_EQ(pk[0].package, "com.example.app");
        CHECK_EQ(pk[0].versionCode, "42");
        CHECK_EQ(pk[0].uid, "10123");
        CHECK_EQ(pk[1].package, "com.plain");
        CHECK(pk[1].path.isEmpty());
    }

    const QStringList paths = parsePmPath("package:/data/app/x/com.a-1/split_config.en.apk\npackage:/data/app/x/com.a-1/base.apk\n");
    CHECK(paths.size() == 2 && paths[0].endsWith("/base.apk"));
    CHECK_EQ(splitName(paths.value(1)), "split_config.en");
    CHECK(parsePmPath("package:/data/app/com.old-1.apk\n") == QStringList{"/data/app/com.old-1.apk"});

    const Badging b = parseBadging("package: name='com.example.app' versionCode='42' versionName='1.4.2' platformBuildVersionName='14' split='config.x86_64'\nsdkVersion:'24'\n");
    CHECK_EQ(b.package, "com.example.app");
    CHECK_EQ(b.versionCode, "42");
    CHECK_EQ(b.versionName, "1.4.2");
    CHECK_EQ(b.split, "config.x86_64");
    // AND-2: aapt2 escapes nothing, so a versionName can plant another name=; the package is the one after "package: "
    const Badging evil = parseBadging("package: name='com.other.app' versionCode='1' versionName='1.0' name='com.example.app' "
                                      "platformBuildVersionName='14' compileSdkVersion='34'\r\n");
    CHECK_EQ(evil.package, "com.other.app");
    CHECK_EQ(evil.versionName, "1.0' name='com.example.app");
    CHECK(evil.split.isEmpty());
    // a copy of a key aapt2 writes after versionName, planted inside it, comes before aapt2's own
    const Badging planted = parseBadging("package: name='com.other.app' versionCode='1' versionName='1' platformBuildVersionName='9' "
                                         "platformBuildVersionName='14' compileSdkVersion='34'\n");
    CHECK_EQ(planted.versionName, "1' platformBuildVersionName='9");
    CHECK(parseBadging("sdkVersion:'24'\npackage: name='com.a.b'\n").package == "com.a.b");
    CHECK(parseBadging("  package: name='com.example.app'\n").package.isEmpty());   // only a line that starts with it
    CHECK_EQ(parsePackageName("\ncom.example.app\r\n"), "com.example.app");

    const QString dumpsys =
        "Packages:\n  Package [com.example.app] (a1b2c3d):\n    userId=10123\n    versionCode=42 minSdk=24 targetSdk=34\n    versionName=1.4.2\n"
        "    firstInstallTime=2026-12-01 10:00:01\n    lastUpdateTime=2026-12-02 09:30:00\n    installerPackageName=com.android.vending\n"
        "    install permissions:\n      android.permission.INTERNET: granted=true\n    User 0: installed=true\n      runtime permissions:\n"
        "        android.permission.CAMERA: granted=true, flags=[ USER_SET ]\n        android.permission.READ_CONTACTS: granted=false, flags=[ ]\n"
        "  Package [com.other] (beef):\n    versionCode=7 minSdk=21 targetSdk=30\n\nHidden system packages:\n  Package [com.example.app] (f00):\n    versionCode=1\n";
    const QJsonObject st = parseDumpsysPackage(dumpsys, "com.example.app");
    CHECK_EQ(st["version_code"].toString(), "42");
    CHECK_EQ(st["target_sdk"].toString(), "34");
    CHECK_EQ(st["version_name"].toString(), "1.4.2");
    CHECK_EQ(st["first_install"].toString(), "2026-12-01 10:00:01");
    CHECK_EQ(st["installer"].toString(), "com.android.vending");
    CHECK_EQ(st["uid"].toString(), "10123");
    CHECK(st["granted_permissions"].toInt() == 2);
    CHECK_EQ(parseDumpsysPackage(dumpsys, "com.other")["version_code"].toString(), "7");
    CHECK(parseDumpsysPackage(dumpsys, "com.none").isEmpty());

    const QJsonObject ls = logcatSummary("--------- beginning of main\n2026-12-17 13:00:01.100  1200  1250 I AM: x\n"
                                         "2026-12-17 13:00:03.000 +0000  4321  4321 E Rt: y\n12-17 13:00:04.000     1     2 W T: z\n");
    CHECK(ls["entries"].toInt() == 3);
    CHECK(ls["levels"].toObject()["E"].toInt() == 1);
    CHECK_EQ(ls["first"].toString(), "2026-12-17 13:00:01.100");
    CHECK_EQ(ls["last"].toString(), "12-17 13:00:04.000");

    // device paths: canonical form, whose storage, and folders that hold every app
    CHECK_EQ(cleanDevicePath("/sdcard/../data/data/com.x/./db/"), "/data/data/com.x/db");
    CHECK_EQ(cleanDevicePath("/data/data/com.example.app/../com.other.app"), "/data/data/com.other.app");
    CHECK_EQ(cleanDevicePath("relative/path"), "");
    CHECK_EQ(cleanDevicePath("/../.."), "/");
    CHECK_EQ(cleanDevicePath("/../data/data/com.other.app"), "/data/data/com.other.app");
    const AppLocation l1 = appLocation("/data/data/com.example.app/databases/app.db");
    CHECK_EQ(l1.package, "com.example.app");
    CHECK(l1.internal && l1.user == 0);
    CHECK_EQ(l1.relative, "databases/app.db");
    const AppLocation l2 = appLocation("/data/user/10/com.example.app");
    CHECK(l2.internal && l2.user == 10);
    CHECK_EQ(l2.relative, ".");
    const AppLocation l3 = appLocation("/storage/emulated/0/Android/data/com.example.app/files");
    CHECK_EQ(l3.package, "com.example.app");
    CHECK(!l3.internal);
    CHECK_EQ(appLocation("/data/app/~~abc==/com.example.app-def==/base.apk").package, "com.example.app");
    CHECK_EQ(appLocation("/data/user_de/0/com.example.app/x").package, "com.example.app");
    CHECK_EQ(appLocation("/mnt/user/0/emulated/0/Android/obb/com.example.app").package, "com.example.app");
    // shared storage ignores letter case: these are the same folder as .../Android/data/<pkg>
    CHECK_EQ(appLocation("/sdcard/android/DATA/com.other.app/files").package, "com.other.app");
    CHECK_EQ(appLocation("/storage/emulated/0/ANDROID/media/com.other.app").package, "com.other.app");
    CHECK(appLocation("/sdcard/Download/x.pdf").package.isEmpty());
    CHECK(appLocation("/data/local/tmp").package.isEmpty());
    for (const char *p : {"/", "/data", "/data/data", "/data/user", "/data/user/0", "/data/user_de/0", "/data/app", "/data/app/~~abc==", "/sdcard",
                          "/storage/emulated/0", "/storage", "/sdcard/Android", "/sdcard/Android/data", "/data/media/0", "/mnt",
                          "/mnt/user/0/emulated/0", "/storage/self/primary/Android/obb", "/sdcard/ANDROID", "/sdcard/android/Data",
                          // every app's keys and accounts, and the folders that hold them
                          "/data/misc", "/data/misc/keystore", "/data/misc/keystore/persistent.sqlite", "/data/system", "/data/system_ce",
                          "/data/system_ce/0", "/data/system_de/0", "/data/system/users/0", "/data/system_ce/0/accounts_ce.db",
                          "/data/system/users/0/accounts.db",
                          // the system's records of every app: the package list, task snapshots, per-user app data, profiles,
                          // traces and crash dumps, and whole partitions (AND-1, lab: commands that enumerate every app)
                          "/data/system/packages.xml", "/data/system/packages.list", "/data/system_ce/0/snapshots", "/data/misc_ce/0",
                          "/data/misc_de/0/apexdata", "/data/misc/profiles/cur/0/com.other.app", "/data/anr", "/data/tombstones/tombstone_01",
                          "/data/dalvik-cache", "/dev/block/sda", "/dev/block/by-name/userdata", "/dev/mmcblk0", "/dev/mapper/userdata"})
        if (!holdsEveryApp(p)) { std::printf("FAIL holdsEveryApp(%s)\n", p); ++failures; }
    for (const char *p : {"/sdcard/Download", "/data/local/tmp", "/data/data/com.example.app", "/sdcard/DCIM/Camera", "/data/misc/wifi",
                          "/data/systemx", "/dev/null", "/proc/cpuinfo"})
        if (holdsEveryApp(p)) { std::printf("FAIL !holdsEveryApp(%s)\n", p); ++failures; }
    CHECK(holdsAppSecrets("/data/misc/keystore/user_0/10123_USRPKEY_k"));
    CHECK(holdsAppSecrets("/data/system_de/0/accounts_de.db-wal"));
    CHECK(!holdsAppSecrets("/data/misc"));
    CHECK(!holdsAppSecrets("/data/system/packages.xml"));
    // AND-1: names that reach files under another name, refused whatever follows them
    for (const char *p : {"/proc/self/root/data/data/com.other.app", "/proc/1/root/data/misc/keystore", "/proc/self/cwd", "/proc/1234/fd/3",
                          "/proc/self/task/12/root", "/proc/thread-self/root/data", "/proc/1/map_files/1000-2000", "/proc/1/mem", "/proc/1/environ",
                          "/proc/*/root", "/data_mirror", "/data_mirror/data_ce/null/0/com.other.app", "/mnt/expand/1234-abcd/user/0"})
        if (!isDeviceAlias(p)) { std::printf("FAIL isDeviceAlias(%s)\n", p); ++failures; }
    for (const char *p : {"/proc/cpuinfo", "/proc/self/status", "/data/data/com.example.app/root", "/proc/net/tcp", "/mnt/sdcard"})
        if (isDeviceAlias(p)) { std::printf("FAIL !isDeviceAlias(%s)\n", p); ++failures; }
    // AND-10: a user id is read with its range checked; one past int is not user 0
    CHECK(appLocation("/data/user/21474/com.example.app").user == 21474);
    CHECK(appLocation("/data/user/21475/com.example.app").user == -1);
    CHECK(appLocation("/data/user/4294967296/com.example.app/x").user == -1);
    CHECK(appLocation("/data/user_de/99999999999999999999/com.example.app").user == -1);
    CHECK(appLocation("/data/user/0/com.example.app").user == 0);

    // the paths a device command names, as its shell joins quoted pieces; the fixed part before a pattern
    CHECK(commandPaths("cat '/data/da''ta/com.x/f' >/sdcard/o.txt; ls -l /data/local/tmp|grep x") ==
          (QStringList{"/data/data/com.x/f", "/sdcard/o.txt", "/data/local/tmp"}));
    CHECK(commandPaths("tar --file=/sdcard/t.tar $(echo /data/user/0/com.y) x:/z") == (QStringList{"/sdcard/t.tar", "/data/user/0/com.y", "/z"}));
    CHECK(commandPaths("echo hi").isEmpty());
    // AND-8: the alternatives of a brace expansion are paths too, and end at their comma or brace
    CHECK(commandPaths("cat {/data/data/com.other.app/f,/dev/null}") == (QStringList{"/data/data/com.other.app/f", "/dev/null"}));
    CHECK(commandPaths("cp /sdcard/{a,b}.txt /data/local/tmp") == (QStringList{"/sdcard/{a", "/data/local/tmp"}));
    CHECK_EQ(fixedPrefix("/data/data/com.x*/db"), "/data/data");
    CHECK_EQ(fixedPrefix("/data/data/com.example.app/files/*.json"), "/data/data/com.example.app/files");
    CHECK_EQ(fixedPrefix("/data/user/$U/com.x"), "/data/user");
    CHECK_EQ(fixedPrefix("/*"), "/");
    CHECK_EQ(fixedPrefix("/sdcard/Download/a.txt"), "/sdcard/Download/a.txt");
    CHECK_EQ(deviceQuote("data/data/com.x"), "data/data/com.x");
    CHECK_EQ(deviceQuote("it's here"), "'it'\\''s here'");
    CHECK_EQ(deviceQuote("a;rm -rf /"), "'a;rm -rf /'");

    // tar: ustar members, a GNU long name
    {
        QTemporaryDir t;
        const QByteArray longName = QByteArray(120, 'n') + "/file.txt";
        const QByteArray tar = tarHeader("data/data/com.x/a.txt", 5, '0') + padded("hello") + tarHeader("data/data/com.x/sub", 0, '5') +
                               tarHeader("././@LongLink", longName.size() + 1, 'L') + padded(longName + '\0') + tarHeader("cut", 3, '0') + padded("abc") +
                               QByteArray(1024, '\0');
        write(t.path() + "/x.tar", tar);
        CHECK(isTar(tar.left(512)));
        CHECK(!isTar("PK\x03\x04 not a tar"));
        qint64 count = 0, bytes = 0;
        const QList<TarEntry> e = tarEntries(t.path() + "/x.tar", 2, &count, &bytes);
        CHECK(count == 3 && bytes == 8);
        CHECK(e.size() == 2);
        if (e.size() == 2) {
            CHECK_EQ(e[0].name, "data/data/com.x/a.txt");
            CHECK(e[1].type == '5');
        }
        CHECK_EQ(tarEntries(t.path() + "/x.tar", 10).value(2).name, QString::fromUtf8(longName));
    }

    // png
    QByteArray png("\x89PNG\r\n\x1a\n", 8);
    png += QByteArray::fromHex("0000000d") + "IHDR" + QByteArray::fromHex("00000438" "00000960" "0802000000");
    CHECK(isPng(png));
    CHECK(pngSize(png) == qMakePair(1080, 2400));
    CHECK(!isPng("GIF89a"));

    // command builders
    EmulatorOptions eo;
    eo.avd = "Pixel_Test";
    eo.port = 5556;
    eo.proxy = "127.0.0.1:8080";
    eo.headless = true;
    eo.tcpdumpFile = "/c/cap.pcap";
    eo.gdbPort = 1234;
    CHECK_EQ(emulatorArgs(eo).join(' '), "-avd Pixel_Test -port 5556 -no-snapshot-load -no-window -http-proxy http://127.0.0.1:8080 -tcpdump /c/cap.pcap -qemu -gdb tcp:127.0.0.1:1234");
    EmulatorOptions plain;
    plain.avd = "A";
    plain.cold = false;
    plain.writableSystem = plain.wipe = true;
    CHECK_EQ(emulatorArgs(plain).join(' '), "-avd A -wipe-data -writable-system");

    QemuOptions qo;
    qo.arch = "x86_64";
    qo.drive = "/c/d,1/overlay.qcow2";
    qo.kvm = qo.paused = true;
    qo.gdbPort = 1235;
    qo.extra = {"-bios", "x.fd"};
    CHECK_EQ(qemuArgs(qo).join(' '), "-machine q35,accel=kvm -cpu host -m 4096 -smp 4 -drive file=/c/d,,1/overlay.qcow2,format=qcow2,if=virtio -nic none -gdb tcp:127.0.0.1:1235 -S -bios x.fd");
    QemuOptions arm;
    arm.arch = "aarch64";
    arm.network = "user";
    arm.headless = true;
    CHECK_EQ(qemuArgs(arm).join(' '), "-machine virt -cpu max -m 4096 -smp 4 -nic user,model=virtio-net-pci -nographic");
    CHECK_EQ(qemuImgOverlayArgs("/e/disk.img", "raw", "/d/o.qcow2").join(' '), "create -f qcow2 -F raw -b /e/disk.img /d/o.qcow2");

    // AND-8 and the lab's shell rules: what a command runs, before its paths
    {
        const auto inScope = [](const QString &p) { return p == "com.example.app"; };
        CHECK(contentAuthorities("content query --uri content://sms/inbox; content read --uri 'content://10@com.example.app.provider/x'") ==
              (QStringList{"sms", "com.example.app.provider"}));
        CHECK(contentAuthorities("echo hi").isEmpty());
        const auto prov = parseProviderAuthorities("Registered ContentProviders:\n  com.x/.P:\n    Provider{1 com.x/.P}\n\nContentProvider Authorities:\n"
                                                   "  [sms;mms-sms]:\n    Provider{6b com.android.providers.telephony/.SmsProvider}\n"
                                                   "      applicationInfo=ApplicationInfo{2 com.android.providers.telephony}\n"
                                                   "  [com.example.app.provider]:\n    Provider{5a com.example.app/.DataProvider}\n");
        CHECK_EQ(prov.value("sms"), "com.android.providers.telephony");
        CHECK_EQ(prov.value("mms-sms"), "com.android.providers.telephony");
        CHECK_EQ(prov.value("com.example.app.provider"), "com.example.app");
        CHECK(!prov.contains("com.x"));
        struct Case {
            const char *command, *needle;
        };
        for (const Case &t : std::initializer_list<Case>{
                 {"logcat -d", "android.logcat"},
                 {"bugreport /sdcard/b.zip", "every app"},
                 {"dumpsys", "dumpsys with no service"},
                 {"dumpsys -t 30", "dumpsys with no service"},
                 {"dumpsys package", "without an in-scope package"},
                 {"dumpsys package providers", "without an in-scope package"},
                 {"dumpsys package com.other.app", "without an in-scope package"},
                 {"dumpsys meminfo", "without an in-scope package"},
                 {"dumpsys activity top", "without an in-scope package"},
                 {"dumpsys activity top com.example.app", "keeps to one app only"},
                 {"dumpsys window", "not among the services"},
                 {"dumpsys power", "not among the services"},
                 {"cmd wifi status", "not among the services"},
                 {"dumpsys settings", "not among the services"},
                 {"dumpsys --skip battery", "every other service"},
                 {"/system/bin/dumpsys package", "without an in-scope package"},
                 {"pm list packages -f", "android.packages"},
                 {"cmd package list packages", "android.packages"},
                 {"pm dump com.other.app", "without an in-scope package"},
                 {"cmd package query-activities -a android.intent.action.VIEW", "without an in-scope package"},
                 {"am broadcast -a android.intent.action.BOOT_COMPLETED", "implicit intent"},
                 {"am start -a android.intent.action.VIEW -d http://x", "implicit intent"},
                 {"am start -n com.other.app/.Main", "outside the case's scope"},
                 {"am broadcast -p com.other.app -a X", "outside the case's scope"},
                 {"cmd activity start-activity -a X", "implicit intent"},
                 {"am dumpheap 1234 /data/local/tmp/h", "by pid or name"},
                 {"service call package 3", "raw binder transaction"},
                 {"content query --uri $URI", "content:// URI written out"},
                 {"echo x; dumpsys", "dumpsys with no service"}})
            if (!shellVerbProblem(t.command, inScope).contains(t.needle)) {
                std::printf("FAIL shellVerbProblem(%s) = [%s] lacks [%s]\n", t.command, qPrintable(shellVerbProblem(t.command, inScope)), t.needle);
                ++failures;
            }
        for (const char *ok : {"dumpsys package com.example.app", "dumpsys meminfo com.example.app", "dumpsys activity services com.example.app",
                               "dumpsys activity -p com.example.app", "dumpsys battery", "dumpsys -l", "cmd uimode night", "settings get global airplane_mode_on",
                               "am start -n com.example.app/.MainActivity", "am broadcast -n com.example.app/.PingReceiver -a com.example.app.PING",
                               "am start -a android.intent.action.VIEW -p com.example.app", "pm path com.example.app", "id",
                               "cmd package query-receivers -n com.example.app/.PingReceiver", "content query --uri content://com.example.app.provider/x",
                               "ls /sdcard/Download"})
            if (!shellVerbProblem(ok, inScope).isEmpty()) {
                std::printf("FAIL shellVerbProblem(%s) = [%s]\n", ok, qPrintable(shellVerbProblem(ok, inScope)));
                ++failures;
            }
        CHECK(shellIdentity("su 0 cat /data/data/com.example.app/f") == (QStringList{"su", "0"}));
        CHECK(shellIdentity("run-as --user 10 com.example.app ls files") == (QStringList{"run-as", "com.example.app"}));
        CHECK(shellIdentity("ls /sdcard").isEmpty());
        CHECK_EQ(resolveScript({"/sdcard/Download", "/data/it's"}),
                 "for p in /sdcard/Download '/data/it'\\''s'; do readlink -f \"$p\" 2>/dev/null || echo; done");
    }

    // pcap files: packets counted, a header with none told apart, a cut record seen
    {
        QTemporaryDir t;
        const QByteArray header = QByteArray::fromHex("d4c3b2a1020004000000000000000000ffff000001000000");
        const QByteArray frame(60, 'x');
        QByteArray rec = QByteArray::fromHex("01000000000000003c0000003c000000") + frame;
        write(t.path() + "/h.pcap", header);
        write(t.path() + "/p.pcap", header + rec + rec);
        write(t.path() + "/cut.pcap", header + rec + rec.left(30));
        write(t.path() + "/no.pcap", "not a capture at all");
        const PcapInfo h = pcapInfo(t.path() + "/h.pcap"), p2 = pcapInfo(t.path() + "/p.pcap"), cut = pcapInfo(t.path() + "/cut.pcap");
        CHECK(h.valid && h.packets == 0 && !h.cut && h.size == 24);
        CHECK(p2.valid && p2.packets == 2 && !p2.cut);
        CHECK(cut.valid && cut.packets == 1 && cut.cut);
        CHECK(!pcapInfo(t.path() + "/no.pcap").valid);
        CHECK(!pcapInfo(t.path() + "/missing.pcap").valid);
        // big-endian classic and pcapng (a section header, an interface, two enhanced packet blocks)
        write(t.path() + "/be.pcap", QByteArray::fromHex("a1b2c3d4000200040000000000000000ffff00000000000100000001000000000000003c0000003c") + frame);
        CHECK(pcapInfo(t.path() + "/be.pcap").packets == 1);
        const QByteArray shb = QByteArray::fromHex("0a0d0d0a1c0000004d3c2b1a01000000ffffffffffffffff1c000000");
        const QByteArray idb = QByteArray::fromHex("01000000140000000100000000000400" "14000000");
        const QByteArray epb = QByteArray::fromHex("06000000200000000000000000000000000000000000000000000000" "20000000");
        write(t.path() + "/ng.pcapng", shb + idb + epb + epb);
        const PcapInfo ng = pcapInfo(t.path() + "/ng.pcapng");
        CHECK(ng.valid && ng.ng && ng.packets == 2 && !ng.cut);
        write(t.path() + "/ng0.pcapng", shb + idb);
        CHECK(pcapInfo(t.path() + "/ng0.pcapng").packets == 0);
    }

    // the emulator's network: flags from what this emulator lists
    {
        const QSet<QString> opts = emulatorOptionNames("Android Emulator usage:\n  options:\n    -avd <name>     use\n    -feature <name|-name>  x\n"
                                                       "    -no-metrics  Disable\n    -crash-report-mode <option list>  y\n"
                                                       "    -wifi-user-mode-options <option list>  z\n    -network-user-mode-options <list> w\n"
                                                       "  E.g. \"-feature -HVF\"\n-not-an-option\n");
        CHECK(opts.contains("-feature") && opts.contains("-no-metrics") && opts.contains("-network-user-mode-options"));
        CHECK(!opts.contains("-not-an-option") && !opts.contains("-HVF"));
        const EmulatorNetwork none = emulatorNetwork("none", false, false, opts);
        CHECK_EQ(none.args.join(' '), "-feature -WiFiPacketStream -network-user-mode-options restrict=on -wifi-user-mode-options restrict=on");
        CHECK(none.missing.isEmpty());
        CHECK_EQ(emulatorNetwork("proxy", true, false, opts).args.join(' '), "-feature -WiFiPacketStream");
        CHECK(emulatorNetwork("proxy", true, false, opts).notes.join(' ').contains("DNS"));
        CHECK(emulatorNetwork("full", false, false, opts).args.isEmpty());
        CHECK_EQ(emulatorNetwork("full", false, true, opts).args.join(' '), "-feature -WiFiPacketStream");   // the capture sees Wi-Fi
        const EmulatorNetwork old = emulatorNetwork("none", false, false, {"-avd"});
        CHECK(old.args.isEmpty() && old.missing.contains("-network-user-mode-options") && old.missing.contains("-wifi-user-mode-options"));
        CHECK_EQ(emulatorQuietArgs(opts).join(' '), "-no-metrics -crash-report-mode disabled");
        CHECK(emulatorQuietArgs({"-avd"}).isEmpty());
        EmulatorOptions withNet;
        withNet.avd = "A";
        withNet.extra = none.args;
        withNet.gdbPort = 9;
        CHECK(emulatorArgs(withNet).join(' ').endsWith("-no-snapshot-load " + none.args.join(' ') + " -qemu -gdb tcp:127.0.0.1:9"));
    }

    // AND-3: only raw and a standalone qcow2, over the whole chain qemu-img describes
    {
        const auto problem = [](const char *json) { return qemuImageProblem(QJsonDocument::fromJson(json)); };
        CHECK(problem(R"([{"filename":"/e/d.img","format":"raw","children":[{"name":"file","info":{"filename":"/e/d.img","format":"file"}}]}])").isEmpty());
        CHECK(problem(R"({"filename":"/e/d.qcow2","format":"qcow2","format-specific":{"type":"qcow2","data":{"compat":"1.1"}}})").isEmpty());
        CHECK(problem(R"([{"format":"qcow2","backing-filename":"/etc/shadow"},{"format":"raw"}])").contains("backing file"));
        CHECK(problem(R"([{"format":"qcow2"},{"format":"raw"}])").contains("chain of 2"));
        CHECK(problem(R"([{"format":"qcow2","full-backing-filename":"/etc/shadow"}])").contains("backing file"));
        CHECK(problem(R"([{"format":"qcow2","format-specific":{"type":"qcow2","data":{"data-file":"/etc/shadow"}}}])").contains("data file"));
        CHECK(problem(R"([{"format":"vmdk","format-specific":{"type":"vmdk","data":{"extents":[{"filename":"/etc/shadow"}]}}}])").contains("vmdk"));
        CHECK(problem(R"([{"format":"vhdx"}])").contains("vhdx"));
        CHECK(problem(R"([{"format":"qcow2","children":[{"name":"backing","info":{"format":"raw"}}]}])").contains("backing"));
        CHECK(problem(R"([{"format":"qcow2","children":[{"name":"file","info":{"format":"nbd"}}]}])").contains("nbd"));
        CHECK(problem("").contains("no description"));
    }

    // AND-4: an allowlist for QEMU's extra arguments
    {
        const auto noPath = [](const QString &v) { return v.startsWith('/') ? QString() : QString("not absolute"); };
        for (const QStringList &bad : QList<QStringList>{
                 {"-s"}, {"-gdb", "tcp::1234"}, {"-monitor", "tcp:0.0.0.0:4444,server"}, {"-qmp", "unix:/tmp/q,server"}, {"-chardev", "socket,id=c"},
                 {"-serial", "unix:/tmp/s"}, {"-parallel", "file:/tmp/p"}, {"-nic", "user"}, {"-net", "nic"}, {"-netdev", "user,id=n"},
                 {"-drive", "file=/etc/shadow"}, {"-hda", "/etc/shadow"}, {"-cdrom", "/x.iso"}, {"-D", "/tmp/log"}, {"-pidfile", "/tmp/p"},
                 {"-incoming", "tcp:0:4444"}, {"-loadvm", "s"}, {"-trace", "file=/tmp/t"}, {"-L", "/tmp"}, {"-readconfig", "/tmp/c"},
                 {"-plugin", "/tmp/x.so"}, {"-vnc", ":0"}, {"-vnc", "0.0.0.0:0"}, {"-vnc", "127.0.0.1:0,share=ignore,websocket=0.0.0.0:5700"},
                 {"-vnc", "127.0.0.1:0,to=5,reverse=on"}, {"-display", "vnc=:0"}, {"-device", "vfio-pci,host=01:00.0"},
                 {"-device", "usb-host,hostbus=1"}, {"-device", "virtio-net-pci,netdev=n0"}, {"-device", "loader,file=/etc/shadow"},
                 {"-object", "memory-backend-file,id=m,mem-path=/dev/shm/x"}, {"-machine", "q35,dumpdtb=/tmp/d"}, {"-bios", "relative.fd"},
                 {"-kernel"}, {"-fsdev", "local,path=/"}, {"-virtfs", "local,path=/"}, {"-name", "x"}, {"-runas", "root"}, {"--gdb", "tcp::1"},
                 {"-smbios", "file=/etc/shadow"}, {"-global", "isa-fdc.driveA=d0"}, {"-audiodev", "wav,id=a,path=/tmp/a.wav"}, {"positional"}})
            if (qemuExtraProblem(bad, noPath).isEmpty()) { std::printf("FAIL qemuExtraProblem accepts %s\n", qPrintable(bad.join(' '))); ++failures; }
        for (const QStringList &good : QList<QStringList>{
                 {"-append", "console=ttyS0 it's"}, {"-bios", "/usr/share/edk2/x64/OVMF.fd"}, {"-monitor", "stdio"}, {"-serial", "mon:stdio"},
                 {"-serial", "none"}, {"-vnc", "127.0.0.1:0,password-secret=vnc0"}, {"-vnc", "localhost:1"}, {"-display", "gtk"},
                 {"-object", "secret,id=vnc0,file=/run/vnc.pw"}, {"-object", "rng-builtin,id=r"}, {"-device", "virtio-rng-pci"},
                 {"-device", "e1000,romfile="}, {"-machine", "q35,smm=on"}, {"-smp", "2"}, {"-snapshot"}, {"-no-reboot"}, {"-S"},
                 {"-audiodev", "none,id=a"}, {"-rtc", "base=2026-01-01T00:00:00,clock=vm"}})
            if (!qemuExtraProblem(good, noPath).isEmpty()) { std::printf("FAIL qemuExtraProblem refuses %s: %s\n", qPrintable(good.join(' ')), qPrintable(qemuExtraProblem(good, noPath))); ++failures; }
        CHECK(qemuExtraProblem({"-gdb", "tcp::1"}, noPath).contains("gdb_port"));
        CHECK(qemuExtraProblem({"-kernel", "/x"}, [](const QString &) { return QString("is the case's evidence"); }).contains("evidence"));
        CHECK_EQ(qemuNetworkOf({"-m", "1", "-nic", "none"}), "none");
        CHECK_EQ(qemuNetworkOf({"-nic", "user,model=virtio-net-pci"}), "user");
        CHECK_EQ(qemuNetworkOf({"-m", "1"}), "user");   // QEMU's default NIC
        CHECK_EQ(qemuNetworkOf({"-nic", "none", "-netdev", "tap,id=t"}), "none+tap");
    }

    // components: what dumpsys package names, the user's settings, the manifest flags a query shows
    {
        const QString dump = "Activity Resolver Table:\n  Non-Data Actions:\n      android.intent.action.MAIN:\n        a1b2c3 com.example.app/.MainActivity filter d4\n"
                             "        a1b2c4 com.other.app/.Main filter d5\n\nService Resolver Table:\n  Non-Data Actions:\n      x:\n"
                             "        c3d4e5 com.example.app/com.example.app.SyncService filter f6\n\nRegistered ContentProviders:\n"
                             "  com.example.app/.DataProvider:\n    Provider{5a5a com.example.app/.DataProvider}\n\nPackages:\n"
                             "  Package [com.example.app] (1):\n    User 0: installed=true\n      disabledComponents:\n        com.example.app.DebugActivity\n"
                             "      enabledComponents:\n        com.example.app.SyncService\n    User 10: installed=true\n      disabledComponents:\n"
                             "        com.example.app.MainActivity\n";
        QMap<QString, QString> types;
        const QStringList comps = parsePackageComponents(dump, "com.example.app", &types);
        CHECK(comps == (QStringList{"com.example.app/.MainActivity", "com.example.app/com.example.app.SyncService", "com.example.app/.DataProvider"}));
        CHECK_EQ(types.value("com.example.app/.MainActivity"), "activity");
        CHECK_EQ(types.value("com.example.app/com.example.app.SyncService"), "service");
        CHECK_EQ(types.value("com.example.app/.DataProvider"), "provider");
        CHECK_EQ(fullComponent("com.example.app/.MainActivity"), "com.example.app/com.example.app.MainActivity");
        CHECK_EQ(fullComponent("com.example.app/org.lib.Thing"), "com.example.app/org.lib.Thing");
        const QMap<QString, bool> u0 = parseComponentSettings(dump, 0), u10 = parseComponentSettings(dump, 10);
        CHECK(u0.size() == 2 && !u0.value("com.example.app.DebugActivity", true) && u0.value("com.example.app.SyncService"));
        CHECK(u10.size() == 1 && u10.contains("com.example.app.MainActivity"));
        const ComponentInfo ci = parseResolveInfo("1 activities found:\n  Activity #0:\n    ActivityInfo:\n      name=com.example.app.Main\n"
                                                  "      enabled=true exported=false directBootAware=false\n      permission=com.example.P\n");
        CHECK(ci.found && ci.exported == 0 && ci.enabled == 1);
        CHECK_EQ(ci.permission, "com.example.P");
        CHECK(!parseResolveInfo("No activities found\n").found);
    }

    // system images and ini files
    {
        QTemporaryDir sdk;
        write(sdk.path() + "/system-images/android-34/google_apis/x86_64/source.properties", "Pkg.Revision=2\nSystemImage.TagDisplay=Google APIs\n");
        const QList<SystemImage> imgs = systemImages(sdk.path());
        CHECK(imgs.size() == 1);
        CHECK_EQ(imgs.value(0).id, "system-images;android-34;google_apis;x86_64");
        CHECK_EQ(imgs.value(0).description, "Google APIs");
        CHECK_EQ(systemImageDir(sdk.path(), "system-images;android-34;google_apis;x86_64"), sdk.path() + "/system-images/android-34/google_apis/x86_64");
        CHECK(systemImageDir(sdk.path(), "system-images;..;x;y").isEmpty());
        CHECK(systemImageDir(sdk.path(), "platforms;android-34").isEmpty());
        const auto ini = parseIni("a = b\n# c\nd=e=f\n");
        CHECK_EQ(ini.value("a"), "b");
        CHECK_EQ(ini.value("d"), "e=f");
        CHECK(!ini.contains("# c"));
    }
}

// --- methods against fake tools -----------------------------------------------------------------------------------

// What a fake tool was asked: one argv per call, in order
static QList<QStringList> callsOf(const QString &fake, const QString &tool) {
    QList<QStringList> out;
    for (const QByteArray &line : read(fake + "/" + tool + ".log").split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        QStringList argv;
        for (const QJsonValue &v : QJsonDocument::fromJson(line).array()) argv << v.toString();
        out << argv;
    }
    return out;
}

static bool called(const QString &fake, const QString &tool, const QString &needle) {
    for (const QStringList &c : callsOf(fake, tool))
        if (c.join(' ').contains(needle)) return true;
    return false;
}

static QJsonObject custodyEntry(Case &c, const QString &action, int last = 0) {
    QJsonObject found;
    for (const QJsonValue &v : c.custody(last))
        if (v.toObject()["action"].toString() == action) found = v.toObject();
    return found;
}

// The outcome the custody log gave the last call of a method
static QString outcomeOf(Case &c, const QString &method) { return custodyEntry(c, method, 3)["details"].toObject()["outcome"].toString(); }

// A refusal: the call throws with the reason, and custody records it as "refused", not as a failure
#define CHECK_REFUSED(c, method, params, needle) do { CHECK_THROWS(call(method, params, ctx), needle); CHECK_EQ(outcomeOf(c, method), "refused"); } while (0)

static void flows(const QString &fixtures) {
    QTemporaryDir tmp;
    const QString home = tmp.path() + "/home", fake = tmp.path() + "/fake", bin = tmp.path() + "/bin", sdk = tmp.path() + "/sdk";
    QDir().mkpath(home);
    QDir().mkpath(fake);
    // every path the core reads (forensics.json, ~/.android, the SDK) lives in the throw-away HOME
    TestEnv::setHome(home);
    // the emulator registry (Paths::stateDir) too: never the real one, even when the shell sets NEBULA_STATE_DIR
    qputenv("NEBULA_STATE_DIR", (tmp.path() + "/state").toLocal8Bit());
    qunsetenv("AINEBULA_STATE_DIR");
    qputenv("ANDROID_HOME", sdk.toLocal8Bit());
    for (const char *v : {"ANDROID_SDK_ROOT", "ANDROID_AVD_HOME", "ANDROID_USER_HOME", "ANDROID_SDK_HOME"}) qunsetenv(v);
    qputenv("NEBULA_SOCKET", "/nonexistent");
    // tools come from forensics.json alone: none of the machine's SDK folders, so a tool the test removes is missing
    TestEnv::noToolDirs();
    // the text typed into panes is checked as a POSIX shell gets it, whatever the developer's login shell is
    write(Paths::configDir() + "/settings.json", R"({"shell": "/bin/sh"})");
    const QString python = QStandardPaths::findExecutable("python3");   // the wrappers run with any PATH
    QJsonObject tools;
    for (const char *t : {"adb", "aapt2", "emulator", "avdmanager", "openssl", "qemu-img", "qemu-system-x86_64", "qemu-system-aarch64"}) {
        const QString path = bin + "/" + t;
        write(path, ("#!/bin/sh\nFAKE_DIR=" + shq(fake) + " exec " + shq(python) + " " + shq(fixtures + "/fake_tools.py") + " " + t + " \"$@\"\n").toUtf8());
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        tools[t] = path;
    }
    write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", tools}}).toJson());
    write(sdk + "/system-images/android-34/google_apis/x86_64/source.properties",
          "Pkg.Revision=7\nPkg.Desc=Google APIs Intel x86_64 Atom System Image\nAndroidVersion.ApiLevel=34\nSystemImage.TagDisplay=Google APIs\n");
    write(bin + "/source.properties", "Pkg.Revision=99.1.2\nPkg.Path=emulator\n");   // the emulator package's, next to its binary
    write(tmp.path() + "/source.properties", "Pkg.Revision=19.0\nPkg.Path=cmdline-tools;latest\n");   // the one above avdmanager's bin/
    write(home + "/.android/avd/Pixel_Test.ini", ("path=" + home + "/.android/avd/Pixel_Test.avd\ntarget=android-34\n").toUtf8());
    write(home + "/.android/avd/Pixel_Test.avd/config.ini",
          "abi.type = x86_64\nhw.device.name = pixel_6\nimage.sysdir.1 = system-images/android-34/google_apis/x86_64/\ntag.id = google_apis\n");
    CHECK_EQ(findTool("adb"), bin + "/adb");
    CHECK(toolVersion("adb").startsWith("Android Debug Bridge"));

    const QString dir = tmp.path() + "/case";
    auto c = Case::create(dir, {{"title", "Example app, mobile"}},
                          {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}}},
                           {"targets", QJsonObject{{"packages", QJsonArray{"com.example.app", "com.example.missing"}}}}},
                          "examiner");
    QList<QPair<QString, QJsonObject>> api;
    bool noWindow = false;   // nebula is not running: no pane can open
    Ctx ctx;
    ctx.actor = "mobile-dynamic";
    ctx.cwd = dir;
    ctx.api = [&](const QString &method, const QJsonObject &params) -> QJsonValue {
        if (noWindow) throw Error("nebula is not running");
        api << qMakePair(method, params);
        if (method == "pane.split" || method == "agent.launch") return QJsonObject{{"pane", 7}};
        return QJsonObject();
    };

    // devices in a case: in scope or not; a device outside the scope is listed but never queried
    {
        const QJsonObject r = call("android.devices", {}, ctx).toObject();
        CHECK(r["count"].toInt() == 4);
        QJsonObject emu, phone, unauth;
        for (const QJsonValue &v : r["devices"].toArray()) {
            const QJsonObject d = v.toObject();
            if (d["serial"] == "emulator-5554") emu = d;
            if (d["serial"] == "R58M12345") phone = d;
            if (d["serial"] == "0A1B2C3D") unauth = d;
        }
        CHECK(emu["in_scope"].toBool());
        CHECK(emu["emulator"].toBool());
        CHECK_EQ(emu["props"].toObject()["sdk"].toString(), "34");
        CHECK_EQ(emu["selinux"].toString(), "Enforcing");
        CHECK_EQ(emu["su"].toString(), "/system/xbin/su");
        CHECK(emu.contains("clock_offset_s"));
        CHECK(!phone["in_scope"].toBool());
        CHECK(!phone.contains("props"));
        // G1: the note says who decides, never the command that widens the scope
        CHECK(phone["note"].toString().contains("ask the lead"));
        CHECK(!phone["note"].toString().contains("case.scope") && !phone["note"].toString().contains("add_devices"));
        CHECK_EQ(unauth["state"].toString(), "unauthorized");
        CHECK(!called(fake, "adb", "R58M12345"));
    }

    // every active method checks its device and its app before adb runs, and custody records the refusal as one
    {
        const int before = int(callsOf(fake, "adb").size());
        CHECK_REFUSED(*c, "android.pull_apk", (QJsonObject{{"serial", "R58M12345"}, {"package", "com.example.app"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull_apk", (QJsonObject{{"serial", "emulator-5554"}, {"package", "com.other.app"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/data/com.other.app/databases"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/data/com.example.app/../com.other.app"}, {"as", "root"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/sdcard/Android/data/com.other.app/files"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/sdcard/android/DATA/com.other.app/files"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/../data/data/com.other.app"}, {"as", "root"}}), "out of scope");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/data/com.example.app/../../data"}, {"as", "root"}}), "every app");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/sdcard"}}), "every app");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/misc/keystore"}, {"as", "root"}}), "every app");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/system_ce/0/accounts_ce.db"}, {"as", "root"}}), "keys or accounts");
        CHECK_THROWS(call("android.pull", {{"serial", "emulator-5554"}, {"path", "/sdcard/Android/data/com.example.app"}, {"as", "run-as"}}, ctx), "run-as reads only");
        CHECK_REFUSED(*c, "android.logcat", (QJsonObject{{"serial", "emulator-5554"}, {"package", "com.other.app"}}), "out of scope");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "R58M12345"}, {"command", "id"}}), "out of scope");
        CHECK_REFUSED(*c, "android.packages", (QJsonObject{{"serial", "R58M12345"}}), "out of scope");
        CHECK_REFUSED(*c, "android.screenshot", (QJsonObject{{"serial", "R58M12345"}}), "out of scope");
        CHECK_REFUSED(*c, "android.install_ca", (QJsonObject{{"serial", "R58M12345"}}), "out of scope");
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "R58M12345"}, {"evidence", "E-0001"}}), "out of scope");
        // a path into another app's storage, a pattern over every app's folders, the keystore: refused before the
        // package list is even read
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 cat /data/data/com.notinstalled.app/x.db"}}), "out of scope");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 cat /data/data/*/databases/*.db"}}), "pattern over /data/data");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 ls /sdcard/Android/data/$P"}}), "pattern over");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 cat '/data/data/com.oth''er.app/f'"}}), "out of scope");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 sqlite3 /data/misc/keystore/persistent.sqlite .dump"}}), "keys or accounts");
        // package names are case-sensitive: com.Example.App is another app than com.example.app, which the scope holds,
        // wherever a step names it (a parameter, a path into its storage, a shell command), and refusals name it as given
        CHECK(c->packageInScope("com.example.app") && !c->packageInScope("com.Example.App"));
        CHECK_REFUSED(*c, "android.pull_apk", (QJsonObject{{"serial", "emulator-5554"}, {"package", "com.Example.App"}}), "com.Example.App is not among");
        CHECK_REFUSED(*c, "android.logcat", (QJsonObject{{"serial", "emulator-5554"}, {"package", "com.Example.App"}}), "com.Example.App is not among");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/data/com.Example.App/databases"}, {"as", "root"}}), "com.Example.App is not among");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/user/0/com.Example.App"}, {"as", "run-as"}}), "com.Example.App is not among");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/sdcard/Android/data/COM.EXAMPLE.APP/files"}}), "COM.EXAMPLE.APP is not among");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 cat /data/data/com.Example.App/shared_prefs/p.xml"}}), "com.Example.App is not among");
        // a name that is not a package name is a mistake in the call, said before any check of the scope
        CHECK_THROWS(call("android.pull_apk", {{"serial", "emulator-5554"}, {"package", "com.example.1x"}}, ctx), "not an Android package name");
        CHECK_THROWS(call("android.shell", {{"serial", "emulator-5554;id"}, {"command", "id"}}, ctx), "not a device serial");
        CHECK(callsOf(fake, "adb").size() == before);
        const QJsonObject last = c->custody(1)[0].toObject();
        CHECK_EQ(last["action"].toString(), "android.shell");
        CHECK_EQ(last["details"].toObject()["outcome"].toString(), "error");   // a malformed serial is a mistake, not a refusal
    }

    // pull_apk: the base and its split, then the package state, with the custody of each step
    QString base, split;
    {
        const QJsonObject r = call("android.pull_apk", {{"serial", "emulator-5554"}, {"package", "com.example.app"}}, ctx).toObject();
        base = r["base"].toString();
        const QJsonArray apks = r["apks"].toArray();
        CHECK(apks.size() == 2);
        split = apks[1].toObject()["id"].toString();
        CHECK_EQ(apks[1].toObject()["split"].toString(), "split_config.x86_64");
        const QJsonObject eb = c->evidenceItem(base), es = c->evidenceItem(split);
        CHECK_EQ(eb["method"].toString(), "adb pull");
        CHECK_EQ(eb["source"].toString(), "device emulator-5554:/data/app/~~QmFzZTY0==/com.example.app-cGtnMQ==/base.apk");
        CHECK(eb["acquired_from"].toString().startsWith("emulator-5554 sdk_gphone64_x86_64 google/sdk_gphone64_x86_64"));
        CHECK(eb["tool_version"].toString().startsWith("Android Debug Bridge"));
        CHECK_EQ(eb["package"].toString(), "com.example.app");
        CHECK_EQ(es["parent"].toString(), base);
        CHECK(es["description"].toString().contains("split_config.x86_64"));
        const QJsonObject ed = c->evidenceItem(r["dumpsys"].toString());
        CHECK_EQ(ed["method"].toString(), "adb shell dumpsys package");
        CHECK(read(c->evidenceFile(r["dumpsys"].toString())).contains("firstInstallTime=2026-12-01 10:00:01"));
        CHECK_EQ(r["package_state"].toObject()["version_code"].toString(), "42");
        CHECK(r["package_state"].toObject()["granted_permissions"].toInt() == 3);
        CHECK_EQ(r["package_state"].toObject()["device_timezone"].toString(), "America/Recife");
        // the device's local times, also in ISO 8601 with the zone's offset (Recife: UTC-3)
        CHECK_EQ(r["package_state"].toObject()["first_install_iso"].toString(), "2026-12-01T10:00:01-03:00");
        CHECK(r["package_state"].toObject()["last_update_iso"].toString().endsWith("-03:00"));
        CHECK(deviceTimeIso("2026-07-01 12:00:00", "Europe/Lisbon") == "2026-07-01T12:00:00+01:00");
        CHECK(deviceTimeIso("2026-07-01 12:00:00", "Not/AZone").isEmpty());
        CHECK(deviceTimeIso("yesterday", "UTC").isEmpty());
        CHECK(r["evidence"].toArray().size() == 3);
        int acquired = 0, runs = 0;
        for (const QJsonValue &v : c->custody(30)) {
            const QJsonObject e = v.toObject();
            if (e["action"] == "evidence.acquired" && e["details"].toObject()["method"].toString().startsWith("adb")) ++acquired;
            if (e["action"] == "tool.run" && e["details"].toObject()["tool"] == "adb") ++runs;
        }
        CHECK(acquired == 3);
        CHECK(runs >= 5);   // getprop, pm path, two pulls, dumpsys
        CHECK_EQ(custodyEntry(*c, "android.pull_apk", 1)["details"].toObject()["outcome"].toString(), "ok");
        CHECK(called(fake, "adb", "pull -a /data/app/~~QmFzZTY0==/com.example.app-cGtnMQ==/split_config.x86_64.apk"));
        CHECK_THROWS(call("android.pull_apk", {{"serial", "emulator-5554"}, {"package", "com.example.missing"}}, ctx), "is not installed on emulator-5554");
    }

    // pull: run-as relative to the app's data dir, tar evidence; root through su; the shell user's warnings kept
    {
        const QJsonObject r = call("android.pull", {{"serial", "emulator-5554"}, {"path", "/data/data/com.example.app/databases"}, {"as", "run-as"}}, ctx).toObject();
        const QStringList last = callsOf(fake, "adb").last();
        // AND-10: --user always, user 0 too; the path resolved on the device first, as the identity that reads it
        CHECK_EQ(last.join(' '), "-s emulator-5554 shell -T run-as --user 0 com.example.app tar -cf - databases");
        const QStringList resolveCall = callsOf(fake, "adb").value(callsOf(fake, "adb").size() - 2);
        CHECK(resolveCall.join(' ').startsWith("-s emulator-5554 shell run-as --user 0 com.example.app sh -c 'for p in /data/data/com.example.app/databases; do readlink -f"));
        CHECK(r["entries"].toInt() == 2);
        CHECK_EQ(r["package"].toString(), "com.example.app");
        const QJsonObject e = c->evidenceItem(r["evidence"].toString());
        CHECK(e["name"].toString().endsWith(".tar"));
        CHECK_EQ(e["device_path"].toString(), "/data/data/com.example.app/databases");
        CHECK(e["method"].toString().contains("tar"));
        CHECK(isTar(read(c->evidenceFile(r["evidence"].toString())).left(512)));

        call("android.pull", {{"serial", "emulator-5554"}, {"path", "/data/user/10/com.example.app/files"}, {"as", "run-as"}}, ctx);
        CHECK(callsOf(fake, "adb").last().join(' ').contains("run-as --user 10 com.example.app tar -cf - files"));

        const QJsonObject rr = call("android.pull", {{"serial", "emulator-5554"}, {"path", "/data/local/tmp"}, {"as", "root"}}, ctx).toObject();
        CHECK_EQ(callsOf(fake, "adb").last().join(' '), "-s emulator-5554 shell -T su 0 tar -cf - -C / data/local/tmp");
        CHECK(!rr.contains("warnings"));

        const QJsonObject rs = call("android.pull", {{"serial", "emulator-5554"}, {"path", "/sdcard/Download/my files"}}, ctx).toObject();
        // /sdcard is a link: the archive is of the folder it leads to, which is what the scope rules were applied to
        CHECK(callsOf(fake, "adb").last().join(' ').endsWith("-C / 'storage/emulated/0/Download/my files'"));
        CHECK_EQ(rs["resolved_path"].toString(), "/storage/emulated/0/Download/my files");
        CHECK_EQ(c->evidenceItem(rs["evidence"].toString())["resolved_path"].toString(), "/storage/emulated/0/Download/my files");
        CHECK(rs["warnings"].toString().contains("Permission denied"));
        CHECK(c->evidenceItem(rs["evidence"].toString())["warnings"].toString().contains("Permission denied"));

        // AND-1: names that reach files under another name are refused before anything runs; links are followed on the
        // device and the scope rules applied to where they lead
        const int before = int(callsOf(fake, "adb").size());
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/proc/self/root/data/data/com.other.app"}, {"as", "root"}}), "under another name");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/proc/1/root/data/misc/keystore"}, {"as", "root"}}), "under another name");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data_mirror"}, {"as", "root"}}), "under another name");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/system/packages.xml"}, {"as", "root"}}), "every app");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/user/4294967296/com.example.app"}, {"as", "root"}}), "user id outside");
        CHECK_THROWS(call("android.pull", {{"serial", "emulator-5554"}, {"path", "/data/user/4294967296/com.example.app"}, {"as", "run-as"}}, ctx), "user id outside");
        CHECK(callsOf(fake, "adb").size() == before);
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/local/tmp/other"}, {"as", "root"}}), "com.other.app is not among");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/local/tmp/keys"}, {"as", "root"}}), "keys or accounts");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/data/data/com.example.app/files/escape"}, {"as", "root"}}), "com.other.app is not among");
        // run-as cannot see past its app: the link does not resolve for it, and nothing is archived
        CHECK_THROWS(call("android.pull", {{"serial", "emulator-5554"}, {"path", "/data/data/com.example.app/files/escape"}, {"as", "run-as"}}, ctx), "could not resolve");
        CHECK_THROWS(call("android.pull", {{"serial", "emulator-5554"}, {"path", "/nonexistent/x"}}, ctx), "does not exist there");
        CHECK(!called(fake, "adb", "tar -cf - -C / data/data/com.other.app"));
        CHECK(!called(fake, "adb", "data/misc/keystore"));
    }

    // packages: in-scope apps first, the raw list kept
    {
        const QJsonObject r = call("android.packages", {{"serial", "emulator-5554"}}, ctx).toObject();
        CHECK(r["count"].toInt() == 2);
        CHECK(r["in_scope"].toInt() == 1);
        const QJsonObject first = r["packages"].toArray()[0].toObject();
        CHECK_EQ(first["package"].toString(), "com.example.app");
        CHECK(first["in_scope"].toBool());
        CHECK_EQ(first["version_code"].toString(), "42");
        CHECK(read(c->evidenceFile(r["evidence"].toString())).contains("com.other.app"));
        const QJsonObject all = call("android.packages", {{"serial", "emulator-5554"}, {"third_party", false}, {"filter", "SETTINGS"}, {"save", false}}, ctx).toObject();
        CHECK(all["count"].toInt() == 1);
        CHECK(!all.contains("evidence"));
    }

    // logcat: the whole log, one app's process, a live capture; credentials in the log are masked in the answer
    {
        const QJsonObject r = call("android.logcat", {{"serial", "emulator-5554"}}, ctx).toObject();
        CHECK(r["entries"].toInt() == 4);
        CHECK(r["levels"].toObject()["E"].toInt() == 1);
        CHECK(r["secrets"].toObject()["count"].toInt() == 1);
        CHECK(!QJsonDocument(r).toJson().contains("dozjgNryP4J3jVmNHl0w5N"));
        // a hit says which rule and where, with a keyed fingerprint to follow it: never the value's plain hash
        const QJsonObject hit = r["secrets"].toObject()["hits"].toArray()[0].toObject();
        CHECK_EQ(hit["rule"].toString(), "jwt");
        CHECK(hit["fingerprint"].toString().size() == 16);
        CHECK(!hit.contains("sha256"));
        CHECK(hit["line"].toInt() == 4);
        CHECK(read(c->evidenceFile(r["evidence"].toString())).contains("dozjgNryP4J3jVmNHl0w5N"));
        CHECK(called(fake, "adb", "logcat -v threadtime -v UTC -v year -d"));
        const QJsonObject rp = call("android.logcat", {{"serial", "emulator-5554"}, {"package", "com.example.app"}, {"buffers", "main,crash"}}, ctx).toObject();
        CHECK_EQ(rp["pid"].toString(), "4321");
        CHECK(callsOf(fake, "adb").last().contains("--pid=4321"));
        CHECK(callsOf(fake, "adb").last().join(' ').contains("-b main,crash"));
        CHECK_THROWS(call("android.logcat", {{"serial", "emulator-5554"}, {"buffers", "main;reboot"}}, ctx), "buffers");
        // a live capture ends when its time is up: a planned end, not a timeout
        const QJsonObject live = call("android.logcat", {{"serial", "emulator-5554"}, {"seconds", 1}}, ctx).toObject();
        CHECK(live["entries"].toInt() == 5);
        CHECK(c->evidenceItem(live["evidence"].toString())["method"].toString().contains("live"));
        const QJsonObject run = custodyEntry(*c, "tool.run", 8)["details"].toObject();
        CHECK(run["command"].toString().contains("logcat") && run["command"].toString().contains("-T 1"));
        CHECK(run["stopped_at_timeout"].toBool());
        CHECK(!run["timed_out"].toBool());
        CHECK(run["exit"].toInt() == 0);
        CHECK(run["stdout_bytes"].toInt() == live["bytes"].toInt());
    }

    // screenshot
    {
        const QJsonObject r = call("android.screenshot", {{"serial", "emulator-5554"}}, ctx).toObject();
        CHECK(r["width"].toInt() == 1080 && r["height"].toInt() == 2400);
        CHECK(c->evidenceItem(r["evidence"].toString())["name"].toString().endsWith(".png"));
    }

    // shell: output kept as evidence, credentials masked in the answer and in every record, other apps refused
    {
        const QJsonObject r = call("android.shell", {{"serial", "emulator-5554"}, {"command", "cat /data/local/tmp/config.txt"}}, ctx).toObject();
        CHECK(r["output"].toString().contains("user=lab"));
        CHECK(!r["output"].toString().contains("Zx9q81LmPq7RtYw3VbN0aSd4"));
        CHECK(!r["output"].toString().contains("hunter2"));   // a weak password after password= is masked too
        CHECK(r["secrets_masked"].toInt() == 2);   // every value masked: the api_key the secret rules find and the password
        CHECK(read(c->evidenceFile(r["evidence"].toString())).contains("Zx9q81LmPq7RtYw3VbN0aSd4"));
        CHECK(c->evidenceItem(r["evidence"].toString())["command"].toString().endsWith("/adb -s emulator-5554 shell 'cat /data/local/tmp/config.txt'"));
        // the app's own folders are fine
        call("android.shell", {{"serial", "emulator-5554"}, {"command", "ls /data/data/com.example.app/files/ /sdcard/Download/*"}, {"save", false}}, ctx);
        // other installed apps, system apps among them, also when quoting hides the name from a plain search
        for (const char *cmd : {"run-as com.other.app ls", "run-as com.oth''er.app ls", "am start -n com.android.settings/.Settings", "run-as com.other\\.app ls"}) {
            CHECK_THROWS(call("android.shell", {{"serial", "emulator-5554"}, {"command", cmd}}, ctx), "outside the case's scope");
            CHECK_EQ(outcomeOf(*c, "android.shell"), "refused");
        }
        CHECK(!called(fake, "adb", "run-as com.oth"));
        CHECK(!called(fake, "adb", "am start"));
        const QJsonObject ns = call("android.shell", {{"serial", "emulator-5554"}, {"command", "echo hi"}, {"save", false}}, ctx).toObject();
        CHECK_EQ(ns["output"].toString(), "hi\n");
        CHECK(!ns.contains("evidence"));

        // a command that carries credentials (curl -u, an Authorization header, a cookie, a token in the URL): they reach
        // the device, and nothing nebula keeps or answers holds them: not the answer, the custody log, the records or any
        // other file of the case
        const QString password = "pw-Lm0x77Qa", bearer = "Zq81mLx0pPq7RtYw3VbNe4", cookie = "Ck4Vz81QmPw0", token = "Tk7Qm2Xc9Lp4Rz8Wb1Nd";
        const QString basic = QString::fromLatin1(QByteArray("lab:" + password.toUtf8()).toBase64());
        const QStringList secrets{"lab:" + password, password, bearer, cookie, token, basic};
        const QString request = "-u lab:" + password + " -H 'Authorization: Bearer " + bearer + "' --cookie sid=" + cookie +
                                " 'https://api.example.com/v1/me?access_token=" + token + "'";
        const QJsonObject quiet = call("android.shell", {{"serial", "emulator-5554"}, {"command", "curl -s " + request}}, ctx).toObject();
        CHECK(called(fake, "adb", "shell curl -s " + request));
        CHECK_EQ(quiet["output"].toString(), "{\"id\": 7, \"name\": \"lab\"}\n");
        CHECK(!quiet.contains("secrets_masked"));
        CHECK(filesHolding(dir, secrets).isEmpty());
        // the command as the record keeps it: the values masked, the rest legible
        const QString recorded = c->evidenceItem(quiet["evidence"].toString())["command"].toString();
        const QString shownCommand = recorded.section(" shell ", 1).mid(1).chopped(1).replace("'\\''", "'");   // unquoted
        CHECK(shownCommand.startsWith("curl -s -u la…(15 chars, fp "));
        CHECK(shownCommand.contains(" -H 'Authorization: Bearer Zq81…(22 chars, fp ") && shownCommand.contains(" --cookie si…(16 chars, fp ") &&
              shownCommand.contains("'https://api.example.com/v1/me?access_token=Tk7Q…(20 chars, fp "));
        // and the call's own custody entry, the same way
        CHECK_EQ(custodyEntry(*c, "android.shell", 1)["details"].toObject()["params"].toObject()["command"].toString(), shownCommand);
        // curl -v: the device prints the request back on stderr, headers and all
        const QJsonObject verbose = call("android.shell", {{"serial", "emulator-5554"}, {"command", "curl -v " + request}}, ctx).toObject();
        CHECK(verbose["stderr"].toString().contains("> Authorization: Bearer Zq81…(22 chars, fp "));
        CHECK(verbose["stderr"].toString().contains("> Host: api.example.com"));
        CHECK(verbose["secrets_masked"].toInt() == 4);   // the token in the URL, the Basic and Bearer values, the cookie
        // the same body as before: one original, this acquisition added to its record, with the stderr as shown
        CHECK(verbose["evidence"] == quiet["evidence"]);
        CHECK_EQ(c->evidenceItem(verbose["evidence"].toString())["acquisitions"].toArray().last().toObject()["stderr"].toString(),
                 verbose["stderr"].toString());
        CHECK(filesHolding(dir, secrets).isEmpty());
        // the device echoes the command on stdout: the evidence keeps the output as the device gave it, and is the only
        // file that holds them
        const QJsonObject echoed = call("android.shell", {{"serial", "emulator-5554"}, {"command", "echo curl " + request}}, ctx).toObject();
        CHECK(echoed["output"].toString().startsWith("curl -u la…(15 chars, fp "));
        CHECK(echoed["secrets_masked"].toInt() == 4);   // curl's -u value, the Bearer value, the cookie, the token
        CHECK(filesHolding(dir, secrets) == QStringList{QDir(dir).relativeFilePath(c->evidenceFile(echoed["evidence"].toString()))});
        for (const QJsonObject &answer : {quiet, verbose, echoed}) {
            const QByteArray json = QJsonDocument(answer).toJson();
            for (const QString &secret : secrets)
                if (json.contains(secret.toUtf8())) { std::printf("FAIL %s:%d  an answer holds %s\n", __FILE__, __LINE__, qPrintable(secret)); ++failures; }
        }
        const QByteArray custody = read(dir + "/custody.log");
        for (const QString &secret : secrets) CHECK(!custody.contains(secret.toUtf8()));
        // the evidence says what produced it: the command, masked as the records have it
        CHECK(c->evidenceItem(quiet["evidence"].toString())["description"].toString().startsWith("output of `curl -s -u la…(15 chars, fp "));
        CHECK(filesHolding(dir, secrets) == QStringList{QDir(dir).relativeFilePath(c->evidenceFile(echoed["evidence"].toString()))});
    }

    // AND-5: the output streams to a file: the evidence holds all of it, the answer the first 64 KB, masked, and says so
    {
        const QJsonObject big = call("android.shell", {{"serial", "emulator-5554"}, {"command", "cat /data/local/tmp/big.txt"}}, ctx).toObject();
        const QByteArray whole = read(c->evidenceFile(big["evidence"].toString()));
        CHECK(whole.size() == 100000);
        CHECK(big["bytes"].toInt() == 100000);
        CHECK(big["output"].toString().toUtf8().size() <= 64 * 1024);
        CHECK(big["truncated"].toString().contains("evidence " + big["evidence"].toString() + " holds all of it"));
        CHECK(whole.contains("password=Pq9mZx7Lw2Rt"));
        CHECK(!QJsonDocument(big).toJson().contains("Pq9mZx7Lw2Rt"));
        CHECK(c->evidenceItem(big["evidence"].toString())["description"].toString().startsWith("output of `cat /data/local/tmp/big.txt` on emulator-5554"));
    }

    // what a shell command runs, and where its paths lead on the device (AND-1, AND-8 and the lab's rules)
    {
        const int before = int(callsOf(fake, "adb").size());
        struct Refusal {
            const char *command, *needle;
        };
        for (const Refusal &t : std::initializer_list<Refusal>{
                 {"su 0 cat /proc/1/root/data/misc/keystore/x", "under another name"},
                 {"su 0 cat /proc/self/root/data/data/com.other.app/databases/a.db", "under another name"},
                 {"su 0 ls /data_mirror/data_ce/null/0", "under another name"},
                 {"su 0 ls /proc/*/root", "pattern under /proc"},
                 {"su 0 cat /data/system/packages.xml", "every app"},
                 {"ls /data/data", "every app"},
                 {"su 0 ls /data/system_ce/0/snapshots", "every app"},
                 {"cat {/data/data/com.other.app/f,/dev/null}", "com.other.app is not among"},
                 {"logcat -d", "android.logcat"},
                 {"pm list packages -f", "android.packages"},
                 {"dumpsys package", "without an in-scope package"},
                 {"dumpsys", "dumpsys with no service"},
                 {"am broadcast -a android.intent.action.BOOT_COMPLETED", "implicit intent"},
                 {"content query --uri $U", "content:// URI written out"}}) {
            CHECK_THROWS(call("android.shell", {{"serial", "emulator-5554"}, {"command", t.command}}, ctx), t.needle);
            CHECK_EQ(outcomeOf(*c, "android.shell"), "refused");
            CHECK(!c->custody(2).isEmpty() && !QJsonDocument(c->custody(1)).toJson().contains("case.scope add_"));
        }
        // refused from the text alone: nothing ran on the device
        CHECK(callsOf(fake, "adb").size() == before);
        // a link that leads into another app's storage or the keystore: resolved on the device as the command's identity
        // (su 0 here), and refused before the command runs
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 ls /data/local/tmp/other"}}), "com.other.app is not among");
        CHECK(called(fake, "adb", "shell su 0 sh -c 'for p in /data/local/tmp/other; do readlink -f"));
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "su 0 cat /data/local/tmp/keys/1000_USRPKEY_x"}}), "keys or accounts");
        CHECK(!called(fake, "adb", "shell su 0 ls /data/local/tmp/other"));
        // a content URI reaches the app whose provider registered its authority
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "content query --uri content://sms/inbox"}}), "provider of com.android.providers.telephony");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "content query --uri content://com.other.app.files/x"}}), "provider of com.other.app");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "content query --uri content://nobody.here/x"}}), "no content provider");
        CHECK(!called(fake, "adb", "shell content query"));
        const QJsonObject own = call("android.shell", {{"serial", "emulator-5554"}, {"command", "content query --uri content://com.example.app.provider/items"}, {"save", false}}, ctx).toObject();
        CHECK(own["output"].toString().startsWith("ran: content query"));
        // an explicit broadcast to the app itself is fine; its package's own dump too
        call("android.shell", {{"serial", "emulator-5554"}, {"command", "am broadcast -n com.example.app/.PingReceiver -a com.example.app.PING"}, {"save", false}}, ctx);
        CHECK(called(fake, "adb", "shell am broadcast -n com.example.app/.PingReceiver"));
        call("android.shell", {{"serial", "emulator-5554"}, {"command", "dumpsys package com.example.app"}, {"save", false}}, ctx);
        // /sdcard is a link to /storage/emulated/0: fine, and checked where it leads
        call("android.shell", {{"serial", "emulator-5554"}, {"command", "ls /sdcard/Download"}, {"save", false}}, ctx);
        CHECK(called(fake, "adb", "for p in /sdcard/Download; do readlink -f"));
    }

    // android.components: the state of the app's components, read without starting any
    {
        const int adbBeforeComponents = int(callsOf(fake, "adb").size());
        const QJsonObject r = call("android.components", {{"serial", "emulator-5554"}, {"package", "com.example.app"}}, ctx).toObject();
        QMap<QString, QJsonObject> by;
        for (const QJsonValue &v : r["components"].toArray()) by[v.toObject()["component"].toString()] = v.toObject();
        const QJsonObject main = by.value("com.example.app/com.example.app.MainActivity");
        CHECK_EQ(main["type"].toString(), "activity");
        CHECK(main["exported"].toBool() && main["enabled"].toBool());
        const QJsonObject ping = by.value("com.example.app/com.example.app.PingReceiver");
        CHECK_EQ(ping["type"].toString(), "receiver");
        CHECK_EQ(ping["permission"].toString(), "com.example.app.permission.PING");
        // the user's setting decides over the manifest: SyncService is enabled though its manifest says not, DebugActivity
        // the other way round
        const QJsonObject sync = by.value("com.example.app/com.example.app.SyncService");
        CHECK(!sync["manifest_enabled"].toBool() && sync["enabled"].toBool());
        CHECK_EQ(sync["user_setting"].toString(), "enabled");
        const QJsonObject debug = by.value("com.example.app/com.example.app.DebugActivity");
        CHECK(!debug["exported"].toBool() && !debug["enabled"].toBool());
        const QJsonObject prov = by.value("com.example.app/com.example.app.DataProvider");
        CHECK_EQ(prov["type"].toString(), "provider");
        CHECK(prov["authorities"].toArray().contains("com.example.app.provider"));
        CHECK(r["count"].toInt() == 5);
        // nothing was started: only dumpsys and the package manager's queries ran
        for (const QStringList &call : callsOf(fake, "adb").mid(adbBeforeComponents))
            CHECK(call.join(' ').contains("shell dumpsys package") || call.join(' ').contains("shell cmd package query-") || call.join(' ').contains("getprop"));
        CHECK(called(fake, "adb", "shell cmd package query-receivers --user 0 --query-flags 0x000c0200 -n com.example.app/com.example.app.PingReceiver"));
        const QByteArray kept = read(c->evidenceFile(r["evidence"].toString()));
        CHECK(kept.contains("$ dumpsys package com.example.app") && kept.contains("$ cmd package query-activities"));
        // one component, named short; another app's is refused; an older package manager without --query-flags
        qputenv("FAKE_NO_QUERY_FLAGS", "1");
        const QJsonObject one = call("android.components", {{"serial", "emulator-5554"}, {"package", "com.example.app"}, {"components", QJsonArray{".MainActivity"}}}, ctx).toObject();
        qunsetenv("FAKE_NO_QUERY_FLAGS");
        CHECK(one["count"].toInt() == 1 && one["components"].toArray()[0].toObject()["exported"].toBool());
        CHECK(one["note"].toString().contains("--query-flags"));
        CHECK_REFUSED(*c, "android.components", (QJsonObject{{"serial", "emulator-5554"}, {"package", "com.example.app"}, {"components", QJsonArray{"com.other.app/.Main"}}}), "another app");
        CHECK_REFUSED(*c, "android.components", (QJsonObject{{"serial", "emulator-5554"}, {"package", "com.other.app"}}), "com.other.app is not among");
    }

    // com.Example.App installed beside com.example.app: another app, outside the scope, whose name differs only in
    // letter case. Named, it is refused. Shared storage does not tell the two apart, so while it is installed the
    // authorized app's folder there is its folder too, and refused; its private storage (case-sensitive) is not.
    {
        const QJsonObject alone = call("android.pull", {{"serial", "emulator-5554"}, {"path", "/sdcard/Android/data/com.example.app/files"}}, ctx).toObject();
        CHECK_EQ(alone["package"].toString(), "com.example.app");
        write(fake + "/installed", "com.Example.App\n");
        const int calls = int(callsOf(fake, "adb").size());
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "run-as com.Example.App ls"}}),
                      "names apps outside the case's scope (com.Example.App)");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "ls /sdcard/Android/data/com.example.app/files"}}),
                      "also the folder of com.Example.App");
        CHECK_REFUSED(*c, "android.shell", (QJsonObject{{"serial", "emulator-5554"}, {"command", "cat /storage/emulated/0/android/data/com.example.app/files/*.json"}}),
                      "also the folder of com.Example.App");
        CHECK_REFUSED(*c, "android.pull", (QJsonObject{{"serial", "emulator-5554"}, {"path", "/sdcard/Android/data/com.example.app/files"}}),
                      "also the folder of com.Example.App");
        // the package lists were read, nothing else ran on the device
        const QList<QStringList> after = callsOf(fake, "adb");
        CHECK(after.size() == calls + 4);
        for (int i = calls; i < after.size(); ++i) CHECK_EQ(after[i].mid(2).join(' '), "shell pm list packages");
        const QJsonObject own = call("android.shell", {{"serial", "emulator-5554"}, {"command", "ls /data/data/com.example.app/files"}, {"save", false}}, ctx).toObject();
        CHECK(own["output"].toString().contains("/data/data/com.example.app/files"));
        // its APK is refused at install
        write(tmp.path() + "/mixed.apk", "PK\x03\x04 apk of com.Example.App");
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", tmp.path() + "/mixed.apk"}}), "com.Example.App is not among");
        CHECK(!called(fake, "adb", "mixed.apk"));
        // once the authorization covers both, the folder is reachable again
        c->patchScope({{"add_packages", "com.Example.App"}}, "examiner");
        const QJsonObject both = call("android.pull", {{"serial", "emulator-5554"}, {"path", "/sdcard/Android/data/com.example.app/files"}}, ctx).toObject();
        CHECK(both.contains("evidence"));
        c->patchScope({{"remove_packages", "com.Example.App"}}, "examiner");
        CHECK(!c->packageInScope("com.Example.App"));
        TestEnv::unlink(fake + "/installed");
    }

    // install: the package read from the APK decides; an app outside the scope never reaches adb install
    {
        const QJsonObject r = call("android.install", {{"serial", "emulator-5554"}, {"evidence", QJsonArray{base, split}}}, ctx).toObject();
        CHECK_EQ(r["package"].toString(), "com.example.app");
        CHECK_EQ(r["version_code"].toString(), "42");
        // the install, then pm path to confirm it
        const QStringList last = callsOf(fake, "adb").value(callsOf(fake, "adb").size() - 2);
        CHECK(last.mid(0, 6) == (QStringList{"-s", "emulator-5554", "install-multiple", "-r", "-t", c->evidenceFile(base)}));
        CHECK_EQ(callsOf(fake, "adb").last().join(' '), "-s emulator-5554 shell pm path com.example.app");
        write(tmp.path() + "/other.apk", "PK\x03\x04 apk of com.other.app");
        const int installs = int(callsOf(fake, "adb").size());
        // a relative file is the caller's: ctx.cwd is the case folder, the APK sits next to it
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", "../other.apk"}}), "out of scope");
        CHECK(callsOf(fake, "adb").size() == installs);
        CHECK(called(fake, "aapt2", "dump badging"));
        CHECK(called(fake, "aapt2", "dump packagename"));
        CHECK(r["confirmed"].toBool());
        // AND-2: a versionName that plants another name= does not change the package; badging and manifest must agree
        write(tmp.path() + "/evil.apk", "PK\x03\x04 evil-version apk of com.other.app");
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", tmp.path() + "/evil.apk"}}), "com.other.app is not among");
        write(tmp.path() + "/mismatch.apk", "PK\x03\x04 mismatch-manifest apk");
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", tmp.path() + "/mismatch.apk"}}), "two package names");
        CHECK(callsOf(fake, "adb").size() == installs);

        // without a tool that reads the package name, the scope cannot be checked: refused, never installed
        const QByteArray config = read(Paths::configDir() + "/forensics.json");
        QJsonObject fewer = tools;
        fewer.remove("aapt2");
        write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", fewer}}).toJson());
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", (tmp.path() + "/nothing").toLocal8Bit());   // nor one installed on this machine
        CHECK(findTool("aapt2").isEmpty() && findTool("apkanalyzer").isEmpty());
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", base}}), "cannot read the package name");
        // a pinned tool that is broken says so
        fewer["aapt2"] = tmp.path() + "/gone/aapt2";
        write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", fewer}}).toJson());
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", base}}), "which does not exist");
        // and so does one that is there but cannot run (a wrapper whose jar is gone)
        write(bin + "/aapt2-broken", "#!/bin/sh\necho 'Error: Unable to access jarfile /opt/build-tools/lib/aapt2.jar' >&2\nexit 1\n");
        QFile::setPermissions(bin + "/aapt2-broken", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        fewer["aapt2"] = bin + "/aapt2-broken";
        write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", fewer}}).toJson());
        CHECK(probeTool("aapt2").broken);
        CHECK_REFUSED(*c, "android.install", (QJsonObject{{"serial", "emulator-5554"}, {"evidence", base}}), "aapt2-broken cannot run: its version query (version) exited with code 1: Error: Unable to access jarfile");
        qputenv("PATH", path);
        write(Paths::configDir() + "/forensics.json", config);
        CHECK(callsOf(fake, "adb").size() == installs);
    }

    // install_ca: the user store; never a key; the system store only where it applies
    {
        write(tmp.path() + "/ca.pem", "-----BEGIN CERTIFICATE-----\nMIIBszCCAVmgAwIBAgIUQ\n-----END CERTIFICATE-----\n");
        write(tmp.path() + "/ca-with-key.pem", "-----BEGIN PRIVATE KEY-----\nMIIEv\n-----END PRIVATE KEY-----\n-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n");
        const QJsonObject u = call("android.install_ca", {{"serial", "emulator-5554"}, {"cert", tmp.path() + "/ca.pem"}}, ctx).toObject();
        CHECK_EQ(u["store"].toString(), "user");
        CHECK_EQ(u["pushed"].toString(), "/sdcard/Download/ca.crt");
        CHECK(!u["steps"].toArray().isEmpty());
        CHECK(u["cert_sha256"].toString().size() == 64);
        CHECK_THROWS(call("android.install_ca", {{"serial", "emulator-5554"}, {"cert", tmp.path() + "/ca-with-key.pem"}}, ctx), "private key");
        CHECK_THROWS(call("android.install_ca", {{"serial", "emulator-5554"}, {"cert", tmp.path() + "/ca.pem"}, {"system", true}}, ctx), "conscrypt APEX");
        CHECK(!called(fake, "adb", "emulator-5554 root"));
        const QJsonObject s = call("android.install_ca", {{"serial", "emulator-5556"}, {"cert", tmp.path() + "/ca.pem"}, {"system", true}}, ctx).toObject();
        CHECK_EQ(s["store"].toString(), "system");
        CHECK_EQ(s["path"].toString(), "/system/etc/security/cacerts/9a5ba575.0");
        CHECK(called(fake, "adb", "emulator-5556 root"));
        CHECK(called(fake, "adb", "emulator-5556 remount"));
        CHECK(called(fake, "adb", "emulator-5556 shell chmod 644 /system/etc/security/cacerts/9a5ba575.0"));
        CHECK(custodyEntry(*c, "android.install_ca", 3)["details"].toObject()["result"].toObject()["cert_sha256"].toString().size() == 64);
    }

    // the emulator: what is installed, a new AVD, a boot in a pane with a capture, and the capture acquired at the end
    {
        Ctx none;
        none.cwd = tmp.path();
        const QJsonObject l = call("emulator.list", {}, none).toObject();
        CHECK_EQ(l["images"].toArray()[0].toObject()["id"].toString(), "system-images;android-34;google_apis;x86_64");
        CHECK_EQ(l["avds"].toArray()[0].toObject()["name"].toString(), "Pixel_Test");
        CHECK_EQ(l["avds"].toArray()[0].toObject()["image"].toString(), "system-images;android-34;google_apis;x86_64");
        bool sawRunning = false;
        for (const QJsonValue &v : l["running"].toArray())
            if (v.toObject()["serial"] == "emulator-5554" && v.toObject()["avd"] == "Pixel_Test") sawRunning = true;
        CHECK(sawRunning);
        CHECK(l["kvm"].toObject().contains("present"));

        CHECK_THROWS(call("emulator.create", {{"name", "New"}, {"image", "system-images;android-35;google_apis;x86_64"}}, ctx),
                     "sdkmanager \"system-images;android-35;google_apis;x86_64\"");
        CHECK_THROWS(call("emulator.create", {{"name", "../evil"}, {"image", "system-images;android-34;google_apis;x86_64"}}, ctx), "not a valid AVD name");
        CHECK(callsOf(fake, "avdmanager").isEmpty());
        const QJsonObject made = call("emulator.create", {{"name", "Lab_34"}, {"image", "system-images;android-34;google_apis;x86_64"}}, ctx).toObject();
        CHECK_EQ(made["avd"].toString(), "Lab_34");
        // avdmanager has no version option: its command-line tools package says it (cmdline-tools/<v>/source.properties)
        CHECK_EQ(made["avdmanager_revision"].toString(), "19.0");
        CHECK_EQ(made["image_revision"].toString(), "7");
        CHECK(called(fake, "avdmanager", "create avd -n Lab_34 -k system-images;android-34;google_apis;x86_64 -d pixel_6 stdin:no"));
        CHECK_THROWS(call("emulator.create", {{"name", "Lab_34"}, {"image", "system-images;android-34;google_apis;x86_64"}}, ctx), "exists");

        CHECK_THROWS(call("emulator.start", {{"avd", "Nope"}}, ctx), "no AVD named Nope");
        // the emulator's proxy carries all of its traffic: this machine or the scope, nothing else, and refused
        // before any folder or pane exists; the network mode and the proxy go together
        const int derivedBefore = int(c->derived().size());
        CHECK_REFUSED(*c, "emulator.start", (QJsonObject{{"avd", "Pixel_Test"}, {"proxy", "proxy.attacker.example:8080"}, {"tcpdump", true}}), "neither this machine nor a host in the case's scope");
        CHECK(!QJsonDocument(c->custody(1)).toJson().contains("add_hosts"));   // G1
        CHECK_REFUSED(*c, "emulator.start", (QJsonObject{{"avd", "Pixel_Test"}, {"proxy", "2130706433:8080"}}), "neither this machine");
        CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}, {"proxy", "lab:secret@127.0.0.1:8080"}}, ctx), "proxy must be host:port");
        CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}, {"network", "proxy"}}, ctx), "needs proxy=");
        CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}, {"network", "none"}, {"proxy", "127.0.0.1:8080"}}, ctx), "goes with network=proxy");
        CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}, {"network", "bridge"}}, ctx), "network must be");
        CHECK(c->derived().size() == derivedBefore);
        CHECK(api.isEmpty());
        // no window: a windowed start fails, its folder is discarded (recorded, its id not given out again), nothing is tracked
        noWindow = true;
        CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}, {"tcpdump", true}}, ctx), "nebula is not running");
        noWindow = false;
        const QJsonObject discarded = custodyEntry(*c, "derived.discarded", 3)["details"].toObject();
        CHECK(discarded["id"].toString().startsWith("D-"));
        CHECK(c->derived().size() == derivedBefore);
        CHECK(c->state()["emulators"].toObject().isEmpty());
        CHECK(!QFileInfo::exists(home + "/.local/state/nebula/emulators/emulator-5558.json"));
        api.clear();
        ctx.callerPane = 3;
        const auto boot = [&](const QString &serial) {   // the emulator in the pane comes up: adb lists it
            write(fake + "/started", read(fake + "/started") + (serial + " Pixel_Test\n").toUtf8());
            TestEnv::unlink(fake + "/killed");
        };
        const QString registry = tmp.path() + "/state/emulators/";
        const QByteArray header = QByteArray::fromHex("d4c3b2a1020004000000000000000000ffff000001000000");
        const QByteArray packet = QByteArray::fromHex("01000000000000003c0000003c000000") + QByteArray(60, 'p');

        // a windowed start, proxied and capturing: the lab record, the network flags, the pane's environment
        const QJsonObject s = call("emulator.start", {{"avd", "Pixel_Test"}, {"tcpdump", true}, {"gdb_port", 1234}, {"proxy", "127.0.0.1:8080"}}, ctx).toObject();
        CHECK(s["pane"].toInt() == 7);
        CHECK_EQ(s["serial"].toString(), "emulator-5558");   // 5554 and 5556 are taken
        CHECK_EQ(s["network"].toString(), "proxy");
        CHECK_EQ(s["network_flags"].toString(), "-feature -WiFiPacketStream");
        CHECK_EQ(s["avd_config_sha256"].toString(), sha256Hex(read(home + "/.android/avd/Pixel_Test.avd/config.ini")));
        CHECK_EQ(s["image_id"].toString(), "system-images;android-34;google_apis;x86_64");
        CHECK_EQ(s["image_revision"].toString(), "7");
        CHECK_EQ(s["emulator_revision"].toString(), "99.1.2");
        CHECK(s["pcap"].toObject()["id"].toString() != discarded["id"].toString());
        CHECK_EQ(s["pcap"].toObject()["id"].toString(), s["session"].toString());
        CHECK(s["command"].toString().startsWith(bin + "/emulator -avd Pixel_Test -port 5558 "));
        // the custody record of the call keeps the lab record
        const QJsonObject recorded = custodyEntry(*c, "emulator.start", 3)["details"].toObject()["result"].toObject();
        CHECK_EQ(recorded["avd_config_sha256"].toString(), s["avd_config_sha256"].toString());
        CHECK_EQ(recorded["image_revision"].toString(), "7");
        CHECK_EQ(recorded["network"].toString(), "proxy");
        CHECK(api.size() == 2);
        if (api.size() == 2) {
            CHECK_EQ(api[0].first, "pane.split");
            CHECK(api[0].second["pane"].toInt() == 3);
            CHECK_EQ(api[1].first, "pane.send_text");
            const QString text = api[1].second["text"].toString();
            CHECK(text.contains(bin + "/emulator -avd Pixel_Test -port 5558 -no-snapshot-load -http-proxy http://127.0.0.1:8080 -tcpdump "));
            CHECK(text.contains("/capture.pcap -feature -WiFiPacketStream -no-metrics -crash-report-mode disabled -qemu -gdb tcp:127.0.0.1:1234"));
            CHECK(text.contains("https_proxy=http://127.0.0.1:9") && text.contains("http_proxy=http://127.0.0.1:8080"));
        }
        const QString sessionId = s["session"].toString();
        const QJsonObject st = c->state()["emulators"].toObject()["emulator-5558"].toObject();
        CHECK_EQ(st["avd"].toString(), "Pixel_Test");
        CHECK(st["pane"].toInt() == 7);
        CHECK_EQ(st["session_id"].toString(), sessionId);
        CHECK_EQ(c->derivedItem(sessionId)["status"].toString(), "open");
        const QJsonObject rec = QJsonDocument::fromJson(read(c->derivedDir(sessionId) + "/emulator.json")).object();
        CHECK_EQ(rec["avd_config_sha256"].toString(), s["avd_config_sha256"].toString());
        CHECK_EQ(rec["image_description"].toString(), "Google APIs Intel x86_64 Atom System Image");
        CHECK(rec["network_notes"].toArray()[0].toString().contains("DNS"));
        CHECK(custodyEntry(*c, "pane.opened", 3)["details"].toObject()["pane"].toInt() == 7);
        // nebula's record of who started it, machine-wide
        CHECK_EQ(QJsonDocument::fromJson(read(registry + "emulator-5558.json")).object()["case_dir"].toString(), QFileInfo(dir).canonicalFilePath());
        // a second emulator takes the next port while the first one boots (adb does not list it yet)
        const QJsonObject s2 = call("emulator.start", {{"avd", "Pixel_Test"}}, ctx).toObject();
        CHECK_EQ(s2["serial"].toString(), "emulator-5560");
        CHECK_EQ(s2["network"].toString(), "none");   // the default: no guest network
        CHECK_EQ(s2["network_flags"].toString(), "-feature -WiFiPacketStream -network-user-mode-options restrict=on -wifi-user-mode-options restrict=on");
        CHECK(!api.last().second["text"].toString().contains("http_proxy=http"));

        // the emulator booted and captured, then stops: acquired once it left adb's list and its capture held still
        boot("emulator-5558");
        write(c->derivedDir(sessionId) + "/capture.pcap", header + packet + packet);
        const QJsonObject stop = call("emulator.stop", {{"serial", "emulator-5558"}}, ctx).toObject();
        CHECK(stop["stopped"].toBool() && stop["killed"].toBool());
        CHECK_EQ(stop["avd"].toString(), "Pixel_Test");
        CHECK(stop["pcap_packets"].toInt() == 2);
        const QJsonObject pe = c->evidenceItem(stop["pcap_evidence"].toString());
        CHECK_EQ(pe["method"].toString(), "emulator -tcpdump");
        CHECK(pe["acquired_from"].toString().contains("Pixel_Test"));
        CHECK(pe["description"].toString().contains("2 packets"));
        CHECK_EQ(c->derivedItem(sessionId)["status"].toString(), "sealed");
        CHECK(!c->state()["emulators"].toObject().contains("emulator-5558"));
        CHECK(!QFileInfo::exists(registry + "emulator-5558.json"));
        CHECK(called(fake, "adb", "-s emulator-5558 emu kill"));
        boot("emulator-5560");
        const QJsonObject stop2nd = call("emulator.stop", {{"serial", "emulator-5560"}}, ctx).toObject();
        CHECK(stop2nd["session_sealed"].toString() == s2["session"].toString());

        // a pcap with a header and no packet: the traffic went around -tcpdump (netsim's Wi-Fi), so nothing is acquired
        const QJsonObject h = call("emulator.start", {{"avd", "Pixel_Test"}, {"tcpdump", true}}, ctx).toObject();
        boot(h["serial"].toString());
        write(c->derivedDir(h["session"].toString()) + "/capture.pcap", header);
        const int evidenceBefore = int(c->evidence().size());
        const QJsonObject hs = call("emulator.stop", {{"serial", h["serial"].toString()}}, ctx).toObject();
        CHECK(hs["pcap_failed"].toBool() && hs["pcap_header_only"].toBool());
        CHECK(hs["warning"].toString().contains("netsim"));
        CHECK(c->evidence().size() == evidenceBefore);
        CHECK(c->derivedItem(h["session"].toString())["reason"].toString().contains("no packet"));

        // a capture that never started (the emulator did not boot): the folder is failed, with why, not sealed
        const QJsonObject again = call("emulator.start", {{"avd", "Pixel_Test"}, {"tcpdump", true}}, ctx).toObject();
        const QString againId = again["pcap"].toObject()["id"].toString();
        const QJsonObject stop2 = call("emulator.stop", {{"serial", again["serial"].toString()}}, ctx).toObject();
        CHECK(stop2["pcap_failed"].toBool());
        CHECK(!stop2.contains("pcap_evidence"));
        CHECK_EQ(c->derivedItem(againId)["status"].toString(), "failed");
        CHECK(c->derivedItem(againId)["reason"].toString().contains("no capture"));
        CHECK(c->state()["emulators"].toObject().isEmpty());

        // AND-6: an emulator that does not stop is not sealed: the case keeps it, its folder stays open, the failure is
        // recorded, and a later stop finishes the job
        const QJsonObject stuck = call("emulator.start", {{"avd", "Pixel_Test"}, {"tcpdump", true}}, ctx).toObject();
        const QString stuckSerial = stuck["serial"].toString();
        boot(stuckSerial);
        write(c->derivedDir(stuck["session"].toString()) + "/capture.pcap", header + packet);
        write(fake + "/stuck", (stuckSerial + "\n").toUtf8());
        CHECK_THROWS(call("emulator.stop", {{"serial", stuckSerial}, {"wait", 1}}, ctx), "still listed by adb");
        CHECK_EQ(c->derivedItem(stuck["session"].toString())["status"].toString(), "open");
        CHECK(c->state()["emulators"].toObject().contains(stuckSerial));
        CHECK(QFileInfo::exists(registry + stuckSerial + ".json"));
        CHECK_EQ(custodyEntry(*c, "emulator.stop_failed", 3)["details"].toObject()["serial"].toString(), stuckSerial);
        TestEnv::unlink(fake + "/stuck");
        const QJsonObject unstuck = call("emulator.stop", {{"serial", stuckSerial}}, ctx).toObject();
        CHECK(unstuck.contains("pcap_evidence"));
        CHECK_EQ(c->derivedItem(stuck["session"].toString())["status"].toString(), "sealed");

        // AND-7: lab devices allowed in both cases, but a case stops only its own emulators, or one its scope lists by name
        const QString dir2 = tmp.path() + "/case2";
        auto c2 = Case::create(dir2, {{"title", "Another case"}},
                               {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-042"}}},
                                {"targets", QJsonObject{{"packages", QJsonArray{"com.example.app"}}}}},
                               "examiner");
        Ctx ctx2;
        ctx2.actor = "mobile-dynamic";
        ctx2.cwd = dir2;
        ctx2.api = ctx.api;
        const QJsonObject mine = call("emulator.start", {{"avd", "Pixel_Test"}}, ctx).toObject();
        const QString mineSerial = mine["serial"].toString();
        boot(mineSerial);
        CHECK(c2->deviceInScope(mineSerial));
        const int kills = int(callsOf(fake, "adb").size());
        CHECK_THROWS(call("emulator.stop", {{"serial", mineSerial}}, ctx2), "another case started it");
        CHECK(callsOf(fake, "adb").size() == kills);
        c2->patchScope({{"add_devices", mineSerial}}, "examiner");
        const QJsonObject byOther = call("emulator.stop", {{"serial", mineSerial}}, ctx2).toObject();
        CHECK(byOther["killed"].toBool());
        CHECK_EQ(QJsonDocument::fromJson(read(registry + mineSerial + ".json")).object()["stopped_by"].toObject()["case"].toString(), c2->id());
        // its own case then closes the session: the emulator is gone, nothing to kill
        const QJsonObject closed = call("emulator.stop", {{"serial", mineSerial}}, ctx).toObject();
        CHECK(closed["stopped"].toBool() && !closed.contains("killed"));
        CHECK_EQ(c->derivedItem(mine["session"].toString())["status"].toString(), "sealed");
        CHECK(!QFileInfo::exists(registry + mineSerial + ".json"));

        // network=full: every network, only under an authorization in force
        const QJsonObject full = call("emulator.start", {{"avd", "Pixel_Test"}, {"network", "full"}}, ctx).toObject();
        CHECK_EQ(full["network"].toString(), "full");
        CHECK(full["network_flags"].toString().isEmpty());
        CHECK_EQ(custodyEntry(*c, "emulator.start", 3)["details"].toObject()["result"].toObject()["network"].toString(), "full");
        call("emulator.stop", {{"serial", full["serial"].toString()}}, ctx);
        const QString dir3 = tmp.path() + "/case3";
        auto c3 = Case::create(dir3, {{"title", "No authorization yet"}}, {{"targets", QJsonObject{{"packages", QJsonArray{"com.example.app"}}}}}, "examiner");
        Ctx ctx3;
        ctx3.actor = "mobile-dynamic";
        ctx3.cwd = dir3;
        ctx3.api = ctx.api;
        CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}, {"network", "full"}}, ctx3), "needs the authorization in force");
        CHECK_EQ(outcomeOf(*c3, "emulator.start"), "refused");
        CHECK(c3->derived().isEmpty());

        // an emulator that cannot restrict its network: not started without one
        {
            const QByteArray config = read(Paths::configDir() + "/forensics.json");
            write(bin + "/emulator-old", ("#!/bin/sh\nFAKE_EMU_OLD=1 FAKE_DIR=" + shq(fake) + " exec " + shq(python) + " " + shq(fixtures + "/fake_tools.py") + " emulator \"$@\"\n").toUtf8());
            QFile::setPermissions(bin + "/emulator-old", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            QJsonObject old = tools;
            old["emulator"] = bin + "/emulator-old";
            write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", old}}).toJson());
            CHECK_THROWS(call("emulator.start", {{"avd", "Pixel_Test"}}, ctx), "cannot start without a guest network");
            write(Paths::configDir() + "/forensics.json", config);
        }

        // headless: its own process, no window and no pane needed; its output and capture in the session folder
        {
            noWindow = true;
            const int panes = int(api.size());
            const QJsonObject hl = call("emulator.start", {{"avd", "Pixel_Test"}, {"headless", true}, {"tcpdump", true}}, ctx).toObject();
            noWindow = false;
            const QString serial = hl["serial"].toString();
            CHECK(api.size() == panes);
            CHECK(hl["pid"].toInt() > 0);
            CHECK(!hl.contains("pane"));
            CHECK(hl["log"].toString().startsWith(c->derivedDir(hl["session"].toString())));
            CHECK(custodyEntry(*c, "process.started", 3)["details"].toObject()["command"].toString().contains("-no-window"));
            for (int i = 0; i < 200 && !QFileInfo::exists(fake + "/emulator-env-" + serial); ++i) QThread::msleep(50);
            CHECK(QFileInfo::exists(fake + "/emulator-env-" + serial));
            const QJsonObject env = QJsonDocument::fromJson(read(fake + "/emulator-env-" + serial)).object();
            CHECK_EQ(env["https_proxy"].toString(), "http://127.0.0.1:9");   // its downloads go nowhere
            CHECK(env["http_proxy"].isNull());   // and nothing is the guest's proxy
            const QJsonObject hstop = call("emulator.stop", {{"serial", serial}}, ctx).toObject();
            CHECK(hstop["killed"].toBool());
            CHECK(hstop["pcap_packets"].toInt() == 3);
            CHECK(hstop.contains("pcap_evidence"));
            CHECK(read(hl["log"].toString()).contains("Booting Pixel_Test"));
        }

        // after the authorization ended: the stop still runs, as cleanup, and acquires nothing
        {
            const QJsonObject late = call("emulator.start", {{"avd", "Pixel_Test"}, {"tcpdump", true}}, ctx).toObject();
            boot(late["serial"].toString());
            write(c->derivedDir(late["session"].toString()) + "/capture.pcap", header + packet);
            c->patchScope({{"expires", "2020-01-01"}}, "examiner");
            CHECK(!c->authorizationProblem().isEmpty());
            const int evidenceCount = int(c->evidence().size());
            const QJsonObject cleanup = call("emulator.stop", {{"serial", late["serial"].toString()}}, ctx).toObject();
            CHECK(cleanup["cleanup"].toBool() && cleanup["after_authorization"].toBool() && cleanup["killed"].toBool());
            CHECK(!cleanup.contains("pcap_evidence"));
            CHECK(c->evidence().size() == evidenceCount);
            CHECK(c->derivedItem(late["session"].toString())["reason"].toString().contains("after the authorization ended"));
            const QJsonObject result = custodyEntry(*c, "emulator.stop", 3)["details"].toObject()["result"].toObject();
            CHECK(result["cleanup"].toBool() && result["after_authorization"].toBool());
            c->patchScope({{"expires", ""}}, "examiner");
            CHECK(c->authorizationProblem().isEmpty());
        }

        // an emulator that is neither this case's nor in its scope is not this case's to stop
        c->patchScope({{"lab_devices", false}}, "examiner");
        const int kills2 = int(callsOf(fake, "adb").size());
        CHECK_REFUSED(*c, "emulator.stop", (QJsonObject{{"serial", "emulator-5556"}}), "not an emulator this case started");
        CHECK(!QJsonDocument(c->custody(1)).toJson().contains("add_devices"));
        CHECK(callsOf(fake, "adb").size() == kills2);
        c->patchScope({{"lab_devices", true}}, "examiner");
    }

    // QEMU: the evidence is the read-only backing file of an overlay; never named directly
    {
        write(tmp.path() + "/disk.img", QByteArray("RAWDISK") + QByteArray(4096, '\0'));
        api.clear();
        ctx.callerPane = -1;
        const QJsonObject q = call("qemu.start", {{"arch", "x86_64"}, {"image", tmp.path() + "/disk.img"}, {"gdb_port", 1235}, {"paused", true}, {"kvm", false},
                                                  {"extra", QJsonArray{"-append", "console=ttyS0 it's"}}}, ctx).toObject();
        const QString image = q["image"].toString();
        const QString evPath = c->evidenceFile(image);
        const QString overlay = q["overlay"].toString();
        CHECK(QFileInfo::exists(overlay));
        CHECK(overlay.startsWith(c->derivedDir(q["overlay_id"].toString())));
        CHECK_EQ(q["format"].toString(), "raw");
        CHECK(callsOf(fake, "qemu-img").last() == (QStringList{"create", "-f", "qcow2", "-F", "raw", "-b", evPath, overlay}));
        CHECK(api.size() == 2);
        if (api.size() == 2) {
            CHECK_EQ(api[0].first, "agent.launch");
            CHECK_EQ(api[0].second["cwd"].toString(), c->derivedDir(q["overlay_id"].toString()));
            const QString text = api[1].second["text"].toString();
            CHECK(text.contains("-machine q35 -cpu max -m 4096 -smp 4 -drive file=" + overlay + ",format=qcow2,if=virtio -nic none -gdb tcp:127.0.0.1:1235 -S"));
            // quoted for the pane's shell, pinned to /bin/sh above (fish would write it\'s)
            CHECK(text.endsWith(" -S -append 'console=ttyS0 it'\\''s'"));
            CHECK(!text.contains("file=" + evPath));
        }
        CHECK(c->state()["qemu"].toObject()["gdb_port"].toInt() == 1235);
        CHECK_EQ(c->state()["qemu"].toObject()["command"].toString(), q["command"].toString());
        CHECK(c->verify()["ok"].toBool());
        const int panes = int(api.size());
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"extra", QJsonArray{"-hdb", evPath}}}), "must not name the case's evidence");
        // a secret in the passthrough would be typed into the pane in clear: refused, without echoing it
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"extra", QJsonArray{"-object", "secret,id=k0,data=Hx7pQ2mZ9wLr"}}}), "-object secret with data=");
        CHECK(!custodyEntry(*c, "qemu.start", 1)["details"].toObject()["error"].toString().contains("Hx7pQ2mZ9wLr"));
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"extra", QJsonArray{"-spice", "port=5930,password=Kq3vN8xR2tYw"}}}), "carries a credential");
        CHECK(!read(dir + "/custody.log").contains("Kq3vN8xR2tYw"));
        // read as a command: a credential flag's value in the next argument counts too
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"extra", QJsonArray{"--password", "Vb7Rt2Qx9Lm4"}}}), "carries a credential");
        CHECK(!read(dir + "/custody.log").contains("Vb7Rt2Qx9Lm4"));
        CHECK(api.size() == panes);
        // an image whose header points at a file of this machine: refused, and its folder kept as failed
        write(tmp.path() + "/chained.qcow2", QByteArray("QFI\xfb", 4) + QByteArray(100, '\0'));
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"image", tmp.path() + "/chained.qcow2"}}), "backing file");
        const QJsonObject failed = custodyEntry(*c, "derived.failed", 4)["details"].toObject();
        CHECK(failed["reason"].toString().contains("backing file"));
        CHECK_EQ(c->derivedItem(failed["id"].toString())["status"].toString(), "failed");
        // no window: the overlay was made, so its folder stays, failed
        noWindow = true;
        CHECK_THROWS(call("qemu.start", {{"arch", "x86_64"}, {"image", image}}, ctx), "nebula is not running");
        noWindow = false;
        const QJsonObject failed2 = custodyEntry(*c, "derived.failed", 4)["details"].toObject();
        CHECK(failed2["reason"].toString().startsWith("QEMU did not start"));
        CHECK(QFileInfo::exists(c->derivedDir(failed2["id"].toString()) + "/overlay.qcow2"));
        CHECK_THROWS(call("qemu.start", {{"arch", "riscv64"}}, ctx), "arch must be");
        // QEMU's own way: a secret in a file, named by its id. The reference holds no credential; one to a secret extra
        // does not declare as a file could be anything, and is refused
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"kvm", false}, {"extra", QJsonArray{"-vnc", ":0,password-secret=vnc0"}}}), "carries a credential");
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"kvm", false},
                                                    {"extra", QJsonArray{"-object", "secret,id=vnc0,data=Hx7pQ2mZ9wLr", "-vnc", ":0,password-secret=vnc0"}}}), "with data=");
        api.clear();
        call("qemu.start", {{"arch", "x86_64"}, {"kvm", false}, {"extra", QJsonArray{"-object", "secret,id=vnc0,file=" + tmp.path() + "/vnc.pw", "-vnc", "127.0.0.1:0,password-secret=vnc0"}}}, ctx);
        CHECK(api.size() == 2 && api.value(1).second["text"].toString().endsWith(" -object secret,id=vnc0,file=" + tmp.path() + "/vnc.pw -vnc 127.0.0.1:0,password-secret=vnc0"));

        // AND-3: only a raw image or a qcow2 that stands alone: no backing file, no data file, no other format
        const int panes2 = int(api.size());
        write(tmp.path() + "/datafile.qcow2", QByteArray("QFI\xfb", 4) + QByteArray("datafile") + QByteArray(100, '\0'));
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"image", tmp.path() + "/datafile.qcow2"}}), "data file");
        write(tmp.path() + "/disk.vmdk", QByteArray("KDMV") + QByteArray(100, '\0'));
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"image", tmp.path() + "/disk.vmdk"}}), "vmdk");
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"image", tmp.path() + "/disk.vmdk"}, {"format", "vmdk"}}), "raw images and standalone qcow2 only");
        CHECK(called(fake, "qemu-img", "info --output=json --backing-chain"));
        // a vmdk read as raw is only bytes: fine
        call("qemu.start", {{"arch", "x86_64"}, {"image", tmp.path() + "/disk.vmdk"}, {"format", "raw"}, {"kvm", false}}, ctx);
        CHECK(called(fake, "qemu-img", "info --output=json --backing-chain -f raw"));
        write(tmp.path() + "/alone.qcow2", QByteArray("QFI\xfb", 4) + QByteArray("standalone") + QByteArray(100, '\0'));
        const QJsonObject alone = call("qemu.start", {{"arch", "x86_64"}, {"image", tmp.path() + "/alone.qcow2"}, {"kvm", false}}, ctx).toObject();
        CHECK_EQ(alone["format"].toString(), "qcow2");
        CHECK(api.size() == panes2 + 4);

        // AND-4: the extra arguments come from an allowlist; files they name are checked where they really are
        api.clear();
        const QString ev = evPath;
        const QString evDir = QFileInfo(ev).absolutePath();
        for (const QJsonArray &bad : QList<QJsonArray>{{"-gdb", "tcp::1234"}, {"-s"}, {"-monitor", "tcp:0.0.0.0:4444,server,nowait"},
                                                       {"-chardev", "socket,id=c0,host=0.0.0.0,port=1"}, {"-netdev", "user,id=n0"}, {"-nic", "user"},
                                                       {"-drive", "file=/etc/passwd"}, {"-incoming", "tcp:0:4444"}, {"-D", tmp.path() + "/q.log"},
                                                       {"-device", "virtio-net-pci,netdev=n0"}, {"-vnc", "0.0.0.0:0"}, {"-fsdev", "local,id=f,path=/"}}) {
            CHECK_THROWS(call("qemu.start", {{"arch", "x86_64"}, {"kvm", false}, {"extra", bad}}, ctx), "refused");
            CHECK_EQ(outcomeOf(*c, "qemu.start"), "refused");
        }
        // the evidence named another way: through /./, a doubled slash, a link; and a relative path
        const QString viaDot = evDir + "/./" + QFileInfo(ev).fileName();
        const QString viaSlashes = QString(evDir).replace("/evidence", "//evidence") + "/" + QFileInfo(ev).fileName();
        TestEnv::link(evDir, tmp.path() + "/evlink");
        const QString viaLink = tmp.path() + "/evlink/" + QFileInfo(ev).fileName();
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"kvm", false}, {"extra", QJsonArray{"-kernel", viaDot}}}), "evidence");
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"kvm", false}, {"extra", QJsonArray{"-initrd", viaSlashes}}}), "evidence");
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"kvm", false}, {"extra", QJsonArray{"-bios", viaLink}}}), "evidence");
        CHECK_REFUSED(*c, "qemu.start", (QJsonObject{{"arch", "x86_64"}, {"kvm", false}, {"extra", QJsonArray{"-kernel", "vmlinuz"}}}), "absolute");
        CHECK(api.isEmpty());
        // the network: none unless asked; user is recorded, and needs the authorization in force
        const QJsonObject withNet = call("qemu.start", {{"arch", "x86_64"}, {"kvm", false}, {"network", "user"}}, ctx).toObject();
        CHECK_EQ(withNet["network"].toString(), "user");
        CHECK_EQ(c->state()["qemu"].toObject()["network"].toString(), "user");
        CHECK_EQ(custodyEntry(*c, "qemu.start", 3)["details"].toObject()["result"].toObject()["network"].toString(), "user");
        const QString dirQ = tmp.path() + "/case-qemu";
        auto cq = Case::create(dirQ, {{"title", "No authorization"}}, {{"targets", QJsonObject{{"packages", QJsonArray{"com.example.app"}}}}}, "examiner");
        Ctx ctxQ;
        ctxQ.actor = "mobile-dynamic";
        ctxQ.cwd = dirQ;
        ctxQ.api = ctx.api;
        CHECK_THROWS(call("qemu.start", {{"arch", "x86_64"}, {"kvm", false}, {"network", "user"}}, ctxQ), "authorization");
        CHECK_EQ(outcomeOf(*cq, "qemu.start"), "refused");
    }

    // without a case nothing is out of scope: every online device is described
    {
        Ctx none;
        none.cwd = tmp.path();
        const QJsonObject r = call("android.devices", {}, none).toObject();
        for (const QJsonValue &v : r["devices"].toArray()) {
            const QJsonObject d = v.toObject();
            CHECK(!d.contains("in_scope"));
            if (d["serial"] == "R58M12345") {
                CHECK_EQ(d["props"].toObject()["model"].toString(), "SM-G973F");
                CHECK(d["su"] == QJsonValue(false));
                CHECK(!d["emulator"].toBool());
            }
        }
    }

    CHECK(c->verify()["ok"].toBool());
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    parsers();
    const QString fixtures = argc > 1 ? QString::fromLocal8Bit(argv[1]) + "/android" : QString();
    if (Platform::isWindows) std::printf("skip: the device, emulator and QEMU flows run fake tools through a POSIX shell\n");
    else if (QStandardPaths::findExecutable("python3").isEmpty()) std::printf("skip: the device, emulator and QEMU flows need python3 for the fake tools\n");
    else if (!QFileInfo::exists(fixtures + "/fake_tools.py")) std::printf("skip: no fake tools (pass the tests/fx folder as the first argument)\n");
    else flows(fixtures);
    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
