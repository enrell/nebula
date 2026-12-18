# Playbook: Android dynamic observation

## Purpose

Observe an in-scope app running in a controlled lab: what it sends and to whom, what it logs, what it stores and
which APIs it calls. Follows the OWASP MASTG dynamic techniques (installing apps, monitoring system logs, setting up
an interception proxy, accessing app data directories, method tracing) as observation, and NIST SP 800-101 for
logical acquisition from examiner-controlled devices. Never bypass pinning, root, emulator or debugger detection.

## Prerequisites

- `case_info`: `summary.authorized` true; the package in `scope.targets.packages`; `lab_devices` true for emulators
  (serials `emulator-<port>`), or the device serial in `scope.targets.devices`.
- The APK as evidence (its id), and its static triage when available (package, version, ABIs, network config).
- Tools: `toolkit_doctor category=android`, `toolkit_doctor category=emulation` and
  `toolkit_doctor category=instrumentation` (adb, emulator, an Android system image, frida). KVM for usable emulator
  speed.
- Coordination with the network examiner for the proxy and the pcap.

## Steps

1. **Lab.** `emulator_list` shows the AVDs and the installed system images. Create a fresh AVD for the case rather
   than reusing one with history:
   `emulator_create name=case-lab image="system-images;android-33;google_apis;x86_64"` (google_apis images allow adb
   root on the lab emulator; Play images do not; Android 14 and later keep system CAs where `android_install_ca`
   cannot put one). A missing image is not downloaded: the answer names the sdkmanager command for the human
   examiner. Start it in a pane: `emulator_start avd=case-lab` (`wipe=true` for a clean start; `headless=true` runs it
   without a window or a pane, its output in the session folder's `emulator.log`). Agree with the network examiner on
   the network now, it cannot be changed later:
   - `network=none` (the default): the guest has no network at all.
   - `network=proxy proxy=127.0.0.1:8080`: the guest's HTTP and HTTPS go through the proxy; the proxy is this machine
     or a host in the scope. Name resolution and other protocols still use the emulator's own network.
   - `network=full`: the guest reaches every network this machine reaches. Only when the work needs it and the
     authorization is in force; the call records it.
   `tcpdump=true` writes the guest's traffic to `capture.pcap` in the session folder. Recent emulators carry Wi-Fi
   through netsim, outside that capture: nebula starts the emulator with netsim's Wi-Fi packet stream off, so the guest
   uses the network the capture sees. The emulator also starts without metrics or crash reports, and its update check
   goes nowhere. The answer gives the serial, the session folder and the lab record: the AVD's `config.ini` SHA-256,
   the system image and its revision, the emulator's revision and the network flags used (also in the session
   folder's `emulator.json`). The Android emulator is QEMU-based; a raw QEMU guest (`qemu_start`) is for other images,
   such as an AOSP or Android-x86 build the client supplies: it boots a raw image or a qcow2 that stands alone (no
   backing file, no data file; other formats are refused, convert them in a derived artifact first), takes extra
   arguments from an allowlist, and has no network unless `network=user`, which needs the authorization in force.
2. **Device record.** `android_devices` gives the serial (`emulator-5554`), the build fingerprint, the Android
   version and SDK, the ABIs, the SELinux mode and the device clock's offset from this machine. Write them in
   `notes/lab.md`. Further read-only checks go through `android_shell`, whose output is kept as evidence:
   `android_shell serial=emulator-5554 command="settings get global http_proxy"`. Credentials in a command (curl
   `-u`, `-H 'Authorization: ...'`, URL query tokens) reach the device as written and are masked in the answer, the
   custody log and the record; the evidence file keeps what the device printed, all of it, while the answer carries
   the first 64 KB and says when it was cut (`truncated`). `android_shell` keeps to the scope:
   - Paths are resolved on the device, as the command's identity (`su 0`, `run-as`), and the scope rules apply to
     where they lead: a link into another app's data, the keystore or the accounts is refused. Names that reach files
     under another name (`/proc/<pid>/root`, `/proc/<pid>/cwd`, `/data_mirror`, `/mnt/expand`) are refused outright,
     and so are the system's records of every app (`/data/system`, `/data/misc/profiles`, `/data/anr`).
   - Commands that list or dump every app are refused: `pm list packages` (use `android_packages`), `logcat` (use
     `android_logcat`), `bugreport`, `dumpsys` without a service, and per-app services (`dumpsys package`, `meminfo`,
     `activity`, `appops`...) without an in-scope package. Other services' dumps name apps too; for device facts use
     `getprop`, `wm size` or `settings get`.
   - Intents name their target: `am start` and `am broadcast` need `-n <package>/<class>` or `-p <package>` of an
     in-scope app. `content` needs its `content://` URI written out, and its authority must belong to an in-scope
     app's provider. `service call` is refused.
   A refusal says what was refused and why; if the work needs more, ask the lead to check the authorization.
3. **Install from evidence.** `android_install serial=emulator-5554 evidence=E-0001` (a base and its splits:
   `evidence=E-0001,E-0002`), so the installed bytes are the hashed ones. Confirm:
   `android_packages serial=emulator-5554 filter=com.example.app` shows the package and version code.
4. **Traffic.** With the network examiner (playbook network-capture):
   - `proxy_start`, `proxy_ca` (record the fingerprint), the emulator started with `proxy=127.0.0.1:8080`, then
     `android_install_ca serial=emulator-5554` on the lab emulator only: it pushes the CA and returns the steps to
     add it to the user store (`system=true` puts it in the system store of an emulator started with
     `writable_system=true`, Android 13 and older).
   - Apps targeting API 24 or later trust user-installed CAs only when their network security config allows it, and
     pinned hosts refuse the proxy whatever the store. A refused connection is a fact: record the host and the error.
   - When traffic cannot be observed through the proxy, use the observation script that logs requests inside the app's
     HTTP library: `frida_run device=emulator-5554 package=com.example.app script=observe-http`. It logs method, URL
     and header names; `params={"values": true}` adds header values, which only the evidence keeps in clear. Or ask
     the lead to request a client test build that trusts user CAs. Never disable or bypass pinning.
   Which components the app exports, which are enabled and which permission guards each, without starting any:
   `android_components serial=emulator-5554 package=com.example.app` (`components=[".MainActivity"]` for some). The
   user's setting decides over the manifest; the package manager's answers are kept as one evidence item.
5. **Walk through.** Start the app and use it with the test account, one feature at a time. For each step that
   matters: `android_screenshot serial=emulator-5554` (evidence) and
   `timeline_add time=<UTC, with Z> description="Opened Settings > Account" kind=user source=<screenshot id>`.
6. **Logs.** `android_logcat serial=emulator-5554 package=com.example.app` keeps the app's log as it is in the
   device's buffers (the app must be running); take it after each part of the walk-through. A live capture runs for
   `seconds=` (up to 600) while the human examiner uses the app. Note the time span it covers.
7. **Runtime observation.** `frida_devices`; `frida_server serial=emulator-5554` says which frida-server build the
   device needs (nothing is downloaded); with the file the human examiner supplies,
   `frida_server serial=emulator-5554 path=<frida-server file>` pushes and starts it on the lab emulator.
   `frida_ps device=emulator-5554 in_scope_only=true` lists the apps; `frida_scripts` lists the built-in observation
   scripts (enumerate-classes, enumerate-modules, observe-http, trace-java, trace-native), what each logs and its
   parameters.
   - `frida_run device=emulator-5554 package=com.example.app script=observe-http`: runs a script in a pane (spawn by
     default, `mode=attach` for a running app); the exact script, its parameters and the session log go into a
     derived artifact. Parameters are a JSON object:
     `frida_run device=emulator-5554 package=com.example.app script=trace-java params={"classes": ["com.example.net.*"]}`.
   - `frida_trace device=emulator-5554 package=com.example.app java="com.example.*!*login*"`: traces chosen Java
     methods (`java`) or native functions (`native`, limited to `modules` when given).
   When a session has shown what you needed, end it with
   `frida_stop session=frida summary="observe-http, login and sync, 14:10-14:22Z"` (`session=frida-trace` for a
   trace): it quits frida in its pane, acquires the log as evidence, leaves a masked copy in the session folder,
   writes a summary and seals the artifact. Do not type `exit` in frida's pane first: `frida_stop` sends its own,
   and a second one would close the pane's shell.
8. **App data.** After the walk-through, extract what the app stored (MASVS-STORAGE), each pull one tar evidence item:
   - Debuggable builds: `android_pull serial=emulator-5554 path=/data/data/com.example.app as=run-as` (always as
     `run-as --user <n>`; on Android 6 and older only user 0).
   - The lab emulator with adb root: `android_pull serial=emulator-5554 path=/data/data/com.example.app as=root`.
   - External storage: `android_pull serial=emulator-5554 path=/sdcard/Android/data/com.example.app`. Shared storage
     does not tell letter case apart, so this is refused while an out-of-scope app whose name differs only in case
     (`com.Example.App`) is installed; tell the lead, who can ask for it to be added to the scope.
   The path is resolved on the device first, as the identity that reads it, and the archive is of where it leads
   (`resolved_path` in the answer and the evidence record): `/sdcard/Download` is archived as
   `/storage/emulated/0/Download`, and a link into another app's data is refused.
   Pulled files are evidence. Open a database only in a copy, in an artifact you open for it:
   `derived_begin kind=app-db inputs=E-0012 tool=sqlite3 tool_version="<sqlite3 --version>" command="tar -xf <E-0012 file> -C <dir>/pulled; cp -r <dir>/pulled <dir>/work; sqlite3 <dir>/work/<db> .dump > <dir>/dump.sql"`.
   (`<dir>` is the folder `derived_begin` returns; `evidence_get id=E-0012` gives the tar's path.) Extract the
   database with its `-wal` and `-shm` files and leave
   that extraction as it is: opening a database can apply its write-ahead log, so you query the second copy. Then
   `derived_seal id=<D> summary="<what was read>"`, or `derived_fail id=<D> reason="<what failed>"`.
9. **APK from a device.** When the installed build is the evidence (it may differ from the client's file):
   `android_pull_apk serial=<serial> package=com.example.app` pulls the base and every split with their hashes, and
   keeps `dumpsys package` as evidence of the install.
10. **Wind down.** `proxy_stop`; `derived_list` and seal anything still open; `emulator_stop serial=emulator-5554`.
    It waits until the emulator has left adb's list and its capture has stopped growing (`wait=60` for a slow one),
    then acquires the pcap and seals the session folder. If the emulator does not stop, nothing is sealed: the session
    stays open, the failure is recorded, and a later `emulator_stop` finishes. A pcap that holds a header and no packet
    is not acquired: the session folder is failed with the reason, and the answer warns about it. A case stops only the
    emulators it started, or one whose serial its scope lists. After the authorization has ended, `emulator_stop` still
    runs, as cleanup: it stops the emulator and acquires nothing; the capture stays in a failed session folder. Keep
    the AVD until the case closes and write its configuration in `notes/lab.md`.
11. **Findings and hand-off.** Findings with device, build, script and step ids; hand traffic to network, endpoints
    to web, code questions to mobile-static. Close your task with the ids.

## Record

- AVD name and its `config.ini` SHA-256, system image and its revision, Android version and API level, emulator
  revision, the network mode and its flags (all in `emulator_start`'s answer and `emulator.json`), Frida version.
- Device build fingerprint and clock offset from UTC at the start of each session.
- Installed package, version code, signing certificate SHA-256, installed from which evidence id.
- Proxy CA fingerprint and where it was installed; each Frida script by name and SHA-256.
- Evidence ids of logcat captures, screenshots, pulls and the pcap; derived ids of Frida sessions, database copies and
  the proxy capture, with their time windows.

## Pitfalls

- A personal or production device: never. Only lab emulators and devices listed in the scope.
- Emulator detection, root detection, Play Integrity checks: the app may behave differently or refuse to run. Record
  it as a fact and a limitation; do not evade it.
- Frida on a non-rooted device needs the app repackaged with a gadget: that is modification, and it is not done.
- ABI: apps with only arm64 native libraries may not run on an x86_64 image without translation; note the image used.
- Logcat is shared by the whole device: filter by package or pid, and say so.
- Package names are case-sensitive: `com.Example.App` is another app than `com.example.app`, and the tools refuse
  the one the scope does not name.
- Reused AVDs and snapshots carry data from earlier sessions; start fresh or wipe, and record which.
- A pcap with only its header: the traffic went around the capture (netsim's Wi-Fi on an emulator whose flags nebula
  could not set). Record it as a limitation and use the proxy's capture.
- Real accounts and personal data: use the test accounts only; mask what you quote.
- SQLite databases open with a journal and may change when read: examine derived copies, never the pulled original.
