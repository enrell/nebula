#!/usr/bin/env python3
# Stands in for jadx in test_fx_apk: writes two Java sources (one app class, one library class) under -d OUT and
# reports two decompilation errors the way jadx does. With $FAKE_JADX_LINK_TO set (a folder outside the case), it also
# leaves a folder link to it among the sources; nothing may be read through it.
import os
import sys

args = sys.argv[1:]
if os.environ.get("FAKE_TOOL_LOG"):
    with open(os.environ["FAKE_TOOL_LOG"], "a") as log:
        log.write("jadx " + " ".join(args) + "\n")
if args[:1] == ["--version"]:
    print("1.5.1-fake")
    sys.exit(0)
if "-d" not in args:
    sys.exit(1)
out = args[args.index("-d") + 1]
app = os.path.join(out, "sources", "com", "example", "app")
lib = os.path.join(out, "sources", "okhttp3")
os.makedirs(app)
os.makedirs(lib)
os.makedirs(os.path.join(out, "resources"))
with open(os.path.join(app, "MainActivity.java"), "w") as f:
    f.write("""package com.example.app;

public class MainActivity {
    static final String BASE = "https://api.example.com/v1/";
    static final String AWS = "AKIAIOSFODNN7EXAMPLE";

    void open(long id) {
        http.get("/api/v1/users/" + id);
    }
}
""")
with open(os.path.join(app, "App.java"), "w") as f:
    f.write("package com.example.app;\n\npublic class App {}\n")
with open(os.path.join(lib, "OkHttpClient.java"), "w") as f:
    f.write('package okhttp3;\n\npublic final class OkHttpClient {\n    static final String DOCS = "https://square.github.io/okhttp/";\n}\n')
with open(os.path.join(out, "resources", "AndroidManifest.xml"), "w") as f:
    f.write("<manifest/>\n")
if os.environ.get("FAKE_JADX_LINK_TO"):
    os.symlink(os.environ["FAKE_JADX_LINK_TO"], os.path.join(out, "sources", "linked"))
print("INFO  - loading ...")
print("INFO  - processing ...")
print("ERROR - finished with errors, count: 2")
