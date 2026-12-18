#!/usr/bin/env python3
"""A stand-in for adb in the native tests: logs every call to $FAKE_ADB_LOG and answers the commands native.lldb and
native.lldb_stop send. com.example.release plays a release build (run-as refuses it). $FAKE_ADB_FAIL names an adb
command (push, forward, ...) that fails, for the tests of a setup that stops half way."""
import os
import sys

args = sys.argv[1:]
log = os.environ.get("FAKE_ADB_LOG")
if log:
    with open(log, "a") as f:
        f.write(" ".join(args) + "\n")
if args[:1] == ["version"]:
    print("Android Debug Bridge version 1.0.41 (fake)")
    sys.exit(0)
if args[:1] == ["-s"]:
    args = args[2:]
if args[:1] == [os.environ.get("FAKE_ADB_FAIL")]:
    print(f"adb: error: {args[0]} failed (fake)", file=sys.stderr)
    sys.exit(1)
if args[:1] == ["push"]:
    print("1 file pushed")
    sys.exit(0)
if args[:1] != ["shell"]:
    sys.exit(0)
cmd = " ".join(args[1:])
if cmd == "getprop ro.product.cpu.abi":
    print("arm64-v8a")
elif cmd.startswith("run-as com.example.release"):
    print("run-as: package not debuggable: com.example.release", file=sys.stderr)
    sys.exit(1)
elif cmd.startswith("run-as ") and cmd.endswith(" id"):
    print("uid=10123(u0_a123) gid=10123(u0_a123) groups=10123(u0_a123)")
elif cmd.endswith("pidof lldb-server"):
    print("4242")
elif cmd.startswith("pidof "):
    print("12345")
sys.exit(0)
