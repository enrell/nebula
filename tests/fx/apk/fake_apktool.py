#!/usr/bin/env python3
# Stands in for apktool in test_fx_apk: `d ... -o OUT FILE` copies the decoded fixture folder ($FAKE_APK_FIXTURES/decoded)
# to OUT; with -s (no smali) it leaves classes.dex instead of the smali folders, as apktool does. With
# $FAKE_APKTOOL_LINK_TO set (a folder outside the case), it also plants symbolic links into that folder in the output,
# the way a decoder bug or a hostile package could: a file link in res/raw and assets, a folder link as a smali folder,
# and the whole unknown/ folder as a link. Nothing may be read through them. With $FAKE_APKTOOL_MANIFEST_LINK set (a
# file), AndroidManifest.xml is a link to it instead of a file. With $FAKE_APKTOOL_EXIT set (a code), it stops the way
# apktool does on an exception after the manifest: res/ is left out, a stack trace goes to stderr (naming a jar in a
# folder outside the case), and it exits with that code.
import os
import shutil
import sys

args = sys.argv[1:]
if os.environ.get("FAKE_TOOL_LOG"):
    with open(os.environ["FAKE_TOOL_LOG"], "a") as log:
        log.write("apktool " + " ".join(args) + "\n")
if args[:1] in (["--version"], ["-version"]):
    print("2.9.3-fake")
    sys.exit(0)
if not args or args[0] != "d" or "-o" not in args:
    print("fake apktool: unsupported arguments", file=sys.stderr)
    sys.exit(1)
out = args[args.index("-o") + 1]
src = os.path.join(os.environ["FAKE_APK_FIXTURES"], "decoded")
no_src = "-s" in args
ignore = shutil.ignore_patterns("smali*") if no_src else None
shutil.copytree(src, out, ignore=ignore, dirs_exist_ok="-f" in args)
if no_src:
    with open(os.path.join(out, "classes.dex"), "wb") as f:
        f.write(b"dex\n035\x00" + bytes(104))
outside = os.environ.get("FAKE_APKTOOL_LINK_TO")
if outside:
    os.symlink(os.path.join(outside, "notes.txt"), os.path.join(out, "res", "raw", "linked.txt"))
    os.symlink(os.path.join(outside, "notes.txt"), os.path.join(out, "assets", "linked.json"))
    os.symlink(outside, os.path.join(out, "unknown"))
    if not no_src:
        os.symlink(outside, os.path.join(out, "smali_classes9"))
manifest_link = os.environ.get("FAKE_APKTOOL_MANIFEST_LINK")
if manifest_link:
    os.remove(os.path.join(out, "AndroidManifest.xml"))
    os.symlink(manifest_link, os.path.join(out, "AndroidManifest.xml"))
code = os.environ.get("FAKE_APKTOOL_EXIT")
if code:
    shutil.rmtree(os.path.join(out, "res"), ignore_errors=True)
    print("I: Decoding AndroidManifest.xml with resources...")
    print("Exception in thread \"main\" brut.androlib.exceptions.AndrolibException: Could not decode arsc file\n"
          "\tat brut.androlib.res.decoder.ARSCDecoder.decode(/home/someone/private-client/apktool.jar:59)", file=sys.stderr)
    sys.exit(int(code))
print("I: Using Apktool 2.9.3-fake on " + os.path.basename(args[-1]))
print("I: Decoding AndroidManifest.xml with resources...")
print("I: Copying original files...")
