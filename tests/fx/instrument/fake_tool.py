#!/usr/bin/env python3
"""A stand-in for adb, frida, frida-ps, frida-ls-devices, frida-trace, mitmdump and a browser in nebula's instrument
tests. The test copies it under each tool's name; it answers the calls the tests make the way the real tool does,
and appends every call to calls.log next to itself, so a test can prove that a refused step ran nothing."""

import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.basename(sys.argv[0])
ARGS = sys.argv[1:]

with open(os.path.join(HERE, "calls.log"), "a", encoding="utf-8") as log:
    log.write(json.dumps([TOOL] + ARGS) + "\n")


def flag(name):
    return os.path.exists(os.path.join(HERE, name))


def touch(name):
    open(os.path.join(HERE, name), "w").close()


def fail(message):
    print(f"{TOOL} (fake): {message}", file=sys.stderr)
    sys.exit(1)


APPS = [
    {"pid": 1234, "name": "Example", "identifier": "com.example.app"},
    {"pid": None, "name": "Chrome", "identifier": "com.android.chrome"},
    {"pid": None, "name": "Example Beta", "identifier": "com.example.labs.beta"},
]


def adb(args):
    if args[:1] == ["-s"]:
        args = args[2:]
    if args == ["version"]:
        print("Android Debug Bridge version 1.0.41")
    elif args == ["shell", "getprop", "ro.product.cpu.abi"]:
        print("x86_64")
    elif args == ["shell", "getprop", "ro.kernel.qemu"]:
        print("1")
    elif args[:1] == ["push"]:
        print(f"{args[1]}: 1 file pushed, 0 skipped.")
    elif args[:2] == ["shell", "chmod"]:
        pass
    elif args == ["shell", "pidof", "frida-server"]:
        if not flag("server-started"):
            sys.exit(1)
        print("4242")
    elif args == ["root"]:
        touch("adb-root")
        print("restarting adbd as root")
    elif args == ["wait-for-device"]:
        pass
    elif args == ["shell", "id", "-u"]:
        print("0" if flag("adb-root") else "2000")
    elif args == ["shell", "which", "su"]:
        sys.exit(1)
    elif args[:2] == ["shell", "/data/local/tmp/frida-server"] and args[-1] == "-D":
        touch("server-started")
    else:
        fail("unexpected call: " + " ".join(args))


def frida_ps(args):
    if args == ["--help"]:
        print("usage: frida-ps [options]\n\noptions:\n  -a, --applications  list only applications\n  -j, --json  output results as JSON")
    elif "-a" in args and "-j" in args:
        print(json.dumps(APPS, indent=2))
    elif "-a" in args:
        print(f"{'PID':>4}  {'Name':<12}  Identifier")
        print("----  ------------  ---------------------")
        for app in APPS:
            pid = str(app["pid"]) if app["pid"] else "-"
            print(f"{pid:>4}  {app['name']:<12}  {app['identifier']}")
    elif "-j" in args:
        print(json.dumps([{"pid": 1, "name": "init"}, {"pid": 1234, "name": "com.example.app"}, {"pid": 1240, "name": "com.android.chrome:sandbox"}]))
    else:
        print(" PID  Name\n----  ---------------\n   1  init\n1234  com.example.app\n4242  frida-server")


VERSIONS = {
    "frida": "16.5.2",
    "frida-ps": "16.5.2",
    "frida-trace": "16.5.2",
    "frida-ls-devices": "16.5.2",
    "mitmdump": "Mitmproxy: 11.0.2\nPython:    3.12.7\nOpenSSL:   OpenSSL 3.4.0 22 Oct 2024\nPlatform:  Linux",
    "chromium": "Chromium 131.0.6778.85 Arch Linux",
}

if ARGS == ["--version"] and TOOL in VERSIONS:
    print(VERSIONS[TOOL])
elif TOOL == "adb":
    adb(ARGS)
elif TOOL == "frida-ps":
    frida_ps(ARGS)
elif TOOL == "frida-ls-devices":
    print("Id             Type    Name              OS")
    print("-------------  ------  ----------------  ------------")
    print("local          local   Local System      Arch Linux")
    print("socket         remote  Local Socket")
    print("emulator-5554  usb     Android Emulator  Android 14")
    print("R58M1234567    usb     Pixel 7           Android 15")
else:
    fail("unexpected call: " + " ".join(ARGS))
