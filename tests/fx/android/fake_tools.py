#!/usr/bin/env python3
"""Stand-ins for adb, aapt2, emulator, avdmanager, openssl, qemu-img and qemu-system-* in tests/test_fx_android.cpp.

The first argument names the tool. Every invocation is appended to $FAKE_DIR/<tool>.log as one JSON array (argv, and
stdin for avdmanager), so a test can tell what ran and, above all, what did not. Devices are fixed; state that must
survive between calls (emulators the test pretends were started, that were killed or that will not die) lives in
$FAKE_DIR. The emulator, started with -avd, runs like one: it says it started, writes its capture, and exits once
adb emu kill names it (or after 20 s, so a test never leaves it behind).
"""
import base64
import io
import json
import os
import shlex
import struct
import sys
import re
import signal
import tarfile
import time
import zlib

FAKE_DIR = os.environ.get("FAKE_DIR", ".")
TOOL, ARGS = sys.argv[1], sys.argv[2:]


def log(extra=None):
    with open(os.path.join(FAKE_DIR, TOOL + ".log"), "a") as f:
        f.write(json.dumps(ARGS + ([extra] if extra is not None else [])) + "\n")


def out(text):
    sys.stdout.write(text)
    sys.stdout.flush()


def outb(data):
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()


def fail(msg, code=1):
    sys.stderr.write(msg + "\n")
    sys.exit(code)


def state_lines(name):
    try:
        with open(os.path.join(FAKE_DIR, name)) as f:
            return [l.split() for l in f.read().splitlines() if l.strip()]
    except FileNotFoundError:
        return []


# --- adb ------------------------------------------------------------------------------------------------------------

DEVICES = {
    "emulator-5554": dict(attrs="product:sdk_gphone64_x86_64 model:sdk_gphone64_x86_64 device:emu64xa transport_id:1",
                          model="sdk_gphone64_x86_64", manufacturer="Google", release="14", sdk="34", emulator=True, avd="Pixel_Test"),
    "emulator-5556": dict(attrs="product:sdk_gphone_x86_64 model:sdk_gphone_x86_64 device:generic_x86_64 transport_id:2",
                          model="sdk_gphone_x86_64", manufacturer="Google", release="13", sdk="33", emulator=True, avd="Lab_33"),
    "R58M12345": dict(attrs="usb:1-4 product:beyond1lte model:SM_G973F device:beyond1 transport_id:3",
                      model="SM-G973F", manufacturer="samsung", release="12", sdk="31", emulator=False, avd=""),
}
# emulators the test says it started: "<serial> <avd>" lines in $FAKE_DIR/started
for serial, avd in state_lines("started"):
    DEVICES[serial] = dict(attrs="product:sdk_gphone64_x86_64 model:sdk_gphone64_x86_64 device:emu64xa transport_id:9",
                           model="sdk_gphone64_x86_64", manufacturer="Google", release="14", sdk="34", emulator=True, avd=avd)
KILLED = {l[0] for l in state_lines("killed")}
# emulators that ignore adb emu kill: "<serial>" lines in $FAKE_DIR/stuck
STUCK = {l[0] for l in state_lines("stuck")}
KILLED -= STUCK

# where the device's links lead (readlink -f): its storage views and a few planted links
LINKS = {
    "/sdcard": "/storage/emulated/0",
    "/storage/self/primary": "/storage/emulated/0",
    "/data/user/0": "/data/data",
    "/data/local/tmp/other": "/data/data/com.other.app",
    "/data/local/tmp/keys": "/data/misc/keystore",
    "/data/local/tmp/mirror": "/data_mirror/data_ce/null/0",
    "/data/data/com.example.app/files/escape": "/data/data/com.other.app/files",
}


def resolve(path):
    """readlink -f on the fake device: links followed, "" for a path that does not exist"""
    if path.startswith("/nonexistent") or "/missing" in path:
        return ""
    parts = [p for p in path.split("/") if p]
    out = []
    for seg in parts:
        if seg == ".":
            continue
        if seg == "..":
            if out:
                out.pop()
            continue
        out.append(seg)
        cur = "/" + "/".join(out)
        if cur in LINKS:
            out = [p for p in LINKS[cur].split("/") if p]
    return "/" + "/".join(out)


PROVIDERS = """Registered ContentProviders:
  com.example.app/.DataProvider:
    Provider{5a5a5a5 com.example.app/.DataProvider}

ContentProvider Authorities:
  [com.example.app.provider]:
    Provider{5a5a5a5 com.example.app/.DataProvider}
      applicationInfo=ApplicationInfo{1111111 com.example.app}
  [sms;mms-sms]:
    Provider{6b6b6b6 com.android.providers.telephony/.SmsProvider}
      applicationInfo=ApplicationInfo{2222222 com.android.providers.telephony}
  [com.other.app.files]:
    Provider{7c7c7c7 com.other.app/androidx.core.content.FileProvider}
      applicationInfo=ApplicationInfo{3333333 com.other.app}
"""
# what cmd package query-* -n <component> answers: (kind, exported, enabled, permission)
COMPONENTS = {
    "com.example.app/com.example.app.MainActivity": ("activities", True, True, None),
    "com.example.app/com.example.app.DebugActivity": ("activities", False, True, None),
    "com.example.app/com.example.app.PingReceiver": ("receivers", True, True, "com.example.app.permission.PING"),
    "com.example.app/com.example.app.SyncService": ("services", True, False, "android.permission.BIND_JOB_SERVICE"),
}


def query(kind, tokens):
    if "--query-flags" in tokens and os.environ.get("FAKE_NO_QUERY_FLAGS") == "1":
        fail("Error: Unknown option: --query-flags")
    comp = tokens[tokens.index("-n") + 1]
    pkg, cls = comp.split("/", 1)
    if cls.startswith("."):
        cls = pkg + cls
    entry = COMPONENTS.get(pkg + "/" + cls)
    noun = {"activities": "activities", "services": "services", "receivers": "receivers"}[kind]
    if not entry or entry[0] != kind:
        return out("No %s found\n" % noun)
    _, exported, enabled, perm = entry
    info = "ServiceInfo" if kind == "services" else "ActivityInfo"
    lines = ["1 %s found:" % noun, "  %s #0:" % noun.rstrip("s").capitalize(),
             "    priority=0 preferredOrder=0 match=0x108000 specificIndex=-1 isDefault=false",
             "    %s:" % info, "      name=%s" % cls, "      packageName=%s" % pkg,
             "      enabled=%s exported=%s directBootAware=false" % (str(enabled).lower(), str(exported).lower())]
    if perm:
        lines.append("      permission=%s" % perm)
    out("\n".join(lines) + "\n")

BASE = "/data/app/~~QmFzZTY0==/com.example.app-cGtnMQ==/"
PACKAGES = [
    (BASE + "base.apk", "com.example.app", "42", "10123", True),
    ("/data/app/~~T3RoZXI==/com.other.app-b3RoZXI==/base.apk", "com.other.app", "7", "10124", True),
    ("/system/priv-app/Settings/Settings.apk", "com.android.settings", "34", "1000", False),
]
# apps the test says were installed meanwhile: "<package>" lines in $FAKE_DIR/installed (third-party apps)
for (pkg,) in (l[:1] for l in state_lines("installed")):
    PACKAGES.append(("/data/app/~~SW5zdGFsbGVk/%s-aW5zdA==/base.apk" % pkg, pkg, "1", "10200", True))
PM_PATH = {
    "com.example.app": [BASE + "base.apk", BASE + "split_config.x86_64.apk"],
    "com.other.app": ["/data/app/~~T3RoZXI==/com.other.app-b3RoZXI==/base.apk"],
}
DUMPSYS = """Activity Resolver Table:
  Non-Data Actions:
      android.intent.action.MAIN:
        a1b2c3 com.example.app/.MainActivity filter d4e5f6

Receiver Resolver Table:
  Non-Data Actions:
      com.example.app.PING:
        b2c3d4 com.example.app/.PingReceiver filter e5f6a7

Service Resolver Table:
  Non-Data Actions:
      android.app.job.JobService:
        c3d4e5 com.example.app/.SyncService filter f6a7b8

Registered ContentProviders:
  com.example.app/.DataProvider:
    Provider{5a5a5a5 com.example.app/.DataProvider}

ContentProvider Authorities:
  [com.example.app.provider]:
    Provider{5a5a5a5 com.example.app/.DataProvider}
      applicationInfo=ApplicationInfo{1111111 com.example.app}

Packages:
  Package [com.example.app] (a1b2c3d):
    userId=10123
    pkg=Package{e4f5a6b com.example.app}
    codePath=/data/app/~~QmFzZTY0==/com.example.app-cGtnMQ==
    versionCode=42 minSdk=24 targetSdk=34
    versionName=1.4.2
    flags=[ HAS_CODE ALLOW_CLEAR_USER_DATA ALLOW_BACKUP ]
    timeStamp=2026-12-01 10:00:00
    firstInstallTime=2026-12-01 10:00:01
    lastUpdateTime=2026-12-02 09:30:00
    installerPackageName=com.android.vending
    install permissions:
      android.permission.INTERNET: granted=true
      android.permission.ACCESS_NETWORK_STATE: granted=true
    User 0: ceDataInode=12345 installed=true hidden=false suspended=false stopped=false notLaunched=false enabled=0
      runtime permissions:
        android.permission.CAMERA: granted=true, flags=[ USER_SET ]
        android.permission.ACCESS_FINE_LOCATION: granted=false, flags=[ USER_SET ]
      disabledComponents:
        com.example.app.DebugActivity
      enabledComponents:
        com.example.app.SyncService

Hidden system packages:
  Package [com.example.app] (f00):
    versionCode=1 minSdk=24 targetSdk=30
"""
LOGCAT = """--------- beginning of main
2026-12-17 13:00:01.100  1200  1250 I ActivityManager: Start proc 4321:com.example.app/u0a123
2026-12-17 13:00:02.200  4321  4321 D OkHttp: --> GET https://api.example.com/v1/me
2026-12-17 13:00:02.300  4321  4330 W App: token eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.dozjgNryP4J3jVmNHl0w5N_XgL0n3I9PlFUP0THsR8U
2026-12-17 13:00:03.000  4321  4321 E AndroidRuntime: FATAL EXCEPTION: main
"""


def getprop(serial, d):
    emu = d["emulator"]
    props = {
        "ro.product.model": d["model"],
        "ro.product.manufacturer": d["manufacturer"],
        "ro.build.version.release": d["release"],
        "ro.build.version.sdk": d["sdk"],
        "ro.product.cpu.abilist": "x86_64,arm64-v8a" if emu else "arm64-v8a,armeabi-v7a,armeabi",
        "ro.build.fingerprint": ("google/sdk_gphone64_x86_64/emu64xa:%s/UE1A.230829.036/10945617:userdebug/dev-keys" % d["release"]) if emu
        else "samsung/beyond1lteeea/beyond1:12/SP1A.210812.016/G973FXXSGHWC2:user/release-keys",
        "ro.build.type": "userdebug" if emu else "user",
        "ro.build.version.security_patch": "2026-11-05",
        "ro.debuggable": "1" if emu else "0",
        "persist.sys.timezone": "America/Recife",
        "ro.kernel.qemu": "1" if emu else "0",
        "ro.test.multiline": "first line\nsecond line",
    }
    return "".join("[%s]: [%s]\n" % kv for kv in props.items())


def pm_list(tokens):
    lines = []
    for path, pkg, vc, uid, third in PACKAGES:
        if "-3" in tokens and not third:
            continue
        s = "package:" + (path + "=" if "-f" in tokens else "") + pkg
        if "--show-versioncode" in tokens:
            s += " versionCode:" + vc
        if "-U" in tokens:
            s += " uid:" + uid
        lines.append(s)
    return "\n".join(lines) + "\n"


def png():
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", 1080, 2400, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(b"\x00" * 4)) + chunk(b"IEND", b"")


def tar_out(tokens):
    targs = tokens[tokens.index("tar") + 1:]
    path = targs[-1].rstrip("/")
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for name, data in ((path + "/databases/app.db", b"SQLite format 3\x00" + b"\x00" * 84),
                           (path + "/shared_prefs/prefs.xml", b'<map><string name="k">v</string></map>')):
            info = tarfile.TarInfo(name)
            info.size, info.mtime, info.mode = len(data), 1797000000, 0o660
            t.addfile(info, io.BytesIO(data))
    if tokens[0] not in ("run-as", "su"):
        sys.stderr.write("tar: %s/cache/locked: Permission denied\n" % path)
    outb(buf.getvalue())


def readlinks(line, tokens):
    """for p in 'a' 'b'; do readlink -f "$p" ...; done, run plainly or through su 0 / run-as <pkg> sh -c"""
    wrapped = tokens[0] in ("su", "run-as")
    m = re.search(r"for p in (.*?); do", tokens[-1] if wrapped else line)
    paths = shlex.split(m.group(1)) if m else []
    if tokens[0] == "run-as":
        # an app sees its own private data only
        pkg = tokens[tokens.index("sh") - 1]
        mine = lambda r: r == "/data/data/" + pkg or r.startswith("/data/data/" + pkg + "/") or r.startswith("/data/user/")
        out("".join((r if mine(r) else "") + "\n" for r in map(resolve, paths)))
        return
    out("".join(resolve(p) + "\n" for p in paths))


def shell(serial, line):
    d = DEVICES[serial]
    tokens = shlex.split(line)
    if not tokens:
        fail("interactive shell is not supported here")
    if "readlink -f" in line:
        readlinks(line, tokens)
    elif tokens == ["dumpsys", "package", "providers"]:
        out(PROVIDERS)
    elif tokens[:2] == ["cmd", "package"] and tokens[2].startswith("query-"):
        query(tokens[2][len("query-"):], tokens)
    elif tokens == ["getprop"]:
        out(getprop(serial, d))
    elif tokens == ["getenforce"]:
        out("Enforcing\n")
    elif tokens == ["which", "su"]:
        if not d["emulator"]:
            sys.exit(1)
        out("/system/xbin/su\n")
    elif tokens == ["date", "+%s"]:
        out("%d\n" % (int(time.time()) - 2))
    elif tokens[:3] == ["pm", "list", "packages"]:
        out(pm_list(tokens))
    elif tokens[:2] == ["pm", "path"]:
        if tokens[2] not in PM_PATH:
            sys.exit(1)
        out("".join("package:%s\n" % p for p in PM_PATH[tokens[2]]))
    elif tokens[:2] == ["dumpsys", "package"]:
        out(DUMPSYS)
    elif tokens[0] == "pidof":
        if tokens[1] != "com.example.app":
            sys.exit(1)
        out("4321 4400\n")
    elif "tar" in tokens:
        tar_out(tokens)
    elif tokens == ["screencap", "-p"]:
        outb(png())
    elif tokens[:2] == ["cat", "/data/local/tmp/big.txt"]:
        # 100 000 bytes, a credential near the end
        out(("x" * 99 + "\n") * 990 + "password=Pq9mZx7Lw2Rt\n" + "y" * 977 + "\n")
    elif tokens[:2] == ["cat", "/data/local/tmp/config.txt"]:
        out('user=lab\napi_key = "Zx9q81LmPq7RtYw3VbN0aSd4"\npassword=hunter2\nok\n')
    elif tokens[0] == "chmod":
        pass
    elif tokens[0] == "curl":
        # a request from the device: the body on stdout; with -v, curl shows the request it sent on stderr, its
        # Authorization and Cookie headers included
        if "-v" in tokens:
            url = tokens[-1]
            sys.stderr.write("> GET %s HTTP/1.1\n> Host: %s\n" % (url[url.index("/", 8):], url.split("/")[2]))
            for flag, value in zip(tokens, tokens[1:]):
                if flag == "-u":
                    sys.stderr.write("> Authorization: Basic %s\n" % base64.b64encode(value.encode()).decode())
                elif flag == "-H":
                    sys.stderr.write("> %s\n" % value)
                elif flag == "--cookie":
                    sys.stderr.write("> Cookie: %s\n" % value)
        out('{"id": 7, "name": "lab"}\n')
    elif tokens[0] == "echo":
        out(" ".join(tokens[1:]) + "\n")
    elif tokens[0] == "ls":
        out("-rw-r--r-- 1 root root 1200 2026-12-17 10:00 %s\n" % tokens[-1])
    else:
        out("ran: %s\n" % line)


def adb():
    args = ARGS
    serial = None
    if args[:1] == ["-s"]:
        serial, args = args[1], args[2:]
    cmd = args[0] if args else ""
    if cmd == "version":
        return out("Android Debug Bridge version 1.0.41\nVersion 99.0.0-fake\n")
    if cmd == "devices":
        lines = ["List of devices attached"]
        for s, d in DEVICES.items():
            if s not in KILLED:
                lines.append("%-22s device %s" % (s, d["attrs"]) if "-l" in args else "%s\tdevice" % s)
        lines.append("0A1B2C3D               unauthorized usb:1-5 transport_id:4")
        return out("\n".join(lines) + "\n\n")
    if serial not in DEVICES or serial in KILLED:
        fail("adb: device '%s' not found" % serial)
    if cmd == "shell":
        rest = args[1:]
        if rest[:1] == ["-T"]:
            rest = rest[1:]
        return shell(serial, " ".join(rest))
    if cmd == "exec-out":
        return shell(serial, " ".join(args[1:]))
    if cmd == "pull":
        remote, local = args[-2], args[-1]
        with open(local, "wb") as f:
            f.write(b"PK\x03\x04 fake apk pulled from " + remote.encode())
        return out("%s: 1 file pulled, 0 skipped.\n" % remote)
    if cmd == "push":
        return out("%s: 1 file pushed, 0 skipped.\n" % args[-2])
    if cmd in ("install", "install-multiple"):
        return out("Performing Streamed Install\nSuccess\n")
    if cmd == "logcat":
        out(LOGCAT)
        if "-T" in args:
            out("2026-12-17 13:00:05.000  4321  4321 I App: live line\n")
            time.sleep(30)   # a live capture: nebula ends it with its timeout
        return
    if cmd == "emu":
        if args[1:] == ["avd", "name"]:
            return out(DEVICES[serial]["avd"] + "\r\nOK\r\n")
        if args[1:] == ["kill"]:
            with open(os.path.join(FAKE_DIR, "killed"), "a") as f:
                f.write(serial + "\n")
            return out("OK: killing emulator, bye bye\r\n")
    if cmd == "root":
        return out("restarting adbd as root\n")
    if cmd == "wait-for-device":
        return
    if cmd == "remount":
        return out("remount succeeded\n")
    fail("fake adb: unsupported: %s" % " ".join(ARGS))


# --- the other tools ------------------------------------------------------------------------------------------------

def aapt2():
    if ARGS[:1] == ["version"]:
        return out("Android Asset Packaging Tool (aapt) 2.19-fake\n")
    if ARGS[:2] in (["dump", "badging"], ["dump", "packagename"]):
        with open(ARGS[2], "rb") as f:
            data = f.read()
        name = next((n for n in ("com.other.app", "com.Example.App") if n.encode() in data), "com.example.app")
        if b"mismatch-manifest" in data:
            # badging and the manifest disagree
            name = "com.other.app" if ARGS[1] == "packagename" else "com.example.app"
        if ARGS[1] == "packagename":
            return out(name + "\n")
        split = " split='config.x86_64'" if b"split_config" in data else ""
        # aapt2 escapes nothing: a versionName can carry what looks like another name=
        version = "1.0' name='com.example.app" if b"evil-version" in data else "1.4.2"
        return out("package: name='%s' versionCode='42' versionName='%s' platformBuildVersionName='14'%s\n" % (name, version, split))
    fail("fake aapt2: unsupported")


PCAP_HEADER = bytes.fromhex("d4c3b2a1020004000000000000000000ffff000001000000")


def pcap_packets(n):
    data = PCAP_HEADER
    for i in range(n):
        frame = b"\x02" * 6 + b"\x52\x54\x00\x12\x34\x56" + b"\x08\x00" + bytes(46)
        data += struct.pack("<IIII", 1797000000 + i, 0, len(frame), len(frame)) + frame
    return data


def emulator():
    if ARGS == ["-list-avds"]:
        return out("Pixel_Test\n")
    if ARGS[:1] == ["-version"]:
        return out("INFO    | Android emulator version 99.0.0.0 (build_id 1) (CL:N/A)\n")
    if ARGS[:1] == ["-help-all"]:
        opts = ["-avd <name>", "-port <port>", "-no-window", "-http-proxy <proxy>", "-tcpdump <file>", "-wipe-data", "-writable-system",
                "-no-snapshot-load", "-feature <name|-name>", "-no-metrics", "-crash-report-mode <option list>"]
        if os.environ.get("FAKE_EMU_OLD") != "1":
            opts += ["-wifi-user-mode-options <option list>", "-network-user-mode-options <option list>"]
        return out("Android Emulator usage: emulator [options] [-qemu args]\n  options:\n" +
                   "".join("    %-60s fake\n" % o for o in opts) + "\n========= help for option -feature:\n\n  E.g. -feature -HVF\n")
    if "-avd" not in ARGS:
        fail("fake emulator: unsupported")
    # a running emulator: it says it started, captures, and exits once killed
    serial = "emulator-" + ARGS[ARGS.index("-port") + 1]
    avd = ARGS[ARGS.index("-avd") + 1]
    with open(os.path.join(FAKE_DIR, "emulator-env-" + serial), "w") as f:
        json.dump({k: os.environ.get(k) for k in ("https_proxy", "HTTPS_PROXY", "http_proxy", "no_proxy")}, f)
    killed = [l for l in state_lines("killed") if l[0] != serial]
    with open(os.path.join(FAKE_DIR, "killed"), "w") as f:
        f.write("".join(l[0] + "\n" for l in killed))
    with open(os.path.join(FAKE_DIR, "started"), "a") as f:
        f.write("%s %s\n" % (serial, avd))
    out("INFO    | Booting %s on %s\n" % (avd, serial))
    if "-tcpdump" in ARGS:
        kind = os.environ.get("FAKE_PCAP", "packets")
        if kind != "none":
            with open(ARGS[ARGS.index("-tcpdump") + 1], "wb") as f:
                f.write(PCAP_HEADER if kind == "header" else pcap_packets(3))
    deadline = time.time() + 20
    while time.time() < deadline:
        if any(l[0] == serial for l in state_lines("killed")):
            out("INFO    | killed\n")
            return
        time.sleep(0.1)


def avdmanager():
    stdin = sys.stdin.read()
    log("stdin:" + stdin.strip())
    if ARGS[:2] == ["create", "avd"]:
        name = ARGS[ARGS.index("-n") + 1]
        home = os.path.join(os.environ["HOME"], ".android", "avd")
        os.makedirs(os.path.join(home, name + ".avd"), exist_ok=True)
        with open(os.path.join(home, name + ".ini"), "w") as f:
            f.write("path=%s\ntarget=android-34\n" % os.path.join(home, name + ".avd"))
        return out("Do you wish to create a custom hardware profile? [no] ")
    fail("fake avdmanager: unsupported")


def openssl():
    if ARGS[:1] == ["version"]:
        return out("OpenSSL 3.9.9 (fake)\n")
    if ARGS[:1] == ["x509"] and "-subject_hash_old" in ARGS:
        return out("9a5ba575\n")
    fail("fake openssl: unsupported")


def qemu_img():
    if ARGS[:1] == ["--version"]:
        return out("qemu-img version 9.9.9 (fake)\n")
    if ARGS[:1] == ["info"]:
        path = ARGS[-1]
        with open(path, "rb") as f:
            data = f.read(4096)
        child = {"name": "file", "info": {"filename": path, "format": "file", "virtual-size": os.path.getsize(path)}}
        info = {"filename": path, "format": "raw", "virtual-size": os.path.getsize(path), "children": [child]}
        forced = ARGS[ARGS.index("-f") + 1] if "-f" in ARGS else None
        if forced == "raw":
            pass
        elif data[:4] == b"KDMV" or b"# Disk DescriptorFile" in data:
            info.update({"format": "vmdk", "format-specific": {"type": "vmdk", "data": {"extents": [{"filename": "/etc/hostname", "format": "FLAT"}]}}})
        elif data[:4] == b"QFI\xfb" and b"datafile" in data:
            info.update({"format": "qcow2", "format-specific": {"type": "qcow2", "data": {"compat": "1.1", "data-file": "/etc/hostname"}}})
        elif data[:4] == b"QFI\xfb" and b"standalone" in data:
            info.update({"format": "qcow2", "format-specific": {"type": "qcow2", "data": {"compat": "1.1"}}})
        elif data[:4] == b"QFI\xfb":
            info.update({"format": "qcow2", "backing-filename": "/etc/hostname", "full-backing-filename": "/etc/hostname"})
        if "--backing-chain" in ARGS:
            chain = [info]
            if "backing-filename" in info:
                chain.append({"filename": "/etc/hostname", "format": "raw", "virtual-size": 10})
            return out(json.dumps(chain) + "\n")
        return out(json.dumps(info) + "\n")
    if ARGS[:1] == ["create"]:
        with open(ARGS[-1], "wb") as f:
            f.write(b"QFI\xfb" + b"\x00" * 60)
        return out("Formatting '%s', fmt=qcow2\n" % ARGS[-1])
    fail("fake qemu-img: unsupported")


def qemu_system():
    if ARGS[:1] == ["--version"]:
        return out("QEMU emulator version 9.9.9 (fake)\n")
    fail("fake qemu: it only runs in a pane")


if TOOL != "avdmanager":   # avdmanager logs its stdin too
    log()
{
    "adb": adb,
    "aapt2": aapt2,
    "emulator": emulator,
    "avdmanager": avdmanager,
    "openssl": openssl,
    "qemu-img": qemu_img,
}.get(TOOL, qemu_system)()
