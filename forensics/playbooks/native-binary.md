# Playbook: native binary examination

## Purpose

Describe native code with addresses: what a library, executable or firmware image is, what it imports, exports and
carries, what the functions that matter compute, and how it behaves when it runs in a lab. Static first; dynamic only
inside a QEMU guest or the lab emulator. Never patch a binary or defeat a protection.

## Prerequisites

- The binary as evidence: `evidence_add path=<file> source=client method=handover description="<what it is>"` for a
  client file, or a library from an APK: `apk_extract evidence=E-0001 entries=lib/arm64-v8a/*.so` makes each one
  evidence of its own, a child of the APK.
- Tools: `toolkit_doctor category=native` (rizin, Ghidra, YARA, gdb, lldb, binwalk) and, for dynamic work,
  `toolkit_doctor category=emulation` (QEMU, the Android emulator). Tools run with `LC_ALL=C.UTF-8` and `TZ=UTC`, and
  each run's custody entry says so: their dates are UTC.
- Before dynamic work, `toolkit_clock` records this workstation's clock in custody (UTC time, time zone, NTP sync and
  its source), so the times of a session can be weighed. It never sets the clock.
- For runtime work on Android: an in-scope package, a debuggable build from the client, the lab emulator.

## Steps

1. **Triage.** `native_triage evidence=E-0007`: for ELF, nebula's own parser gives the architecture and ABI,
   sections and their entropy, imports, exports, symbols (stripped or not), linked libraries and hardening (PIE,
   RELRO, NX, stack protector, FORTIFY); other formats (PE, Mach-O, firmware) are identified by file(1), `rz-bin -I`,
   a binwalk signature scan and entropy by block. Also hashes, a strings summary and packer indicators. JNI exports
   (`Java_...`, `JNI_OnLoad`) tell which Java classes call in. The triage's `strings.txt` has credentials masked:
   `strings.masked` counts the values masked there, `strings.secrets` lists those a key-format rule names. Long lists
   are capped and very long names cut, with the totals kept (`jni_count`, `needed_count`, `sections_listed`). The
   last triage of the same evidence is reused only when this nebula version made it with the same tools and its
   `triage.json` still matches the artifact's manifest; otherwise it is done again and the result says why.
   `force=true` does it again anyway.
2. **Rules.** `native_yara rules=<rule file or folder> target=E-0007` (a derived id scans that artifact's folder):
   record the rule set's name, source and version with the matches. `rules=` is a `.yar` or `.yara` file or a folder
   of them (keep the case's own in `notes/rules/`); anything in a case's `.nebula` folder, other files and links that
   lead out of the folder are refused. A match is an indicator, not a conclusion. Scan the evidence or a decoded
   artifact, never a triage folder: its `strings.txt` is masked, so rules for secrets would miss them there. A matched
   string the credential rules flag (a key format, `password=...`, an Authorization or Cookie value, a URL's user
   info), as text, hex or UTF-16, comes back masked whole. A scan that does not run to its end (yara's error, its
   30-minute limit, a signal) is kept as a failed artifact marked incomplete, with the matches it printed before it
   stopped: never cite it as a scan of the whole target; find out why and scan again.
3. **Static analysis.**
   - `native_rizin evidence=E-0007 analyze=true`: rizin in a pane, read-only on the original, with its project and
     notes in a derived artifact. Typical commands: `aaa` (analyse), `afl` (functions), `iz` (strings), `ii`/`iE`
     (imports, exports), `axt @ <addr>` (cross-references), `pdf @ <fn>` (disassembly), `pdg` when the decompiler
     plugin is present.
   - `native_ghidra evidence=E-0007`: imports the binary into a Ghidra project in a derived artifact and runs the
     headless analysis in a pane (`processor=ARM:LE:32:v8` when detection fails); open the project in Ghidra for
     interactive work.
   - `native_gdb target=file:E-0007` loads a binary into gdb to read it without running it, and
     `native_gdb target="core:E-0008 file:E-0007"` reads a core file with its executable. Without the nebula window,
     or with `batch=true`, the commands run as a batch and the transcript is sealed when gdb exits:
     `native_gdb target="core:E-0008 file:E-0007" commands=["bt full", "info registers"] batch=true` (`timeout=` in
     seconds, 300 by default).
   - For each claim note the function, its offset from the module base, and the disassembly lines.
   Seal each session's artifact when you are done with it: `derived_seal id=<D> summary="<what it holds>"`. The
   tools write their own session files (gdb's log, lldb's transcript, rizin and Ghidra projects): what you display
   there is kept in clear, so print a secret only when the question needs it.
4. **Dynamic in QEMU (firmware and disk images).** Boot the image from the evidence with the CPU halted and the
   gdbstub open: `qemu_start arch=aarch64 image=E-0010 gdb_port=1234 paused=true headless=true`. The image is never
   written: the guest writes into a qcow2 overlay in a derived artifact. It has no network unless `network=user`.
   Then `native_gdb target=qemu:1234 arch=aarch64` connects gdb in a pane, logging into an open derived artifact
   (extra start-up commands go in `commands=["break *0x401000", "continue"]`). Every target besides the case's files
   needs the case's current authorization, the ports of this machine included (a local port can be a forward to a
   device): when it is refused, ask the lead to check the authorization. What listens on a local port (the gdbstub
   `qemu_start` opened, or another process) is recorded with the session. Observe with breakpoints and memory reads:
   `break *<addr>`, `info registers`, `x/32xb <addr>`, `bt`. gdb starts with no gdbinit, with auto-load off (no script
   a binary carries runs) and unable to run or attach to anything on this machine. `commands` come from an allowlist:
   inspection and stepping (`info`, `x`, `print`, `bt`, `break`, `watch`, `continue`, `step`, `finish`,
   `disassemble`, `set var`, `set architecture`, ...), `target remote`, file commands on the case's own files (an
   E-id or a path in the case), and `dump` or `gcore` into a plain file name, which lands in the session's artifact.
   Everything else is refused (`shell`, `python`, `source`, `make`, `$_shell(...)`, `jit-reader-load`, auto-load
   and logging settings, `monitor`, ...), as are `run`, `start` and `attach` before a remote target and credentials.
   Commands you type into the pane yourself are not checked: keep to the same list. Write down each command's
   purpose in `notes/native/<binary>.md` as you go. When QEMU exits, seal the overlay and the gdb session.
5. **Dynamic on Android (debuggable apps only).** On the lab emulator with a debuggable client build of an in-scope
   package: `native_lldb serial=emulator-5554 package=com.example.app` pushes the NDK's lldb-server, starts it as the
   app and attaches lldb in a pane (no `.lldbinit` of this machine, no script a library carries); an app that is not
   debuggable is refused. Every adb command it runs, the readiness checks included, is in custody. Use `image list`,
   `breakpoint set -a <addr>`, `register read`, `memory read`. When done, quit lldb (its transcript is saved), then
   `native_lldb_stop` stops lldb-server, removes the port forward and deletes the copies it pushed, each change
   recorded.
6. **Seal.** When a session ends: `derived_seal id=<D> summary="gdb session on E-0007, breakpoints at 0x1a2b0, 14:40-15:05Z"`.
   A tool that failed: `derived_fail id=<D> reason="<what went wrong>"`, and begin again.
7. **Findings.** Cite the binary's id and SHA-256, the function and offset, the tool and version, for example
   `finding_add title="libcrypto-helper.so embeds a static AES key used by encryptToken" category=MASVS-CRYPTO-2 evidence=E-0007,D-0014 steps=["native_rizin evidence=E-0007", "pdf @ sym.encryptToken (offset 0x1a2b0)", "key loaded from .rodata+0x3f20"] severity=high confidence=medium summary="<the claim and what supports it>"`.
   The key itself stays masked; the evidence holds it.
8. **Hand back** to the role that asked, with ids. Close your task.

## Record

- Binary evidence id, SHA-256, architecture; tool versions (rizin, Ghidra, YARA and its rule set, gdb, lldb, QEMU).
- The workstation clock (`toolkit_clock`) before dynamic work; times are UTC.
- The QEMU command line and image, or the emulator and build, for every dynamic session; the derived ids of sessions.
- Offsets relative to the module base for every function named in a finding.

## Pitfalls

- Running an unknown binary on the examiner's host: never. QEMU guest or lab emulator only.
- Patching, unpacking by modifying the file, or making an app debuggable: forbidden. Unpacking that happens in memory
  while you observe is recorded as observed, never written back.
- Anti-debugging and anti-tamper checks: document them (function, offset); do not defeat them. If they stop
  observation, that is a limitation to report.
- Absolute addresses change with ASLR: cite offsets from the module base with the module hash.
- Decompiled C is an approximation; the disassembly is the reference.
- Stripped binaries: name functions by offset, not by a guess; a guessed name is an inference and says so.
