#!/usr/bin/env python3
# Stands in for unzip in test_fx_apk, for the second-reader path: -Z1 lists fixed names, -p prints a DEX header.
import os
import sys

args = sys.argv[1:]
if os.environ.get("FAKE_TOOL_LOG"):
    with open(os.environ["FAKE_TOOL_LOG"], "a") as log:
        log.write("unzip " + " ".join(args) + "\n")
if args[:1] == ["-v"]:
    print("UnZip 6.00-fake")
elif args[:1] == ["-Z1"]:
    print("AndroidManifest.xml\nclasses.dex\nlib/arm64-v8a/libflutter.so\nlib/arm64-v8a/libapp.so")
elif args[:1] == ["-p"] and args[-1] == "classes.dex":
    sys.stdout.buffer.write(b"dex\n038\x00" + bytes(104))
else:
    sys.exit(11)
