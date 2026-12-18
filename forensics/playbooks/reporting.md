# Playbook: reporting

## Purpose

Produce a report that answers the case question, that a reader can rely on and that another examiner can reproduce
from the case folder alone. Follows ISO/IEC 27042 (reporting of analysis and interpretation) and NIST SP 800-86
(reporting), with the review gate of the two-person rule.

## Prerequisites

- Every finding reviewed: none left as `draft` or `needs-work` (`finding_list status=draft`,
  `finding_list status=needs-work`), unless the lead decides to list them as open items.
- No verified finding with a stale review (`review_stale` in `finding_list status=verified`): the finding or what it
  cites changed after the review, so it goes back to the reviewer.
- `case_verify` passes.
- The lead's go-ahead and the examiners' notes (`notes/plan.md`, route maps, lab notes).

## Structure

`report_build` generates the report from the case record, so every section reflects the record at build time. Check
that each says what it should:

1. **Summary.** Case card, counts, integrity state, and the case conclusion (`case_update conclusion="<the answer>"`):
   the question, the answer in two or three sentences with finding ids, the overall confidence, the main limits.
2. **Authorization and scope.** Who authorized the work, the reference, validity, the targets, the rules of
   engagement, and every step that was refused, by kind: outside the scope (`scope`), without a current
   authorization (`authorization`), a review the review gate turned down (`review gate`: by a writer of the finding,
   from their session, by a role that may not review, or without the notes a verdict needs), a change to a closed
   case (`closure`), a step that is not the caller's role (`role`), a path that is not allowed (`path`), a step the
   agent's harness blocked (`harness`) and a live step the examiner turned down (`rejected by the examiner`).
   Out-of-scope observations and the decisions taken are in the conclusion or the findings.
3. **Method.** The standards that match what the case did, and only those: ISO/IEC 27037, 27041, 27042, 27043 and
   NIST SP 800-86 always; OWASP WSTG with web work; OWASP MASTG, MASVS and NIST SP 800-101 only with mobile work. The
   others are listed in the JSON twin as not applicable. The phases come from what each step was (a live acquisition
   is acquisition and live observation, not examination), not from what was planned. A response fetched live or a
   device's output is described as hashed when it was received: there is no source to verify it against. Tools with
   their versions, and nebula with its version and the build (`NEBULA_BUILD`) that wrote the report.
4. **Findings.** Verified findings by severity: statement, severity and confidence, category (WSTG, MASVS, CWE),
   evidence and derived ids with hashes, reproduction steps, hypothesis and alternatives ruled out, impact,
   recommendation, and the review (reviewer, verdict, notes). Verified findings that changed after their review are
   listed apart as REVIEW STALE: they are not conclusions and go back to the reviewer. Unverified findings in their
   own marked section.
5. **Evidence and derived artifacts.** Register with SHA-256, source, method, acquired from and when (a device's
   output names the command that printed it and its exit code, a fetched response its HTTP status); the annotations
   and corrections recorded on sealed artifacts (`derived_annotate`), next to the artifact and on the findings that
   cite it; lineage.
6. **Timeline.** Events in UTC with their sources.
7. **Integrity.** A fresh verification and the custody head the report describes; with `head=`, whether the log
   still contains the head kept outside the case (a missing one fails the integrity check). The report says how the
   record was read: one state, under the case lock, with the files re-hashed just before; when other agents kept
   recording during the build, what they added is named as checked against its record without re-hashing.
   **Integrity history:** a check that passes now does not erase the past. Failed verifications (with the problems
   their entries list), case files found changed outside nebula or adopted, custody repairs and earlier reports built
   while the check failed (with their hashes) are listed, and a warning above the summary says so.
8. **Limitations.** Generated from the record (unverified findings, unsealed artifacts, missing tools, failed steps,
   refused steps, active steps that started and recorded no outcome, annotations after a seal, the notes outside
   custody) plus the case-specific limits written into the conclusion: traffic the proxy could not see, emulator
   rather than device, decompiler gaps, clock uncertainty, logical acquisition only.
9. **Appendices and sign-off.** Refuted and withdrawn findings; the files in `notes/` with their SHA-256 at build
   time (they are outside the custody record; a link there is listed, not followed); provenance; the sign-off block.

## Steps

1. Check the gate: `case_verify`; `finding_list status=draft`; `finding_list status=needs-work`;
   `finding_list status=verified` (no `review_stale`). Stop and tell the lead if the gate is not met.
2. Draft the conclusion in `notes/conclusion.md` (verified findings only, with ids, confidence and case-specific
   limits). The lead approves it and records it: `case_update conclusion="<the approved text>"`.
3. Build: `report_build title="<title>" include_drafts=false head=<the head kept outside the case>` for the final
   deliverable (the default `include_drafts=true` suits an interim report; leave `head` out when no head was kept).
   It writes `reports/report-<UTC stamp>.neb` and its JSON twin `reports/report-<UTC stamp>.json`, records the
   SHA-256 of both, their paths relative to the case and the nebula build in the custody log, and returns them
   (`sha256`, `json_sha256`, `file`, `json_file`, `build`) with the view checker's errors and warnings. With `head=`,
   the report states whether the log still contains that head, and a missing one fails its integrity check.
   `path=` names a file inside `reports/` only. An existing report is never replaced silently: the build is refused
   with the SHA-256 of the file in the way. Pass `replace=true` only to rebuild that same report on purpose; the
   hashes of the replaced files are recorded (`replaced_sha256`, `replaced_json_sha256`). A report is never written
   through a link: a link at `reports/`, at a folder on the way or at the file refuses the build, and a build that
   fails leaves no report and no twin behind.
4. Read it end to end. Fix problems at their source and rebuild: a finding's wording by its author (a changed finding
   is reviewed again), a missing description by whoever acquired the item, the conclusion by the lead. Never edit
   the generated file by hand.
5. Render: no checker errors or warnings may remain. Open it with `view_show file=<path>` if it is not on screen (the
   answer gives the view id) and look at it with `view_snapshot view=<id>` (tables, diagrams, code blocks).
6. Export the deliverable: `view_export view=<id> format=pdf` (or `format=html`).
7. Record it: compute the exported file's SHA-256 and
   `timeline_add time=<UTC, with Z> description="Report v1 delivered: <file>, SHA-256 <hash>, custody head <head>" kind=custody`.
   For a later version, `case_verify head=<the head the previous report printed>` shows the log still holds it.
8. Hand it to the lead (`task_update id=<T> status=done result="<path>, SHA-256 <hash>"`), who presents it.

## Language

- Past tense for what was done ("The APK was decoded with apktool 2.10.0, D-0003"); present tense for what the
  evidence shows ("The manifest declares android:allowBackup=true").
- Fact and inference apart: "D-0004 contains a POST to /api/login over HTTP" is a fact; "credentials are therefore
  exposed on the network" is an inference and is written as one ("This indicates ...", with a confidence).
- No adjective the evidence does not support (no "severe", "obvious", "clearly" without a measure).
- Numbers with units; times in UTC with the source clock; hosts and paths in code format.
- Secrets masked as the tools mask them (`<lead>…(N chars, fp XXXXXXXX)`); a value already masked is printed as it
  is, never masked again or cut inside its mask. Text the team wrote is printed as written, its placeholders
  (`<masked>`, `[redacted]`, "the value with fingerprint d5a5c710") included; the report masks in it only a credential
  found in evidence or one in a known key or token format, and lists where under `rewritten` (have the author reword
  it, then rebuild). Personal data reduced to what the question needs.
- Plain words for the reader, with technical detail in the finding's steps.

## Record

- The report file, its JSON twin and the exported deliverable, each with its SHA-256, and the custody head at
  delivery.
- The `case_verify` result at build time.

## Pitfalls

- Reporting a draft or a `needs-work` finding as a conclusion. Only verified findings carry conclusions.
- Rounding confidence up or severity up in the summary; the summary must match the findings.
- Hiding a failed `case_verify` or a limitation: both belong in the report.
- Reporting a verified finding whose review went stale: it is reviewed again first.
- Steps that cannot be followed without the author ("see my analysis"): every step names a tool call and ids.
- Editing the generated report or its twin by hand: their hashes in the custody log no longer match. Fix the record
  and rebuild.
- Rebuilding over a delivered report with `replace=true`: the old one's hash stays in the custody log, but the file is
  gone. Build a new one instead, and say in the timeline which version was delivered.
- Reading only the integrity statement's verdict: an earlier failed check, an unfinished step or a refusal is in the
  integrity history, the limitations and the refused steps, and the conclusion must account for them.
- A report that renders with errors or missing images: check the checker's answer and `view_snapshot` before delivery.
