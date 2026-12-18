# Playbook: evidence handling

## Purpose

Keep every piece of evidence admissible and every result reproducible: acquire through recorded methods, hash at
acquisition, verify copies, keep originals read-only, record custody from acquisition to archive. Follows ISO/IEC
27037 (identification, collection, acquisition, preservation), RFC 3227 (order of volatility) and the ACPO principles.

## Prerequisites

- `case_info`: an authorization in force that covers the source (`summary.authorized` true). Acquiring from a live
  target (a URL, a device) is an active step: it is refused, and the refusal recorded, without one, before its
  `granted` date and after its `expires` date.
- The source identified: what it is, who owns it, where it is, how volatile it is.

## Steps

1. **Plan the order (RFC 3227).** Most volatile first: running state (processes, live connections, ring-buffer logs
   such as logcat), then app data, then installed files and packages, then archives and copies held elsewhere.
2. **Acquire through a method that records.** Never copy by hand into `evidence/`.
   - Files: `evidence_add path=<file> source="<who or where>" method="<handover, download, copy>" acquired_from="<person, host or device>" description="<what it is>"`.
   - Web: `web_acquire url=<in-scope URL> description="<what and why>"`; client HARs: `web_import_har path=<file>`.
   - Devices: `android_pull_apk`, `android_pull`, `android_logcat`, `android_screenshot` (examiner-controlled devices
     in scope only).
   - Traffic: `proxy_stop` acquires the proxy capture's HAR, `emulator_stop` the emulator's pcap.
   Each acquisition is copied, verified, hashed (SHA-256, SHA-1, MD5) and made read-only; its record is
   `evidence/E-0001/.evidence.json` next to the original. The same bytes twice come back as the existing item marked
   `duplicate`, with the new acquisition added to its record, not stored again.
3. **Compare with the source's hash.** When the supplier gives a hash, compare it with the recorded SHA-256 and record
   the result: `timeline_add time=2026-12-17T14:20:00Z description="E-0003 SHA-256 matches the hash in the client's email of 2026-12-16" kind=custody source=E-0003`.
4. **Record handovers and manual steps.** Anything that is not a tool call (a person handing over a file, a device
   received, an instruction given verbally) goes on the record as a custody event (it enters the hash-chained
   custody log), `timeline_add time=<when, with its offset> description="<who handed what to whom, where, how>" kind=custody`,
   and in `notes/custody/` with who, what, when, where and how.
5. **Work on copies.** Every examination tool writes into `derived/`. Never open an original in a program that may
   write to it: SQLite opens journals, editors save, some viewers write metadata. Examine the derived copies.
6. **Shell work outside nebula's tools.** Open a derived artifact first, so the step is on the record with its inputs,
   tool, version and command:
   `derived_begin kind=<one word> inputs=E-0003 tool=<tool> tool_version=<version> command="<the command>"`.
   Write the outputs only into the folder it returns, then `derived_seal id=<D> summary="<what it holds>"` (a
   SHA-256 manifest of the outputs), or `derived_fail id=<D> reason="<what went wrong>"`. Explain the step in
   `notes/<task id>/README.md` with the derived id.
7. **Verify.** `case_verify` re-hashes every original against its record, checks every sealed artifact against its
   manifest, walks the custody chain and checks the state files (`scope.json`, `findings.json`, ...) and the reviews
   against it. Run it after large acquisitions, before reviews, before the report, before and after any transfer. A
   failure is investigated and reported, never repaired silently. If recorded steps fail because the custody log's
   last write was interrupted, the lead runs `case_repair`, which keeps the cut bytes in `.nebula/` and records it.
8. **Transfer.**
   1. `case_verify` (must pass) and the head hash: `head` in `case_custody last=1`, or, for a closed case,
      `summary.closed.custody_ends_at` in `case_info` (a closed case's custody log ends at its closing entry; what ran
      on it since is in its post-closure journal, `case_custody after_close=true`, which travels with the folder).
   2. Archive the case folder (for example `tar -cf <case id>.tar <case dir>`), compute its SHA-256.
   3. `timeline_add time=<UTC, with Z> description="Transferred <case id>.tar (SHA-256 <hash>, custody head <head>) to <recipient> via <channel>" kind=custody`.
   4. The recipient checks the archive's SHA-256, extracts it, runs `case_verify head=<the head sent separately>`
      (which also shows a log cut back or rewritten since), and records receipt the same way.
9. **Archive.** Read-only storage, two copies on separate media, retention as the authorization or the law requires.
   Record where each copy is.

## Record

- For every item: source, method, acquired from, description, and the hash comparison when the source gave one.
- Every handover and manual step as a custody timeline event plus a note.
- `case_verify` results at each milestone; the custody head at transfer and at closure.

## Pitfalls

- Writing into `evidence/` or changing permissions on originals: it breaks verification and the record.
- Trusting a file's name or timestamp as identity: the SHA-256 is the identity.
- Acquiring the same thing twice under different ids by re-downloading: check `evidence_list` first.
- Leaving steps unrecorded because they were "just a quick look": the custody log cannot show what was not recorded.
- Personal data beyond the question: acquire the minimum, restrict access, follow the data protection law named in
  the authorization (LGPD, GDPR).
- Time zones: record UTC and the source clock; a local time without an offset is ambiguous, and `timeline_add`
  refuses it.
- Editing `custody.log`, `scope.json` or another state file by hand: `case_verify` reports it, and an edited
  `scope.json` stops every active step until the lead records the scope again.
