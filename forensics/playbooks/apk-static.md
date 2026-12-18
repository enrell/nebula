# Playbook: APK static examination

## Purpose

Establish what an Android app is and what its code is built to do, without running it: identity and signatures,
manifest, resources, decompiled code, strings, native libraries. Follows the OWASP MASTG static techniques (obtaining
and exploring the app package, reviewing the manifest, decompiling, retrieving strings) and maps results to MASVS v2.

## Prerequisites

- The APK as evidence: `evidence_add path=<app.apk> source="<who supplied it>" method=handover description="<app and version>"`
  for a client file, or `android_pull_apk serial=<serial> package=<package>` by the mobile dynamic examiner for an
  installed app. Split APKs (base plus config splits, XAPK, APKS) are acquired as a set: every part is evidence.
- The package in `scope.targets.packages` (static work on a file touches no target, but the case must justify it).
- Tools: `toolkit_doctor category=android` (apktool, jadx, Java, apksigner, aapt2); a `broken` tool is there but
  cannot run. The manifest and strings steps do not need apktool: without it they read nebula's own decode.

## Steps

1. **Triage.** `apk_triage evidence=E-0001`: package, version name and code, min and target SDK, signing scheme and
   certificates (SHA-256), native ABIs, sizes, packer and obfuscation indicators. Compare the package with the scope
   and the certificate with any the client supplied.
2. **Manifest.** `apk_manifest evidence=E-0001`: permissions (dangerous ones first), exported activities, services,
   receivers and providers with their intent filters and permissions, deep links and app links, `debuggable`,
   `allowBackup`, `usesCleartextTraffic`, `networkSecurityConfig` (and the XML it points to). It reads an apktool
   decode that ended without an error; when apktool is not installed, cannot run, or failed on this APK, it reads
   nebula's own decode instead, and `decoder` and `decoder_note` in the result (and in `manifest.md`) say which and
   why. Cite the decode the result names in `decoded_from`.
3. **Decode.** `apk_decode evidence=E-0001`: resources and smali (apktool; `smali=false` for resources only, faster).
   Read `res/xml/network_security_config.xml`, string resources and assets (configs, certificates, embedded web
   content). `apk_decode evidence=E-0001 decoder=nebula` decodes with nebula's own readers, no tool needed (derived
   kind `apk-decode`, folder `decoded/`): the manifest and `res/xml` files as text XML, `res/values*/` from
   `resources.arsc`, `res/raw` files, and each DEX file's string table as `dex/<entry>.txt` (line N is string N-1).
   It reads attributes the way Android does, by resource id: an attribute written as `unread:name` is one Android
   does not take as an `android:` attribute, and `decode.json` lists what did not add up. Assets stay in the archive.
4. **Decompile.** `apk_decompile evidence=E-0001`: Java or Kotlin sources (jadx; `deobf=true` renames obfuscated
   identifiers). Note decompilation errors: methods jadx could not decompile are read in smali.

   Each step reuses an earlier artifact made from the same APK the same way (`reused: true`), and `force=true` does
   the work again (after a tool upgrade, for example). When apktool or jadx runs and fails, the step leaves a `failed`
   artifact with the reason and the tool's output; nothing reuses it. An apktool run that exits with an error is
   failed even when it wrote a manifest: it stops at the first exception and can leave out whole parts (resources,
   code). apk_manifest and apk_strings then read nebula's own decode and do not run that apktool on that APK again;
   `apk_decode evidence=E-0001 force=true` tries it again. A tool that is installed but cannot run stops apk_decode
   and apk_decompile before anything is written; the error says how to reinstall it (tell the lead). Links a decoder
   leaves in its output are not followed, and the case records them as links.
5. **Strings and secrets.** `apk_strings evidence=E-0001`: URLs, endpoints, hosts, IPs, and secret-looking values
   (masked, with a keyed fingerprint, HMAC-SHA256 under the case's key, to correlate the same value across files
   without repeating it; never a plain hash), each with file and line. `libraries=true` also reads well-known library
   packages. `code_source` says what code was read: jadx sources, else smali, else (with nebula's own decode) the DEX
   string tables, where a hit's line is the string's index plus one and libraries cannot be left out.
   `resources_source` names the decode; with nebula's, assets are read from the archive and cited as
   `E-0001!/assets/<file>`.
6. **Read the code that matters** (search the derived trees, cite file and line):
   - Network: HTTP clients and base URLs, interceptors, certificate pinning configuration (record presence and hosts).
   - WebViews: JavaScript enabled, JavaScript interfaces, file access, URLs loaded (MASVS-PLATFORM-2).
   - Storage: SharedPreferences, SQLite and Room, files, external storage, what is written where (MASVS-STORAGE).
   - Crypto: Cipher, MessageDigest, KeyStore use, hardcoded keys or IVs (MASVS-CRYPTO).
   - Auth: token handling, refresh, biometric prompts (MASVS-AUTH).
   - IPC: exported component handlers, deep-link parsing, PendingIntents, content providers (MASVS-PLATFORM-1).
   - Third parties: analytics, ads and tracking SDKs and their versions (MASVS-PRIVACY, MASVS-CODE-3).
   - Protections: root, emulator, debugger and tamper checks, obfuscation (MASVS-RESILIENCE): document only.
7. **Native libraries.** `apk_extract evidence=E-0001 entries=lib/*/*.so`: each library becomes evidence of its own,
   a child of the APK (source `E-0001!/lib/arm64-v8a/libfoo.so`), with its size and CRC-32 checked; the answer's
   `extracted` list gives their ids. Every call also writes a listing (derived kind `apk-extract`: `extract.json`,
   `extract.tsv`) of what was extracted, refused (unsafe names, entries that overlap another or point outside the
   archive) and failed (CRC mismatch, not stored), and each extracted evidence names it in `listing`. One call writes
   at most 200 entries and `max_bytes` (2 GiB by default) and stops while the case's disk has less than 256 MiB free;
   `next` says how to go on. Data hidden under a directory entry (`assets/x/`, reported by the triage) is extracted
   only by that exact name. Then, for each library that matters,
   `native_triage evidence=<an id from extracted>`, and
   `native_yara rules=<rule file or folder> target=<the library's id>` with a named rule set. Deep native work goes to
   the native examiner as a task.
8. **Write up.** `notes/apk-<versionCode>.md`: identity, permissions, components, endpoints, libraries with versions,
   protections present, open questions for runtime.
9. **Findings.** One claim each, with the MASVS control, the APK id, the derived ids and the file and line, for example
   `finding_add title="Backups include app data (allowBackup=true)" category=MASVS-STORAGE-2 evidence=E-0001,D-0003 severity=low confidence=high steps=["apk_manifest evidence=E-0001", "D-0003 manifest.md: application allowBackup=true (AndroidManifest.xml)"] summary="<the claim and what supports it>"`.
10. **Hand off.** Endpoints to web or network, runtime questions to mobile-dynamic, native questions to native, each as a
    task with ids (`task_add role=mobile-dynamic title="Check at runtime where the session token is stored" detail="E-0001; D-0004 shows SharedPreferences writes in AuthStore"`).
    Close your task with the ids you produced.

## Record

- The APK's evidence id, SHA-256, version code and signing certificate SHA-256.
- Derived ids of triage, manifest, decode, decompile, strings and native triage, with the tool versions they carry.
- The file and line (decompiled and smali) for every claim.

## Pitfalls

- Treating decompiled Java as the source: it is an approximation. Confirm decisive claims in smali.
- Missing code: split APKs, dynamically loaded dex, code in assets or downloaded at runtime. Say what static analysis
  cannot see.
- Reading nebula's own decode as if it were apktool's: it has no smali and no assets folder, and the DEX string
  tables hold every class's constants, libraries included. Say in the note which decode a claim comes from.
- Copying names from the APK into notes and findings as they are: entry names and values can hold line breaks and
  Markdown. The listings and reports escape them (`\n`, `\t`, `\xHH`); quote them escaped.
- Calling every key-shaped string a leak: Google API keys restricted to the package and Firebase project ids are
  public identifiers by design; say what the value is and what it allows, from evidence.
- Multiple configurations: build flavours, feature flags and remote config change behaviour; static presence is not
  runtime use.
- Repackaging, re-signing or patching the app to make it debuggable or to remove a check: forbidden. Ask the lead for
  a client test build instead.
- Obfuscated names: refer to classes by their obfuscated name and the derived file, not by a guessed name.
