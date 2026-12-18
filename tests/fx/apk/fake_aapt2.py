#!/usr/bin/env python3
# Stands in for aapt2 in test_fx_apk: `dump badging` prints what aapt2 prints for the synthetic sample.
import os
import sys

if os.environ.get("FAKE_TOOL_LOG"):
    with open(os.environ["FAKE_TOOL_LOG"], "a") as log:
        log.write("aapt2 " + " ".join(sys.argv[1:]) + "\n")
if sys.argv[1:2] == ["version"]:
    print("Android Asset Packaging Tool (aapt) 2.19-fake")
    sys.exit(0)
if sys.argv[1:3] != ["dump", "badging"]:
    print("fake aapt2: unsupported arguments", file=sys.stderr)
    sys.exit(1)
print("""package: name='com.example.app' versionCode='42' versionName='1.4.2' platformBuildVersionName='14' platformBuildVersionCode='34' compileSdkVersion='34' compileSdkVersionCodename='14'
minSdkVersion:'21'
targetSdkVersion:'30'
uses-permission: name='android.permission.INTERNET'
uses-permission: name='android.permission.CAMERA'
uses-permission: name='android.permission.WRITE_EXTERNAL_STORAGE' maxSdkVersion='28'
application-label:'Example'
application-label-pt:'Exemplo'
application: label='Example' icon='res/mipmap-anydpi-v26/ic_launcher.xml'
launchable-activity: name='com.example.app.MainActivity'  label='' icon=''
application-debuggable
feature-group: label=''
  uses-feature: name='android.hardware.faketouch'
supports-screens: 'small' 'normal' 'large' 'xlarge'
locales: '--_--' 'pt'
densities: '160' '240' '320'
native-code: 'arm64-v8a' 'armeabi-v7a'""")
