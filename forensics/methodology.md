# Investigation method

How a case is worked in nebula, phase by phase, and the standard each step answers to. Read it once when you join
a case; come back to the phase you are in. Tool names are the MCP names (`case_info`); in opencode they carry the
prefix `nebula_` (`nebula_case_info`), and on the command line they are `nebula fx case.info`. Calls are written as the
tool and its arguments, `case_custody last=1`, with the parameter names of the tool's schema.

## Standards

| Standard | What it governs here |
|---|---|
| ISO/IEC 27043 | The process: readiness, initialization, acquisition, investigation, closure; authorization, documentation and custody run alongside every phase |
| ISO/IEC 27037 | Identification, collection, acquisition and preservation of digital evidence |
| ISO/IEC 27041 | Assurance that methods and tools fit the purpose: validated tools, recorded versions, known limits |
| ISO/IEC 27042 | Analysis and interpretation: competence, competing hypotheses, reproducible conclusions |
| NIST SP 800-86 | Collection, examination, analysis, reporting |
| NIST SP 800-101 Rev. 1 | Mobile devices: preservation, acquisition levels, examination, reporting |
| RFC 3227 | Order of volatility: what to collect first |
| ACPO Good Practice Guide (v5) | The four principles below |
| OWASP WSTG v4.2 | Vocabulary for how a web target is built and behaves |
| OWASP MASTG and MASVS v2 | The same for mobile apps |

## Principles (ACPO, adapted to nebula)

1. **Do not change what may be relied upon.** Originals in `evidence/` are hashed at acquisition and read-only.
   Examine copies and derived artifacts. A live target (a site, a device, a running app) changes whenever you touch
   it: keep interactions few, in scope and recorded.
2. **Be competent for what you touch.** Whoever acts on an original or a live target must be able to explain what the
   action did and why. If you do not know what a tool does to the target, do not run it; ask the lead.
3. **Leave an audit trail another examiner can follow to the same result.** The custody log records every recorded
   tool call with its parameters, tool, version and command. What you do outside nebula's tools (a shell command, a
   manual check) you write down yourself in `notes/`: command, tool version, inputs by id, output file, time.
4. **The lead answers for the case.** The lead makes sure the work follows the law, the authorization and these
   principles, and that every conclusion was checked by someone other than its author.

## Phase 1: Readiness and authorization (ISO/IEC 27043 readiness and initialization)

1. Record the authorization before any active step: who authorized it (`authorized_by`), the reference (contract,
   ticket, engagement letter), when it starts and ends (`granted`, `expires`) and the statement of what it allows:
   `case_scope authorized_by="Ana Lima (CISO, Example Ltd)" reference=ENG-2026-041 granted=2026-12-17 expires=2027-01-31 statement="<its words>"`.
   A date alone is that whole day on the recording machine's clock; a date and time carries its offset
   (`2026-12-17T09:00:00-03:00`). Both ends are compared in UTC. Active tools are refused before `granted`, after
   `expires`, without `authorized_by` and `reference`, and in a closed case, and each refusal is recorded. An
   `expires` earlier than `granted` is refused: when both change, set both in one call.
   An authorization for **observation only** (the usual statement) allows requesting what the target itself shows:
   what the client's own code requests (a call site `web_bundle` labels `observed`), what a served page links to or
   loads, the standard well-known files, each requested plainly, with no credential found in evidence and no
   parameter value the code does not show. It rules out probing: guessed paths, leads (a path known only from
   robots.txt, a comment or a string no call uses), scanners, fuzzers, crawlers, other users' data. `web_acquire` and
   `proxy_browser` hold to it mechanically: they request only addresses the case has observed and refuse a lead unless
   a rule allows leads (step 3). A team that does not request the API its own client calls misses what observation is
   for.
2. Record the scope as targets: hosts (`example.com`, `*.example.com`, CIDR), Android packages, devices
   (`case_scope add_hosts=api.example.com add_packages=com.example.app`). Package names are case-sensitive and kept
   as given (`com.example.app`, or a prefix `com.example.*`). Lab emulators are in scope while `lab_devices` is true.
   Anything not listed is out of scope.
3. Record the rules of engagement (`case_scope add_rules="test accounts only"`): no writes to production, working
   hours, data handling. A credential found in evidence is a finding and is never used: an active step that carries
   one (a `web_acquire` request, a command for a device) is refused and the refusal recorded. Only when the authorization covers it, the human examiner adds a rule that starts
   "Credentials found in evidence may be used" and says for what
   (`case_scope add_rules="Credentials found in evidence may be used: the staging admin token, read-only requests"`).
   Adding that rule is a change to the authorization: the examiner's, or the lead's with the examiner's approval.
   Requesting leads is the examiner's decision the same way: only when the authorization covers probing, a rule that
   starts "Leads may be requested" and says which and how
   (`case_scope add_rules="Leads may be requested: the two paths robots.txt disallows, GET only"`) lets `web_acquire`
   request them. The lead asks the examiner for it, naming the leads and why they matter; until then a lead is
   recorded, not requested.
4. Write the question the case answers: `case_update purpose="<the question>"`. A case without a question drifts.
5. Check the toolkit (`toolkit_doctor`): a missing, `broken` or unknown-version tool is a limitation to plan around,
   not a surprise during analysis.
6. Only the human examiner can widen the scope, and only as far as the authorization goes. `case_scope` records every
   change in the custody log, and the custody log is what counts: a `scope.json` edited by hand stops every active
   step until `case_scope` writes the recorded scope again, or until the lead, once the human examiner has confirmed
   the edit, takes it into the record with `case_adopt_state file=scope.json reason="<what changed>"`. In opencode a
   change that widens the scope or touches the authorization waits for the human examiner's approval, which is
   recorded with it.

## Phase 2: Identification

1. List the potential sources: client-supplied files (APKs, HARs, logs, pcaps), live web targets, devices, app
   processes, third-party material. For each, note owner, location, volatility and the authorization covering it.
2. Write hypotheses in `notes/plan.md`: H1..Hn, each with the evidence that would support it and the evidence that
   would refute it. Include the mundane explanation as a hypothesis.
3. Order the collection by volatility (RFC 3227): memory and running state (processes, live connections, ring-buffer
   logs such as logcat) before app data, before installed files, before archives and remote copies.
4. Note what is unavailable (no device, pinned traffic, no source maps) as a limitation from the start.

## Phase 3: Acquisition and preservation (ISO/IEC 27037, NIST SP 800-101)

1. Acquire through methods that record: `evidence_add` (files), `web_acquire` (URLs), `android_pull_apk` and
   `android_pull` (device files), `proxy_stop` (the capture's HAR), `emulator_stop` (the emulator's pcap),
   `android_screenshot`, `android_logcat`.
2. Each acquisition is hashed (SHA-256, SHA-1, MD5) when it is taken, copied, verified and made read-only. Compare with
   any hash the source supplied and record the result. The same bytes acquired again come back as the existing item,
   marked `duplicate`, with the new acquisition added to its record.
3. Describe every item: source, method, `acquired_from`, a description that says what it is and why it matters.
4. Mobile acquisition levels (NIST SP 800-101): nebula works at the logical level (files and data an app or adb can
   read) on examiner-controlled devices. Say so in the report; do not imply a physical or full file-system image.
5. Record clocks: the device or server time against UTC at acquisition, so times in the evidence can be placed
   (`android_devices` reports each device's clock offset).
6. Run `case_verify` after large acquisitions; it re-hashes originals and walks the custody chain.

## Phase 4: Examination (NIST SP 800-86, ISO/IEC 27041)

1. Work on derived artifacts, never on originals: every adapter (`apk_decode`, `web_routes`, `native_triage`, ...)
   writes into `derived/` with its inputs, tool, tool version and command recorded and its files hashed.
2. Work no adapter does is recorded the same way: `derived_begin kind=<one word> inputs=<ids> tool=<tool> tool_version=<version> command="<command>"`
   opens an artifact; write only into its folder; `derived_seal id=<D> summary="<what it holds>"` closes it, or
   `derived_fail id=<D> reason="<what went wrong>"` when the tool failed. A failed attempt stays on the record.
3. Use validated tools: the versions are recorded for you; know each tool's limits (decompilers approximate source;
   string extraction misses encrypted data; HAR exports drop bodies).
4. Reuse sealed results for the same input rather than re-running; re-run only to reproduce, with `force=true`.
5. Extract, do not conclude: inventories (routes, endpoints, permissions, components, libraries, strings, imports)
   are examination; meaning comes in analysis.

## Phase 5: Analysis and interpretation (ISO/IEC 27042)

1. Test every hypothesis against all sources. Keep competing hypotheses alive until the evidence rules them out
   (analysis of competing hypotheses): look for the evidence that would refute your favourite.
2. Correlate across sources: routes seen in traffic, endpoints referenced in bundles and APK code, DNS and SNI in
   pcaps, log lines, file times. A fact seen in two independent sources is stronger than one seen twice in one.
3. Build the timeline: `timeline_add time=2026-12-17T14:03:11Z description="<what happened>" kind=request source=D-0004`,
   one event per fact, with its source id. A time without an offset is refused: it would mean a different instant
   on each machine that reads it. Note each source's clock offset.
4. State confidence explicitly (scale below) and say what would raise it.
5. Separate fact from inference in every sentence you record: "D-0004 contains a POST to /api/login over HTTP"
   (fact) vs "the login therefore sends credentials in clear" (inference, needs the body to confirm).

## Phase 6: Verification (two-person rule)

1. Every finding starts as a draft. A reviewer who did not write it reproduces it from its steps and evidence, tries
   to refute it, and records `finding_review id=F-003 verdict=verified notes="<what was checked and how>"`.
2. The gate is enforced: a review is refused for the finding's author, for anyone whose `finding_update` changed its
   content, for calls from the panes they worked in, and for calls from their harness sessions or sessions those
   started (an author cannot start its own reviewer). A reviewer in a session of its own (a teammate, or in opencode a
   `forensic/reviewer` subagent of a session that did not write the finding) may review. A withdrawn finding goes back
   to draft (`finding_update id=F-003 status=draft`, by its author) before it is reviewed. `verified` needs evidence
   ids, every derived artifact the finding cites sealed (an open or failed artifact could still change or never held a
   result), and notes of at least 40 characters that name an evidence or derived id the finding cites and say how it
   was checked; `needs-work` and `refuted` need notes of at least 20.
3. Verdicts: `verified` (reproduced or re-checked, alternatives considered), `needs-work` (insufficient evidence or
   unclear steps), `refuted` (the evidence contradicts it). A content change sends a verified or refuted finding back
   to draft for a new review.
4. A review records the finding's content and the hashes of the items it cites. When either changes afterwards the
   review is stale (`review_stale` in `finding_list`, a problem in `case_verify`) and the finding is reviewed again.
5. Only verified findings with a current review count in conclusions. Refuted and withdrawn ones stay in the record.
6. The review also asks how the finding was obtained: every active step behind it (a request, a device action,
   instrumentation) must have been within the authorization and the rules. A plain request of an observed address (one
   `web_bundle` labels `observed`, a link of a served page) is within them. A step outside them (a lead requested
   without a scope rule that allows leads: a path known only from robots.txt, a comment or a string no call uses; a
   credential found in evidence; a guessed parameter value) makes it `needs-work` and goes to the lead, whatever the
   step showed. To see whether a secret appears in clear in the case, use `case_secrets`; never type the value or part
   of it into a command.
7. One review task covers the findings awaiting review (`task_add role=reviewer title="Review the drafts" findings=F-003,F-004`): each review
   marks its finding there, and the task is done when every finding it lists has a verdict.

## Phase 7: Reporting (ISO/IEC 27042, NIST SP 800-86)

1. The report answers the case question, lists the authorization and scope, the method and tools with versions, the
   evidence with hashes, verified findings with their evidence ids and reproduction steps, the timeline, and the
   limitations.
2. Facts and inferences are labelled as such; every claim points to evidence or derived ids.
3. Another examiner must be able to reproduce each finding from the report and the case folder alone.

## Phase 8: Closure

1. All tasks done or explicitly dropped with a reason (`task_update id=T-004 status=dropped reason="<why>"`); all
   findings reviewed, none with a stale review.
2. `case_verify` passes (or its failures are explained in the report).
3. `case_update status=closed conclusion="<the answer, with finding ids>"`. A case does not close while a derived
   artifact is open (a capture or session still running is one): stop it, or seal or fail the artifact, first.
4. Then note the final custody head, `summary.closed.custody_ends_at` in `case_info` (or `head` in `case_custody
   last=1`), in the transfer record, and keep a copy outside the case: `case_verify head=<that head>` later shows
   whether the log was cut back or rewritten since. The head no longer moves: a closed case's custody log ends at the
   entry that closed it. What still runs on a closed case (`case_verify`, `report_build`, what the harness records)
   and every refused attempt are recorded apart, in its post-closure journal (`case_custody after_close=true`), each
   entry chained from the closing entry; `case_info`, the dashboard and the report show it.
5. A closed case refuses every step that would change it. It is reopened only with a reason, which is recorded:
   `case_update status=open reason="<why>"`; the reopening seals the post-closure journal into the custody log (its
   entries and SHA-256).

## Working the case in opencode

The case folder is an opencode project: the kit writes `opencode.jsonc`, the case plugin and the role agents into it.

1. **Start.** Open the case folder in opencode (`opencode` in the folder), or launch the team from nebula
   (`team_assemble`, `team_launch role=<role>`), which opens each role in its own pane on a session of its own. The
   lead (`forensic/lead`) is the default agent.
2. **Roles.** Each role is an agent `forensic/<role>` with exactly the tools of its brief (`nebula_*`). The lead may
   start the others as subagents: each runs in a child session with a fresh context, under its own role.
3. **Approvals.** Every active step, and every change that widens the scope or touches the authorization, waits for
   the human examiner in the TUI: allow once, always allow (that method from then on; a scope change only as asked),
   or reject. Each answer is recorded. A run without a person (`opencode run`) rejects them unless started with
   `--auto`.
4. **Record.** The plugin passes nebula who called (role, session, agent, message, tool call), records the agent's
   own shell commands, fetches, searches, edits and subagents, and blocks, with a record, what the method forbids from
   the shell: `nebula-fx` itself, device tools, and network tools aimed at the target.
5. **Context.** `team_context` (the authorization, the scope, your tasks, the rules, as recorded now) is in every
   session's system prompt and follows changes. Instruction files above the case folder are kept out of it.
6. **Shortcuts.** `/case/status`, `/case/plan`, `/case/review`, `/case/report`, `/case/verify`; the playbooks are
   skills (`playbook-<name>`).

## Web surface mapping (OWASP WSTG v4.2, as observation)

Describe how the target is built and behaves from what it serves and what the recording browser sees. Do not probe:
no guessing of paths, no crawling, no scanners or fuzzers, no attempts on other users' data, no use of credentials
found in evidence. One rule says what may be requested (the web-surface playbook, "What counts as observed"):

- **Observed: requested plainly.** An address the client's own code requests: a call site that `web_bundle` resolves
  to an in-scope address (a fetch, XHR, axios or WebSocket URL), a link, form action or script of a page the target
  served, the source map a served file names, a request in a recorded capture; and the standard well-known files
  (robots.txt, sitemap.xml, `.well-known/security.txt`). `web_bundle` labels each address `observed`, with the call
  kind and the reason, and lists the ones to request in `to_request`. Request them as the client would, without a
  credential found in evidence and with no parameter value the code does not show (a `{id}` the code fills in takes a
  value the client itself shows, in a response or a link, and you say where it came from). This is what an
  observation-only authorization allows.
- **Lead: recorded, requested only when a scope rule allows leads.** A path found only in a comment, in a string that
  no call uses (`web_bundle` labels it `lead`), in a robots.txt `Disallow:` line or among a source map's original
  sources. `web_acquire` refuses it (recorded) unless the scope has a rule that starts "Leads may be requested", which
  only the human examiner adds (or the lead with the examiner's approval). Record it as a finding or a task result;
  the lead asks the examiner, never orders it requested.

| Category | Observe and record | Tools |
|---|---|---|
| INFO | Server and framework fingerprints in headers and markup; robots.txt, sitemap.xml, `.well-known/security.txt` (fetched one by one); entry points and execution paths seen in traffic; architecture (CDN, gateways, third parties) | `web_acquire`, `proxy_start`, `web_routes` |
| CONF | TLS and HSTS as served; security headers (CSP, frame options, CORS) as returned; HTTP methods the client itself uses; admin or debug paths that only a string or comment names (leads: recorded, not visited) | `web_acquire`, `web_routes`, `web_bundle` |
| IDNT | Registration and account flows, role names, user identifiers exposed in responses | captures |
| ATHN | Where and how credentials travel (channel, method, fields), MFA steps, reset flow, error and lockout messages seen with the test account | captures, `web_routes` |
| ATHZ | Which routes are reached with which session or role; object identifiers in paths and bodies | `web_routes` |
| SESS | Where tokens are set, cookie attributes (Secure, HttpOnly, SameSite, Domain, Path, lifetime), rotation at login and logout, JWT claims (decoded, never attacked) | captures |
| CLNT | Bundles and source maps, DOM sinks, browser storage, postMessage, third-party scripts, endpoints and keys embedded in code | `web_bundle`, `web_sourcemap` |
| APIT | API inventory: endpoints, methods, parameters, auth per endpoint, versions; GraphQL operations seen in traffic; the endpoints the client's call sites request, requested plainly to see how they answer | `web_routes`, `web_bundle`, `web_acquire` |

Cite the category in findings (`WSTG-ATHN`, or a test id such as `WSTG-INFO-03` when it applies exactly).

## Mobile (OWASP MASTG techniques mapped to MASVS v2)

| MASVS group | Observe and record | Tools |
|---|---|---|
| MASVS-STORAGE | What the app stores and where: shared_prefs, databases, files, external storage, backups (`allowBackup`), logs | `android_pull`, `android_logcat`, `apk_manifest` |
| MASVS-CRYPTO | Crypto APIs, algorithms, key origin and storage (Keystore or hardcoded) | `apk_decompile`, `apk_strings`, `frida_trace` |
| MASVS-AUTH | Login and token handling in code and traffic; local authentication (biometrics) use | `apk_decompile`, captures |
| MASVS-NETWORK | Network security config, cleartext traffic, TLS use; certificate pinning present or absent (record it, never bypass it) | `apk_manifest`, captures |
| MASVS-PLATFORM | Exported components, intent filters, deep links, permissions, content providers, WebView settings | `apk_manifest`, `apk_decompile` |
| MASVS-CODE | Min and target SDK, third-party libraries and versions, native libraries, update mechanism | `apk_triage`, `native_triage` |
| MASVS-RESILIENCE | Presence of root, debugger, emulator and tamper checks and obfuscation: document what exists, never defeat it | `apk_decompile`, `apk_strings` |
| MASVS-PRIVACY | Permissions used, data collected, trackers and SDKs, data sent to third parties as observed | `apk_manifest`, captures |

Cite controls by id: `MASVS-NETWORK-1`, `MASVS-STORAGE-2`, `MASVS-PLATFORM-2`.

## Severity

| Level | Meaning |
|---|---|
| critical | Demonstrated, direct exposure or compromise of many users' data or of the platform, reachable as observed |
| high | Significant exposure of sensitive data or a control that fails as observed, with limited preconditions |
| medium | A weakness with real impact that needs specific conditions, or sensitive data exposed to a limited party |
| low | A weakness with small impact or hard preconditions; a hardening gap |
| info | A fact that answers the case question or describes the target, with no direct security impact |

Severity measures impact on the client, not effort. Factual answers to the case question are usually `info`. If the
client asks for CVSS v4.0, put the vector in `impact`.

## Confidence

| Level | Meaning |
|---|---|
| high | Shown directly by evidence, reproduced, alternatives ruled out |
| medium | Supported by evidence with one inference step, or reproduced in part; alternatives considered, not all excluded |
| low | Indicative only: a lead, not a conclusion. Say what would confirm it |

## Writing a finding (`finding_add`)

- `title`: one line that is true on its own ("The login form posts the password over HTTP to legacy.example.com").
- `summary`: the statement, in plain words, with what supports it. Facts only; mark any inference as inference.
- `evidence`: every evidence and derived id the statement rests on (derived ones sealed before review).
- `steps`: a list, one entry per step, each a tool call with ids or what to look at, not paraphrase:
  `steps=["apk_manifest evidence=E-0001", "manifest.md: application allowBackup=true"]`.
- `hypothesis`: what you tested, and the alternatives you ruled out and how.
- `severity`, `confidence`, `category` (WSTG, MASVS or CWE id).
- `impact`: what it means for the client. `recommendation`: what to do, concretely.

One finding, one claim. Split compound claims; merge duplicates.

## Scope discipline

When something out of scope shows up (a host not listed, another app, a personal device, data about people outside
the question):

1. Record that it appeared, with the evidence id where you saw it.
2. Do not touch it: no requests, no pulls, no instrumentation, no follow-up "just to check".
3. Tell the lead through the board: `task_add role=lead title="Out of scope: <what>" detail="<where seen, ids>"`.
4. Continue with in-scope work. Only the human examiner can extend the scope, by recording it with `case_scope`.

## Time

Record times in ISO 8601 with offset (`timeline_add` refuses a time without one), store UTC. For every source note
whose clock it is (server, device, examiner host) and its offset from UTC at acquisition. Never mix clocks in one
timeline without saying so.
