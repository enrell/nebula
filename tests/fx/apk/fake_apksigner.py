#!/usr/bin/env python3
# Stands in for apksigner in test_fx_apk: the sample "verifies" with v1, v2 and v3 and a debug certificate.
# The output follows apksigner 0.9 (build-tools 37): one "V3.0 Signer:" block per scheme.
import os
import sys

if os.environ.get("FAKE_TOOL_LOG"):
    with open(os.environ["FAKE_TOOL_LOG"], "a") as log:
        log.write("apksigner " + " ".join(sys.argv[1:]) + "\n")
if sys.argv[1:2] == ["--version"]:
    print("0.9-fake")
    sys.exit(0)
if sys.argv[1:2] != ["verify"]:
    sys.exit(2)
print("""Verifies
Verified using v1 scheme (JAR signing): true
Verified using v2 scheme (APK Signature Scheme v2): true
Verified using v3 scheme (APK Signature Scheme v3): true
Verified using v3.1 scheme (APK Signature Scheme v3.1): false
Verified using v3.2 scheme (APK Signature Scheme v3.2): false
Verified using v4 scheme (APK Signature Scheme v4): false
Verified for SourceStamp: false
Number of signers: 1
V3.0 Signer: certificate DN: C=US, O=Android, CN=Android Debug
V3.0 Signer: certificate SHA-256 digest: 2f1c0e1d7a3b4c5d6e7f8091a2b3c4d5e6f708192a3b4c5d6e7f8091a2b3c4d5
V3.0 Signer: certificate SHA-1 digest: 0a1b2c3d4e5f60718293a4b5c6d7e8f901234567
V3.0 Signer: certificate MD5 digest: 00112233445566778899aabbccddeeff
V3.0 Signer: key algorithm: RSA
V3.0 Signer: key size (bits): 2048
V3.0 Signer: public key SHA-256 digest: aa11bb22cc33dd44ee55ff6600112233445566778899aabbccddeeff00112233
WARNING: META-INF/com/android/build/gradle/app-metadata.properties not protected by signature. Unauthorized modifications to this JAR entry will not be detected. Delete or move the entry outside of META-INF/.""")
