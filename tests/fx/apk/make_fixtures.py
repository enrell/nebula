#!/usr/bin/env python3
"""Builds the synthetic APKs test_fx_apk reads (sample.apk, evil.apk, leaky.apk) next to this script.

They are committed, so the test needs no Python; run this again only to change them (name the ones to rebuild, e.g.
`make_fixtures.py leaky`: another zlib may compress the others differently, and the test checks compressed sizes).
Everything in them is made up: no real code, keys or certificates.

sample.apk: two DEX headers (035, 039), Flutter and React Native (Hermes) indicators, a Cordova web folder, a
Kotlin marker, a protector library name, v1 signature files, build metadata, entries stored and deflated (fixed,
dynamic and stored deflate blocks), and an APK Signing Block naming the v2 and v3 schemes before the central directory.

evil.apk: entry names that climb out of the archive or are absolute, a duplicate name and one ordinary library.

leaky.apk: credentials where the packager's text ends up in apk.triage's results: a ZIP comment with a repository URL
carrying a token, build metadata with a named token, and a version-control record whose remote URL holds a password.

decodable.apk: a small app built the way real ones are (aapt2 compile and link against android.jar, javac and d8), so
nebula's own readers (binary XML, resources.arsc, DEX string tables) have real output to decode: a manifest with
exported components, deep links, meta-data holding credentials, a FileProvider, a network security config, strings in
two configurations, bools, arrays, a raw file, an asset and code constants. Unsigned (nothing reads a signature from
it). Building it needs the Android SDK (ANDROID_HOME or ~/Android/Sdk: build-tools and a platform) and a JDK; the test
does not, since the APK is committed.
"""
import os
import shutil
import subprocess
import tempfile
import random
import struct
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXED_TIME = (2026, 12, 1, 10, 30, 0)


def entry(zf, name, data, compress=True):
    info = zipfile.ZipInfo(name, FIXED_TIME)
    info.compress_type = zipfile.ZIP_DEFLATED if compress else zipfile.ZIP_STORED
    info.external_attr = 0o644 << 16
    zf.writestr(info, data, compresslevel=9)


def add_signing_block(path, pairs):
    """Puts an APK Signing Block (pairs of id and value) between the last entry and the central directory."""
    data = bytearray(path.read_bytes())
    eocd = data.rfind(b"PK\x05\x06")
    cd_offset = struct.unpack_from("<I", data, eocd + 16)[0]
    body = b"".join(struct.pack("<QI", 4 + len(value), pid) + value for pid, value in pairs)
    size = len(body) + 8 + 16
    block = struct.pack("<Q", size) + body + struct.pack("<Q", size) + b"APK Sig Block 42"
    data[cd_offset:cd_offset] = block
    eocd += len(block)
    struct.pack_into("<I", data, eocd + 16, cd_offset + len(block))
    path.write_bytes(bytes(data))


def dex_header(version, file_size, strings=0, types=0, methods=0, classes=0):
    """The 112-byte DEX header: magic, checksum, signature, sizes and the id table counts."""
    h = b"dex\n" + version + b"\x00" + bytes(4) + bytes(20)
    h += struct.pack("<III", file_size, 0x70, 0x12345678) + bytes(12)
    for count in (strings, types, 0, 0, methods, classes):
        h += struct.pack("<II", count, 0)
    return h + bytes(8)


def sample():
    rnd = random.Random(1234)
    html = "".join(f"<div class='row' id='r{i}'><a href='https://app.example.com/item/{i}'>item {i}</a></div>\n" for i in range(120))
    path = HERE / "sample.apk"
    with zipfile.ZipFile(path, "w") as zf:
        entry(zf, "AndroidManifest.xml", b"\x03\x00\x08\x00" + bytes(60))
        entry(zf, "classes.dex", dex_header(b"035", 368, strings=900, types=120, methods=1234, classes=56) + b"code" * 64)
        entry(zf, "classes2.dex", dex_header(b"039", 4096, methods=7, classes=1), compress=False)   # claims more than it holds
        entry(zf, "resources.arsc", b"\x02\x00\x0c\x00" + bytes(28), compress=False)
        entry(zf, "lib/arm64-v8a/libflutter.so", b"\x7fELF\x02\x01\x01" + bytes(57) + b"flutter engine")
        entry(zf, "lib/arm64-v8a/libapp.so", b"\x7fELF\x02\x01\x01" + bytes(57) + b"dart snapshot")
        entry(zf, "lib/arm64-v8a/libjiagu_a64.so", b"\x7fELF\x02\x01\x01" + bytes(57))
        entry(zf, "lib/armeabi-v7a/libapp.so", b"\x7fELF\x01\x01\x01" + bytes(45) + b"dart snapshot")
        entry(zf, "assets/index.android.bundle", bytes.fromhex("c61fbc03c103191f") + struct.pack("<I", 96) + bytes(52))
        entry(zf, "assets/www/cordova.js", b"// cordova\nvar PLATFORM_VERSION_BUILD_LABEL = '12.0.0';\n")
        entry(zf, "assets/www/index.html", html.encode())
        entry(zf, "assets/payload.bin", bytes(rnd.getrandbits(8) for _ in range(1500)))
        entry(zf, "assets/certs/backend.pem", b"-----BEGIN CERTIFICATE-----\nMIIBfake\n-----END CERTIFICATE-----\n")
        entry(zf, "res/raw/extra_ca.pem", b"-----BEGIN CERTIFICATE-----\nMIIBfake2\n-----END CERTIFICATE-----\n")
        entry(zf, "kotlin/kotlin.kotlin_builtins", b"kotlin")
        entry(zf, "META-INF/com/android/build/gradle/app-metadata.properties",
              b"appMetadataVersion=1.1\nandroidGradlePluginVersion=8.7.3\n")
        entry(zf, "META-INF/MANIFEST.MF", b"Manifest-Version: 1.0\r\nCreated-By: test\r\n\r\n")
        entry(zf, "META-INF/CERT.SF", b"Signature-Version: 1.0\r\n\r\n")
        entry(zf, "META-INF/CERT.RSA", b"\x30\x82\x01\x00" + bytes(16), compress=False)
    add_signing_block(path, [(0x7109871A, b"v2 signer (fake)"), (0xF05368C0, b"v3 signer (fake)"),
                             (0x42726577, bytes(12))])


def evil():
    path = HERE / "evil.apk"
    import warnings
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")   # the duplicate name is the point
        with zipfile.ZipFile(path, "w") as zf:
            entry(zf, "AndroidManifest.xml", b"\x03\x00\x08\x00" + bytes(12))
            entry(zf, "classes.dex", b"dex\n035\x00" + bytes(104))
            entry(zf, "classes.dex", b"dex\n035\x00" + bytes(100) + b"twin")
            entry(zf, "../evil", b"#!/bin/sh\necho escaped\n")
            entry(zf, "/etc/abs.so", b"absolute")
            entry(zf, "lib/arm64-v8a/libok.so", b"\x7fELF\x02\x01\x01" + bytes(9) + b"ok")


def leaky():
    path = HERE / "leaky.apk"
    with zipfile.ZipFile(path, "w") as zf:
        zf.comment = (b"built from https://ci-bot:ghp_LEAKY0123456789abcdefABCDEF012345678@git.example.com/app.git"
                      b"?access_token=abc123LeakyQueryValue")
        entry(zf, "AndroidManifest.xml", b"\x03\x00\x08\x00" + bytes(28))
        entry(zf, "classes.dex", dex_header(b"035", 112, classes=1))
        entry(zf, "META-INF/com/android/build/gradle/app-metadata.properties",
              b"appMetadataVersion=1.1\nandroidGradlePluginVersion=8.7.3\nuploadToken=Zq9LeakyT0kenValue123\n")
        entry(zf, "META-INF/version-control-info.textproto",
              b'repositories {\n  system: GIT\n  revision: "0123abcd"\n'
              b'  remote_url: "https://deploy:Hunter2LeakyPass@git.example.com/app.git"\n}\n')


DECODABLE_MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="com.example.decodable"
    android:versionCode="7" android:versionName="2.1.0">
    <uses-sdk android:minSdkVersion="23" android:targetSdkVersion="33" />
    <uses-permission android:name="android.permission.INTERNET" />
    <uses-permission android:name="android.permission.CAMERA" />
    <permission android:name="com.example.decodable.permission.SYNC" android:protectionLevel="normal" />
    <application android:label="@string/app_name" android:allowBackup="true" android:debuggable="true"
        android:networkSecurityConfig="@xml/network_security_config">
        <meta-data android:name="com.google.android.geo.API_KEY" android:value="AIzaSyDECODABLE-key-0123456789abcdefgh" />
        <meta-data android:name="com.example.HOOK" android:value="https://hooks.example.com/in?token=Zq9DecodableTok3n&amp;team=lab" />
        <meta-data android:name="com.example.FLAG" android:value="true" />
        <activity android:name=".MainActivity" android:exported="true">
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
        <activity android:name=".PayActivity" android:exported="true">
            <intent-filter>
                <action android:name="android.intent.action.VIEW" />
                <category android:name="android.intent.category.DEFAULT" />
                <category android:name="android.intent.category.BROWSABLE" />
                <data android:scheme="decodable" android:host="pay" />
            </intent-filter>
            <intent-filter android:autoVerify="true">
                <action android:name="android.intent.action.VIEW" />
                <category android:name="android.intent.category.DEFAULT" />
                <category android:name="android.intent.category.BROWSABLE" />
                <data android:scheme="https" android:host="app.example.com" android:pathPrefix="/pay" />
            </intent-filter>
        </activity>
        <service android:name=".SyncService" android:exported="true" android:permission="com.example.decodable.permission.SYNC" />
        <receiver android:name=".BootReceiver" android:exported="true">
            <intent-filter><action android:name="android.intent.action.BOOT_COMPLETED" /></intent-filter>
        </receiver>
        <provider android:name="androidx.core.content.FileProvider" android:authorities="com.example.decodable.files"
            android:exported="false" android:grantUriPermissions="true">
            <meta-data android:name="android.support.FILE_PROVIDER_PATHS" android:resource="@xml/file_paths" />
        </provider>
    </application>
</manifest>
"""

DECODABLE_RES = {
    "values/strings.xml": """<resources>
    <string name="app_name">Decodable</string>
    <string name="api_base">https://api.example.com/v2/</string>
    <string name="client_secret">s3cr3tDecodableValue9876xyz</string>
    <string name="quote">It\\'s \\"quoted\\" &amp; &lt;tagged&gt;</string>
</resources>
""",
    "values-pt/strings.xml": """<resources>
    <string name="app_name">Decodificável</string>
</resources>
""",
    "values/bools.xml": """<resources>
    <bool name="use_staging">true</bool>
</resources>
""",
    "values/arrays.xml": """<resources>
    <string-array name="mirrors">
        <item>https://mirror1.example.com/</item>
        <item>https://mirror2.example.com/</item>
    </string-array>
</resources>
""",
    "xml/network_security_config.xml": """<network-security-config>
    <base-config cleartextTrafficPermitted="false">
        <trust-anchors><certificates src="system" /><certificates src="user" /></trust-anchors>
    </base-config>
    <domain-config cleartextTrafficPermitted="true">
        <domain includeSubdomains="true">legacy.example.com</domain>
    </domain-config>
    <domain-config>
        <domain>api.example.com</domain>
        <pin-set expiration="2025-01-01">
            <pin digest="SHA-256">7HIpactkIAq2Y49orFOOQKurWxmmSFZhBCoQYcRhJ3Y=</pin>
            <pin digest="SHA-256">fwza0LRMXouZHRC8Ei+4PyuldPDcf3UKgO/04cDM1oE=</pin>
        </pin-set>
    </domain-config>
</network-security-config>
""",
    "xml/file_paths.xml": """<paths>
    <root-path name="root" path="" />
    <files-path name="files" path="shared/" />
</paths>
""",
    "raw/endpoints.txt": "primary https://raw.example.com/api\n",
}

DECODABLE_JAVA = {
    "com/example/decodable/MainActivity.java": """package com.example.decodable;

public class MainActivity extends android.app.Activity {
    static final String LOGIN = "https://code.example.com/api/v1/login";
    static final String USERS = "/api/v1/users/";
    static final String AWS = "AKIACODEEXAMPLE00001";

    @Override
    protected void onCreate(android.os.Bundle state) {
        super.onCreate(state);
        android.util.Log.i("decodable", LOGIN + USERS + AWS + getString(R.string.app_name));
    }
}
""",
    "com/example/decodable/R.java": """package com.example.decodable;

public final class R {
    public static final class string {
        public static int app_name = 0;
    }
}
""",
}


def decodable():
    sdk = Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or Path.home() / "Android/Sdk")
    build_tools = sorted((sdk / "build-tools").iterdir())[-1]
    platform = sorted((sdk / "platforms").iterdir())[-1] / "android.jar"
    path = HERE / "decodable.apk"
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "AndroidManifest.xml").write_text(DECODABLE_MANIFEST)
        for rel, text in DECODABLE_RES.items():
            (tmp / "res" / rel).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "res" / rel).write_text(text)
        subprocess.run([build_tools / "aapt2", "compile", "--dir", tmp / "res", "-o", tmp / "res.zip"], check=True)
        subprocess.run([build_tools / "aapt2", "link", "-I", platform, "--manifest", tmp / "AndroidManifest.xml", "-o", tmp / "linked.apk",
                        "--min-sdk-version", "23", "--target-sdk-version", "33", "--no-version-vectors", tmp / "res.zip"], check=True)
        for rel, text in DECODABLE_JAVA.items():
            (tmp / "src" / rel).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "src" / rel).write_text(text)
        (tmp / "classes").mkdir()
        subprocess.run(["javac", "--release", "8", "-nowarn", "-cp", platform, "-d", tmp / "classes"] + [tmp / "src" / rel for rel in DECODABLE_JAVA],
                       check=True, capture_output=True)
        subprocess.run([build_tools / "d8", "--min-api", "23", "--release", "--lib", platform, "--output", tmp] +
                       sorted((tmp / "classes").rglob("*.class")), check=True)
        # the linked resources, then code and assets, each entry with the same time
        with zipfile.ZipFile(tmp / "linked.apk") as linked, zipfile.ZipFile(path, "w") as zf:
            for info in linked.infolist():
                entry(zf, info.filename, linked.read(info), compress=info.compress_type != zipfile.ZIP_STORED)
            entry(zf, "classes.dex", (tmp / "classes.dex").read_bytes())
            entry(zf, "assets/config.json", b'{"endpoint": "https://assets.example.com/cfg", "aws": "AKIADECODABLE0000001"}\n')
            entry(zf, "kotlin/collections.kotlin_builtins", b"https://unknown.example.com/builtins\n")


FIXTURES = {"sample": sample, "evil": evil, "leaky": leaky, "decodable": decodable}

if __name__ == "__main__":
    names = sys.argv[1:] or list(FIXTURES)
    for name in names:
        FIXTURES[name]()
    print("wrote", ", ".join(str(HERE / (n + ".apk")) for n in names), file=sys.stderr)
