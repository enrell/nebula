# Forensic investigations

nebula runs investigations of web and mobile targets with a team of agents: route and bundle mapping of web
applications, static and dynamic examination of Android apps, traffic capture, Android emulation on QEMU, native
debugging and instrumentation. Everything is recorded in one case, with its evidence, its chain of custody and its
findings. Every method is available two ways, with the same checks and the same records:

- to agents, as MCP tools (`nebula mcp`; `case.create` is the tool `case_create`);
- in a terminal, as `nebula fx <method> key=value ...` (or `nebula-fx`, the same thing).

`nebula fx --help` lists every method; `nebula fx help <method>` shows its parameters and their types. In the list,
`[active]` marks a method that reaches a target (a host, a device, an app process) and needs a current authorization,
and `[records]` a method whose every call goes into the case's custody log (active ones do too). The others only
read; the tools they run in a case are recorded all the same. Scripts and harnesses use `nebula-fx methods` and
`nebula-fx call` instead (see [The machine interface](#the-machine-interface)).

On the command line a value takes the type of its parameter. Text stays as typed: `reference=4711` and
`reference=0123` stay text. Numbers and booleans are parsed, and a value that is not one is refused (`last=abc`). A
list is a JSON array or comma-separated, so `hosts='["a.com","b.com"]'` and `hosts=a.com,b.com` both work, and digits
in a list stay as typed. Lists of free text (`rules`, `add_rules`, a finding's `steps`) are never split at commas: a
value is one entry, and several go in a JSON array or one per line. `key=@-` reads the value from stdin.

This software is for investigations you are authorized to perform. It records the authorization and the scope of
each case and refuses to act outside them. It observes and documents; it does not bypass security controls
(certificate pinning, root or debugger detection, anti-tamper) and has no exploitation features.

> **Panes.** This engine was written for nebula's earlier Qt window, which is gone. What it did in that window's
> terminal panes has no window to do it in: a step that opens a pane (interactive lldb and Frida sessions, launching
> the team) answers that nebula is not running, or runs in a batch where it can. The case panel, and the views a report
> (`.neb`) opened in, are gone too; every report still comes with its JSON twin. Text below that speaks of panes, the
> window or `Ctrl+Shift` keys describes the earlier window.

## The method

The method follows ISO/IEC 27037 (identification, collection, acquisition and preservation of digital evidence),
ISO/IEC 27041 and 27042 (assurance of methods, analysis and interpretation), ISO/IEC 27043 (investigation principles
and processes), NIST SP 800-86 and SP 800-101 Rev. 1, OWASP WSTG v4.2 for web applications, and OWASP MASTG with
MASVS v2 for mobile apps. In practice:

1. **Authorize and scope.** A case starts with who authorized the work, under which reference, from when until when,
   and what is in scope: hosts (exact, `*.domain`, CIDR), app packages (exact or `prefix.*`, letter case included) and
   devices (serials; emulators count as lab devices unless `lab_devices=false`). `granted` and `expires` take a date
   (`2027-03-31`, the whole day in this machine's time zone) or a date and time with its offset
   (`2027-03-31T18:00:00-03:00`); an `expires` earlier than `granted` is refused. Active steps are refused unless the
   authorization is complete and in force: not before `granted`, not after `expires`, not on a closed case. Each
   refusal is recorded in the custody log. The scope is the lead's and the examiner's to change, and the
   authorization itself the examiner's (see [Who may do what](#who-may-do-what)).
2. **Acquire and preserve.** Everything examined is evidence. It is copied into the case, hashed (SHA-256, SHA-1, MD5)
   as it is read from the source and again on the copy, and stored read-only, with how, by whom and from where it was
   obtained. The same bytes acquired again keep one original, and its record lists each acquisition.
3. **Examine copies.** Tools never write next to evidence. Their output is a derived artifact with its inputs, the
   tool, its version and the command (credentials masked). An artifact is open while its tool writes into it. It is
   then sealed, with a manifest of hashes; or failed, with the reason and a manifest, kept in the record and never
   reused; or discarded when the step never ran, which is recorded too.
4. **Analyze.** Agents correlate across sources, keep a timeline (every time with its offset), and write findings
   that cite evidence ids and say what is fact and what is inference.
5. **Verify.** A finding is a draft until the reviewer (or the examiner) reviews it: the reviewer reproduces it from
   its steps and evidence and tries to refute it. Its author, anyone whose change edited it, calls from their panes or
   their harness sessions, and sessions those sessions started cannot review it. `verified` needs references
   (evidence or derived ids), every derived artifact it cites sealed, and notes of at least 40 characters that name
   one of the ids the finding cites; `refuted` and `needs-work` need notes of at least 20 characters. The review
   records a hash of the finding and of everything it cites. A change through `finding.update` sends the finding back
   to draft; any other change to it, or to what it cites, makes the review stale, and the finding no longer counts as
   verified until it is reviewed again.
6. **Report.** The report shows verified findings with their evidence hashes and reviews. It keeps unverified, stale
   and refuted ones apart, lists the evidence, the tools and their versions (nebula's build among them), the refused,
   failed and unfinished steps and the limitations, and ends with the integrity state of the case and its history.

The full method, with what each role does at each phase, is written into every case as `.nebula/methodology.md`.

## A case on disk

```
case.json               title, purpose, examiner, status
scope.json              authorization and targets
custody.log             every recorded step, one JSON line each, SHA-256 hash-chained
evidence/E-0001/        the original as acquired (read-only, under its own name) and its record .evidence.json
                        (hashes, source, method, who, when, later acquisitions of the same bytes)
derived/D-0001-<kind>/  tool output, derived.json (inputs, tool, version, command, status) and, once sealed or
                        failed, MANIFEST.sha256
findings.json           findings, their status and reviews
tasks.json              the team's board
timeline.json           dated events reconstructed from evidence
notes/ reports/         notes and generated reports
AGENTS.md CLAUDE.md GEMINI.md .mcp.json .gemini/ .claude/agents/   what agents read when they start
opencode.jsonc .opencode/                                  opencode's case config, plugin, agents, skills, commands
.nebula/                the lock, run state, the case's secret key, roles, playbooks, methodology, the dashboard,
                        the method list for the opencode plugin (opencode/methods.json)
.nebula/adopted/        copies of state files changed outside nebula, kept read-only by case.adopt_state
.nebula/register        fingerprints of the credentials nebula masked (never the values)
.nebula/results/        large tool results the opencode plugin kept, each recorded in custody with its SHA-256
.nebula/after-close.log a closed case's post-closure journal (after-close-<seq>.log once a reopening sealed it)
```

Cases made before this layout (format 1) keep the evidence record in `evidence/E-0001/evidence.json`; nebula still
reads them.

Several agents work on one case at once, each from its own process, and every change takes the case lock. Every
change to `case.json`, `scope.json`, `findings.json`, `tasks.json` and `timeline.json` is recorded in the custody log
with the file's new SHA-256. Every acquisition, and every sealed or failed artifact, is recorded with the SHA-256 of
its record. Each custody entry is synced to disk before the step that wrote it returns. A change whose custody entry
cannot be written or synced is undone, and the step fails.

The case never writes through a link. A state file is written whole to a new file beside it, synced and renamed over
its name, so a link that takes the name's place is replaced, not followed. A link found at a case file, or on a
folder on the way to it, refuses the write with what it points to, and nothing is written.

`MANIFEST.sha256` lists each regular file of an artifact as `<sha256>  <path>`, the lines `sha256sum -c` reads (a
name with a line break is escaped the way GNU sha256sum escapes it). A symbolic link, or a Windows junction, is the
comment line `# link "<path>" -> "<target>"`, with both as JSON strings and the target as it is stored. A FIFO, a
socket or a device is `# special "<path>"`. Links are never followed and special files never opened, so nothing
outside the case is read or hashed, even when a tool left a link to `~/.ssh/id_rsa` in its output. From the
artifact's folder, `sha256sum --check --strict MANIFEST.sha256` checks the files and skips the comment lines. The
artifact's record and its custody entry count the links (`links`).

### Checking a case

`case.verify` (the *Verify* button in the panel) checks the case against its custody log:

- **The chain.** Each entry hashes to its own hash, points at the one before it and is exactly the line nebula wrote
  (an entry edited so that it still parses the same is reported). With `head=`, a custody head you kept outside the
  case must still be in the log; a log cut back or rewritten since does not contain it.
- **Evidence.** Every folder has its acquisition entry and every acquisition its folder. The record's name, SHA-256
  and size match the entry, and its bytes match the record hash logged last. The original still has its SHA-256, and
  nothing else is in the folder.
- **Derived artifacts.** Sealed and failed ones match their custody entry (status, manifest hash, record hash) and
  their files and links match `MANIFEST.sha256`: a file or link added or removed, a link pointed elsewhere and a file
  replaced by a link are all reported. Discarded ones are gone. Open ones are listed as not sealed.
- **State files.** `case.json`, `scope.json`, `findings.json`, `tasks.json` and `timeline.json` against the SHA-256
  their last custody entry recorded.
- **Links.** An evidence folder, record or original, an artifact folder, `derived.json` or `MANIFEST.sha256`, or a
  state file that is a link is reported without being read through. A linked id folder is not part of the case:
  `evidence.list` and `derived.list` leave it out, and nothing can cite it.
- **Reviews.** Verified findings whose content, or whose cited evidence and artifacts, changed after the review.
- **Unfinished steps.** Active steps whose `started` entry no outcome followed (see [Started steps](#started-steps))
  are listed in `unfinished` with their sequence number, method, actor and time. They do not make the check fail.
- **The case kit.** Each kit file against the SHA-256 that the last `kit.installed` entry writing it recorded:
  `kit_drift` lists each one that changed, is missing or became a link (`file`, `problem`, `recorded_sha256`,
  `found_sha256`, `installed_seq`, `security`), and `warnings` says so, louder when the file sets what the agents may
  do or which code their harness runs (`opencode.jsonc`, `opencode.json`, `.mcp.json`, `.gemini/settings.json`,
  `.nebula/opencode/methods.json`, and the files in `.opencode/plugins/`, `.opencode/agents/` and `.claude/agents/`).
  A kit change does not make the check fail, since the examiner may tighten a permission on purpose; the report and
  the dashboard list it under *Case kit changes*.
- **Kept tool results.** Each file a harness recorded keeping in `.nebula/results/` (`activity.record kind=result`,
  see [Activity the harness saw](#activity-the-harness-saw)) is listed under `results` (`path`, `tool`, `seq`,
  `bytes`, `sha256`, `ok`) and checked: a missing file, a link or a changed file is a problem; with `hash=false` only
  the size is compared. A recorded path outside `.nebula/results/` is noted and not checked.
- **Post-closure journals.** A closed case's journal and those a reopening sealed into the log (see
  [Closing and reopening a case](#closing-and-reopening-a-case)) are listed under `after_close` and checked: the
  current one entry by entry from the closing entry's hash, a sealed one against the SHA-256 its reopening recorded.

`case.verify` reads the custody log, the records, the state files and the kit in one snapshot under the case lock, so
a step recorded while it runs is never reported as a change; re-hashing the originals and the artifacts' files comes
after, for what the snapshot vouched for. Where the lock cannot be taken (a case on read-only media), it checks
without it and says so in `notes`. `hash=false` skips re-hashing the files. The answer says what failed and where
(`problems`, one line each), and the case panel, the dashboard and the report show it too. The check itself is
recorded with its result, the first 50 problems (masked, each cut at 500 characters), their total, the number of
unfinished steps and the first 50 kit changes with their total (`kit_drift`, `kit_drift_total`). `nebula fx
case.verify` exits with code 4 when the case does not verify; `nebula-fx call case.verify` exits with 0 and says
`"ok": false` in its result.

What it cannot see: anyone who can write the case folder can rewrite the log and the files consistently, because the
chain is not signed. That includes cutting off the last entries together with what they recorded. The chain detects
changes; it does not prevent them. Keep the custody head (`chain.head` in the answer, and in every report) somewhere
the case's writers cannot reach, and pass it back with `head=`. Changes inside open artifacts, in `notes/`, `reports/`
and `.nebula/` (but for kept tool results and post-closure journals) are not checked, and the kit files only against
what `kit.installed` wrote; a report's SHA-256 is in its custody entry, for a check by hand. Custody entries are
synced to disk as they are written; evidence copies and tool output are not, so after a power loss `case.verify`
reports any that did not reach the disk whole.

A custody log whose last write was interrupted (a crash, a full disk) refuses new entries. `case.repair`, the lead's or
the examiner's, moves the damaged bytes into `.nebula/custody-damaged-*.bin`, cuts the log back to its last whole
entry and records that. It never touches whole entries.

### State files changed outside nebula

A state file (`case.json`, `scope.json`, `findings.json`, `tasks.json`, `timeline.json`) whose SHA-256 is not the one
its last custody entry recorded was changed outside nebula. nebula never carries such a change forward as if a step
had asked for it: the next step that would write the file is refused and records `state.mismatch` (the file, both
hashes and the step refused), and `case.verify` names the file. An evidence record changed by hand is treated the same
way: a later acquisition of the same bytes is refused rather than added to it.

A `scope.json` changed outside nebula is never read as the scope. Active steps stop, and the scope in force stays the
one the custody log recorded (with credentials in its free text masked, as the log holds it).

`case.adopt_state`, the lead's or the examiner's, takes such a file back into the record once someone has looked at
the change. It keeps the version found as `.nebula/adopted/<UTC stamp>-<file>`, read-only, and records
`state.adopted` with the reason, both hashes and the SHA-256 of the copy it kept. `scope.json` is never taken as found:
the scope the custody log recorded is written back, and `case.scope` changes it from there.

```sh
nebula fx case.verify head=$(cat ~/case-heads/example-app-review.txt)
nebula fx case.adopt_state file=tasks.json reason="The lead fixed a task title by hand; checked the diff"
nebula fx case.repair
```

## Working on a case

```sh
nebula fx case.create title="Example app review" authorized_by="Jane Roe, CISO" reference=PO-1234 \
    expires=2027-03-31 hosts=api.example.com,*.example.com packages=com.example.app
cd ~/cases/2026-12-17-example-app-review     # ~/cases/<today>-<title>; $NEBULA_CASES_DIR moves ~/cases
nebula fx team.assemble roles=lead            # the lead plans, then launches the rest of the team
```

The case folder is a nebula space. Agents launched there read `AGENTS.md` (the case card, the rules and how to
operate nebula) and their role brief, take tasks from the board, and record everything through the tools. The case
panel shows the authorization, the board, the findings and their reviews, the evidence and the custody log as they
change. `case.dashboard` opens the same summary as a view next to the panes and redraws it after every recorded step.
Without a nebula window it only writes the file and says so.

Who did something is recorded with every step:

- an agent started by `team.launch` is its role: in opencode the agent it runs as (`forensic/web` is `web`), which the
  case plugin reports with each call; for the other agents `NEBULA_ROLE`;
- an agent in a nebula pane without a role is `agent:pane-<N>`;
- an agent whose harness says who it is (`NEBULA_HARNESS`, and `NEBULA_AGENT` when it names one), with neither a
  role nor a pane, is `agent:<harness>` or `agent:<harness>/<agent>` (`agent:opencode/forensic/web`);
- you, at the window or in a terminal outside nebula, are `examiner`.

Names are compared trimmed and in lowercase (`Web ` is `web`). The caller's pane is recorded too. What the agent's
harness says about the call goes into the custody entry under `via`: `harness`, `session`, `parent_session`, `agent`,
`message` and `tool_call`, from `NEBULA_HARNESS`, `NEBULA_SESSION`, `NEBULA_PARENT_SESSION`, `NEBULA_AGENT`,
`NEBULA_MESSAGE` and `NEBULA_TOOL_CALL`, each cut at 200 characters with control characters removed. `NEBULA_APPROVAL`
says the person approved this very call; it is recorded as `approval`.

Roles, approvals and harness identities come from the caller's environment. They are labels, not accounts: they keep
an agent from reviewing its own work and say who did what, but they do not prove who a person is, and an agent that
can run commands can set them. See [SECURITY.md](../SECURITY.md).

### Who may do what

- The scope (`case.scope`), the case record (`case.update`), `case.repair` and `case.adopt_state` are the lead's and
  the examiner's.
- The authorization fields of the scope (`authorized_by`, `reference`, `granted`, `expires`, `statement`) are the
  examiner's, or the lead's with the examiner's approval through the harness (`NEBULA_APPROVAL`; in opencode the case
  plugin asks you and passes your answer, see [opencode in a case](#opencode-in-a-case)). So is a scope rule that
  lets the team use credentials found in evidence (see [Credentials in the record](#credentials-in-the-record)), and
  one that lets it request leads (see [Acquisition](#acquisition)): probing beyond what the client was seen requesting
  is the examiner's decision, which the lead asks for and never orders.
- Findings are reviewed by the reviewer or the examiner, never from the pane or harness session of the finding's
  author or of anyone who changed it, nor from a session that such a session started, whatever role the call names.
- `force=true` on the board is the lead's and the examiner's. A lead or examiner refused on a task someone else holds
  is told whose it is and that `force=true` takes it (recorded, with whom it was taken from).

### Refusals and errors

A step the case's rules do not allow is refused, which the custody log records as outcome `refused`, apart from
failures (`error`). Refused are:

- an active step without a current authorization, or with a host, package or device outside the scope;
- an active step whose parameters carry a credential found in evidence, and a `web.acquire` request that carries one
  in its URL, a header, `headers_file` or the user agent, unless the scope's rules allow it;
- a `web.acquire` request, or the page `proxy.browser` opens, at an address the case has not observed the client
  request or link (a lead), unless the scope's rules allow leads (see [Acquisition](#acquisition));
- a step that belongs to another role (above), and a review whose notes are too short or name none of the ids the
  finding cites;
- any step that would change a closed case, except those listed in
  [Closing and reopening a case](#closing-and-reopening-a-case), and closing a case while a derived artifact is still
  open;
- a write to a state file changed outside nebula, until it is adopted;
- a change to a task someone else holds (claimed or blocked by them) without `force=true`;
- a path in the case's `.nebula/` folder, a record in `evidence/`, or an artifact's `derived.json` or
  `MANIFEST.sha256` given as evidence, a path inside the case that a link leads out of, and any write through a link;
- sealing, failing or discarding a folder that is not one of the case's artifacts, or is a link;
- a review by a finding's author, a co-author or one of their panes or sessions, and a verdict (`verified`,
  `refuted`, `needs-work`) set through `finding.update` rather than `finding.review`;
- a case created inside another case (nothing is recorded, since no case is made).

A refusal says what to do next, and names nobody's command: an agent that needs more scope asks the lead. A mistake in
the call, such as a folder that does not exist, a malformed date or a second seal, is an error. On the command line
both print the reason and exit with code 1 (`nebula-fx call` tells them apart: 3 for a refusal, 1 for an error), and
an MCP tool returns them as errors, a refusal starting with `refused:`. A method that only reads makes no entry of its
own, so its refusals are not in the log either.

### Case, evidence and records

- `case.create`, `case.info`, `case.list`, `case.open`, `case.update`, `case.scope`, `case.verify`, `case.repair`,
  `case.adopt_state`, `case.custody`, `case.secrets`, `case.dashboard`
- `evidence.add`, `evidence.transfer`, `evidence.list`, `evidence.get`
- `derived.begin`, `derived.seal`, `derived.fail`, `derived.annotate`, `derived.list`, `derived.get`
- `finding.add`, `finding.update`, `finding.review`, `finding.list`
- `task.add`, `task.update`, `task.list`, `timeline.add`, `timeline.list`
- `activity.record`

`case.scope` changes the authorization and its targets. `add_hosts` and `remove_hosts` change the host list, and the
same goes for `packages` and `devices`. `hosts`, `packages`, `devices` and `rules` replace a whole list. `add_rules`,
`lab_devices` and the authorization fields (`authorized_by`, `reference`, `granted`, `expires`, `statement`) change
one field. Replacements apply first, then additions, then removals, and an unknown field is an error. Widen the
scope only when the authorization covers it. The change starts from the scope the custody log recorded, and the
custody entry keeps the scope before and after it.

A host pattern that covers far more than an engagement names is refused unless the call says it is meant with
`broad=true`; the custody entry then lists it under `broad_hosts`. Broad are an IPv4 range wider than `/8`, an IPv6
range wider than `/16`, and a whole top-level domain, also behind a common second level (`*.com`, `*.co.uk`,
`*.gov.br`). `*` alone is not a host pattern at all. `case.create` takes `broad=true` the same way.

Rules of engagement are free text: each value is one rule, never split at its commas (`rules='Monday to Friday,
09:00-18:00 BRT'` is one rule; give a JSON array, or one rule per line, for several). The same holds for a finding's
`steps`. Two rules widen what the work may do as much as the authorization's own words, so they are set the same
way, by the examiner or by the lead with the examiner's approval: one that starts "Credentials found in evidence may
be used" (see [Credentials in the record](#credentials-in-the-record)) and one that starts "Leads may be requested"
(see [Acquisition](#acquisition)), each followed by what it allows (letter case and spacing aside; "Leads may not be
requested" is neither).

An `expires` earlier than `granted` is refused, with the scope left as it was: an authorization cannot end before it
starts. Change both in one call when both move, and leave `expires` empty for no end. To record an authorization
that has already lapsed, set both dates; active steps are then refused.

Package names are case-sensitive, as on Android: `com.Example.App` is another app than `com.example.app`. A package
is kept as given and compared exactly, and `remove_packages` takes the stored spelling. It is segments of letters,
digits and `_` that each start with a letter, at least two (`com.example.app`), or a prefix ending in `.*`
(`com.example.*`). Anything else is refused by `case.scope`, and a step that names one is refused.

```sh
nebula fx case.scope add_hosts=cdn.example.com remove_packages=com.example.legacy expires=2027-06-30
nebula fx case.scope granted=2027-01-04 expires=2027-03-31
```

A host or URL that tools could read differently is never in scope: one with user info, a backslash, spaces or control
characters, `%` or non-ASCII in the host, an IPv4 address in any form but dotted decimal (`0x7f.0.0.1`,
`2130706433`), a bad port or a trailing dot. Tools get the host or URL as it was checked: lowercase, without user
info, without a fragment.

`derived.begin` opens an artifact for work no method does (tshark on a sealed pcap, a script of your own) and returns
its `id` and its folder as `dir`, relative to the case (`derived/D-0007-tshark`). Write only into that folder, then
`derived.seal` it, or `derived.fail` it with the reason when the tool failed. An artifact is sealed once, and a failed
one stays as it is. `derived.begin` records who began the artifact (`begun_by`) and, when the harness names one, its
session (`begun_session`). `derived.get` and `derived.list` return both; for an open artifact they are what the
`derived.begun` entry recorded, whatever its `derived.json` says now, and the seal puts them back the same way.
`derived.list` gives each artifact's folder in `dir` (absolute, like `derived.get`'s `path`), open ones included.

`derived.annotate` adds a correction or an annotation (`type=correction|annotation`, at most 4000 characters) to a
sealed or failed artifact without touching it: a summary that turned out wrong, a caveat. It is kept in the custody
log, shown by `derived.get` under `annotations` and printed with the artifact in the report. An open artifact is not
annotated: seal or fail it first.

```sh
nebula fx derived.begin kind=tshark inputs=E-0004 tool=tshark command="tshark -r capture.pcap -q -z conv,tcp"
nebula fx derived.seal id=D-0007 summary="TCP conversations of the emulator capture"
nebula fx derived.fail id=D-0008 reason="tshark could not read the capture"
nebula fx derived.annotate id=D-0007 type=correction text="The capture also holds DNS; the summary counts TCP only"
```

`evidence.transfer` records a handover of a piece of evidence: who gave it (`from`), who received it (`to`), why
(`reason`), and optionally how (`method`), where (`location`) and under which form or ticket (`reference`). The
original's SHA-256 is checked again at the handover, and a changed original is refused. The evidence record itself
never changes; the handover is a custody entry (`evidence.transferred`).

```sh
nebula fx evidence.transfer id=E-0001 from="Jane Roe, CISO" to="examiner" reason="Delivery for the review" method=upload
```

`finding.add` records `confidence` as `unstated` unless the author gives one. `finding.update` on a reviewed finding
(verified, refuted or needs-work) whose content changes sends it back to draft for a new review. A withdrawn finding
must be set back to draft (`finding.update status=draft`) before anyone reviews it.

`task.update` claims, blocks, finishes or drops a task (`open`, `claimed`, `blocked`, `done`, `dropped`):

- A task someone else holds (claimed, or blocked by them) is theirs to change. Only the lead or the examiner takes it
  over, with `force=true`, and the custody entry records whom it was taken from.
- A task is claimed or finished only once its dependencies are done; `force=true`, again the lead's or the
  examiner's, goes ahead anyway.
- Blocking a task nobody holds makes it yours, like a claim. Setting it back to `open` makes it nobody's.
- `dropped` needs `reason=`, and records who dropped it.

A review task names the findings it covers: `task.add` and `task.update` take `findings=F-001,F-002` (each must
exist; on `task.update` the list replaces the old one). When `finding.review` records a verdict, every open reviewer
task (role `reviewer`, not done or dropped) that lists the finding notes it under `reviewed` (`[{id, verdict}]`), and
a task whose findings all have a verdict becomes `done`, with `done_by` and a result such as `F-001 verified, F-002
needs-work`. The review's answer names the tasks it changed (`tasks_updated`); if they could not be updated, the review
still stands and `tasks_problem` says why.

`timeline.add` takes a date and time with its offset (`2026-12-17T14:03:11Z`); a time without one is an error.

`finding.list` answers one short entry per finding (`id`, `title`, `severity`, `status`, the last review's `verdict`,
`evidence`, and `review_stale` when the review no longer holds); `id=F-003` gives one finding in full, `full=true`
every one in full, 10 a page. `status=` and `severity=` filter, `limit=` sets the page (default 100 summaries or 10
in full) and `after=` gives the page after a finding. `case.custody` gives the newest 50 entries (`last=` up to 100),
`before=<seq>` the page before an entry, `action=` (exact, or a prefix ending in `.` or `*`), `actor=`, `session=`
(the entries a harness session made, by `via.session`), `compact=true` (one short line per entry), `fields=` (entry
keys, such as `seq,action,details.outcome`) and
`after_close=true` (the post-closure journal), with `head` (`seq` and `hash`, the head to quote). Both answer an
object: the list (`findings` or `entries`), `shown`, `matching`, `total`, `truncated`, and when more is left `next`
(the call for the following page) and a `note`; each answer stays under about 40 KB.

`case.secrets` says where a credential found in evidence appears in clear in what the team writes and what the case
records, so that nobody types a value, or part of one, into a command to look for it. It reads the state files (a
place is a field: `findings.F-003.summary`, `tasks.T-002.title`), everything under `notes/`, `work/` and `reports/`,
every derived artifact's `derived.json` and the files of the artifacts begun with `derived.begin`, the custody log and
the post-closure journals (a place there is a line, and for an entry its `seq`). Evidence, and what tools made from
it, hold such values by nature and are not read; nor are binary files, links, and files over 32 MiB or past 512 MiB
in all (`skipped` names the links and the files left out for their size). Each place gives `file`, `field` or `line`,
the value's `fp` (the 8 hex digits its masks show) and `length`, and `match`: `value`, or `prefix` when only its first
characters are there; never the value. The answer adds
`places_total`, `truncated` (past 200 places), `values` (each value found, with how many places), `clean`, `checked`
(files and bytes), `register` (how many values, found ones and prefixes the case's register holds) and a `note`.
`all=true` also looks for values callers gave in their steps, marking each place `found` or not. It only reads, so it
records nothing. A place in the custody log is a step recorded before nebula knew the value; text the team wrote is
corrected by writing the mask instead.

```sh
nebula fx case.list
nebula fx case.open dir=~/cases/2026-12-17-example-app-review
nebula fx case.info
nebula fx case.custody last=20
nebula fx case.custody action=web. compact=true
nebula fx case.custody session=ses_0123456789abcdefghijklmnop fields=details.via
nebula fx case.secrets
nebula fx case.dashboard where=tab
nebula fx evidence.list
nebula fx evidence.get id=E-0001
nebula fx derived.list kind=strings
nebula fx derived.get id=D-0006
nebula fx finding.list status=draft
nebula fx finding.list id=F-003
nebula fx finding.update id=F-002 status=withdrawn
nebula fx task.add title="Map the API routes from the capture" role=web depends=T-001 detail="Use E-0002; done when routes are in the board"
nebula fx task.list role=web status=open
nebula fx task.update id=T-002 status=done result="D-0002 routes, F-003"
nebula fx timeline.add time=2026-12-17T14:03:11Z description="Login request over http" source=E-0002 kind=request
nebula fx timeline.list
nebula fx task.update id=T-005 status=dropped reason="The app has no web view; nothing to map"
nebula fx task.add title="Review F-001 and F-002" role=reviewer findings=F-001,F-002
nebula fx case.update status=closed conclusion="Two findings verified; see the report"
```

### Closing and reopening a case

`case.update status=closed` closes the case (the lead's or the examiner's). It is refused while a derived artifact is
still open: a capture or session that still runs is stopped first (`proxy.stop`, `frida.stop`, `emulator.stop`,
`native.lldb_stop`), other work is sealed (`derived.seal`) or failed with why (`derived.fail`). The custody log of a
closed case ends at the entry that closed it, so the head quoted at closing (`summary.closed.custody_ends_at` in
`case.info`) stays the head of the record.

A closed case refuses every step that would change it, with the reason, and the case store refuses writes to it.
What still runs:

- `case.update status=open` with `reason=`, which reopens it and records why (without a reason it is an error);
- `case.verify` and `report.build`;
- `activity.record`, since what happened is recorded whatever the case's state;
- every step that only reads, as before (it records nothing).

These steps, and every refused attempt, go to the case's post-closure journal, `.nebula/after-close.log`: entries like
the custody log's, numbered from 1 and hash-chained from the closing entry. `case.custody after_close=true` pages it,
`case.info` shows it under `summary.closed`, the dashboard and the report ("After the case was closed") show it, and
`case.verify` checks it (`after_close`). A step that began while the case was open records its end in the custody
log. Reopening seals the journal into the custody log: the reopening entry holds `after_close` (`file`, `entries`,
`sha256`, `closed_seq`), and the file is kept as `.nebula/after-close-<closed_seq>.log` and checked against that hash.

Active steps on a closed case are refused because the authorization counts as no longer in force.

```sh
nebula fx case.update status=open reason="The client sent a second build to examine"
```

### Started steps

An active step writes a `started` custody entry before it reaches its target. If that entry cannot be written, the
step does not run. The entry that records how it ended refers back to it (`started_seq`). A step that never recorded
its end (nebula was killed, the machine lost power) leaves only its `started` entry: `case.verify` lists it under
`unfinished`, and the report lists it under the unfinished steps.

### Activity the harness saw

`activity.record` is for the agent's harness, not the agent: it records an action the harness observed outside
nebula's methods. `kind` is one short word: `shell` (`command`, `exit`, `cwd`), `fetch` (`url`), `search` (`query`),
`edit` or `write` (`path`), `subagent` (`agent`, `child_session`), `approval` (`action`, `reply`: once, always or
reject), `session`, `blocked` (`reason`: a step the harness refused) or `other`, with `summary`, `tool` and `details`
for the rest. Credentials are masked as in every entry. It works on a closed case too, into the case's post-closure
journal. The report lists blocked activity and rejected approvals among the refused steps.

The opencode case plugin writes these records itself (the agents are not offered the method): `shell` with the
command, exit code and folder; `fetch`, `search`, `edit` and `write`; `subagent` with the agent and the child session;
`session` when a subagent session starts, recorded with that session's own identity in `via`, and when a session
another opencode process worked on goes on in this one (`details.resumed`, see below); `blocked` with the
tool, the URL or the whole command, and the reason (a shell command, a fetch, an edit or a Code Mode call it
refused); `approval` with the action, the reply and the tool; `isolation` once per opencode start, with what runs in
the case besides nebula (`details`: `plugins` still loaded and `mcp_connected`, by name; `mcp_kept_out`, how many of
your MCP servers it kept out, never their names; the opencode version; and `process`, the opencode process it runs
in); and `result` when it kept a large tool result in the case (`tool`, `path` under `.nebula/results/`, `details`:
`bytes`, `lines` and `sha256`). Paths in these records and in the plugin's messages are relative to the case folder,
or start with `~` for the home folder. Other harnesses may record any other short word as `kind`.

Every call the plugin makes names the opencode process it comes from (`NEBULA_HARNESS_PROCESS`, kept in `via.process`
as `<pid>@<start time>`). Its facts are in the `isolation` record: `id`, `pid`, `started` (UTC), `mode` (`service`,
opencode's shared service, `opencode serve --service`, which the TUI starts and every client uses unless told
otherwise; `standalone`, the private `opencode serve --stdio` that `--standalone`, or `opencode run` with no service
running, starts for one command; `server`, another `opencode serve`; `unknown`) and `opencode`, the version. The first time a process handles a session
that already has entries from another process (another `via.process`, or none), the plugin records `kind=session`
before anything else of that session: "resumed in another opencode process: the shared service (pid ..., started
..., opencode ...); its earlier steps were made by process <id>", with `details` `resumed: true`, `process` (its
facts), `previous_process` and `earlier_entries`. opencode's shared service resumes a case's interrupted sessions by
itself after a crash or a restart, with its own environment and with its approvals going to whoever uses it; nothing
refuses that work, but it is on the record, and `team.status` and `team.context` warn about it (see
[Team](#team-team-and-the-case-kit)).

A harness that keeps a tool result too large for it to carry in the case (the opencode plugin: `.nebula/results/`,
owner-only, never overwritten) records it with `kind=result`, `tool`, `path` and `details` (`bytes`, `lines`,
`sha256`). `case.verify` lists each such file under `results` and checks it (missing, a link or changed is a problem;
`hash=false` compares the size); a result recorded after closing is read from the post-closure journal. The report
counts them in the integrity statement and lists them in Appendix B (`kept_results` in the twin).

```sh
nebula fx activity.record kind=shell command="tshark -r capture.pcap -q -z conv,tcp" exit=0 summary="TCP conversations"
```

### Credentials in the record

What a call writes into the custody log has its credentials masked at any depth: its parameters, a short result, an
error. That covers header values (also as `[name, value]` pairs, the form Frida's `observe-http` log and the capture
addon's `flows.jsonl` use), cookies, URL user info and query values, fields named like credentials, and anything a
secret rule finds. The store's own entries are masked the same way: titles, purposes and conclusions, scope rules and
the statement, evidence names, sources and descriptions, findings and their reviews, tasks, timeline events, and the
command or reason of a sealed or failed artifact. Ids, hashes, sizes and counts stay exact, and the authorization
stays legible (who authorized, the reference, the dates).

What an agent writes into the case (the case's title, purpose and conclusion, findings and their reviews, tasks,
timeline entries, evidence descriptions, an artifact's summary, command, reason and annotations) is masked as it is
stored only where it holds a credential found in evidence (see the register below) or a value in a strict key or
token format (cloud and API keys, tokens, JWTs, private keys, `user:password@` in an address). The answer lists those
masks' fingerprints under `masked`, with a `masked_note`. The rest stays as written, placeholders included, and
`case.json`, `scope.json`, `findings.json`, `tasks.json`, `timeline.json` and the evidence records keep it: never
paste a credential there. The one form to name a secret is its mask, `AKIA…(20 chars, fp d5a5c710)`, or "the value
with fingerprint d5a5c710".

A command line is masked wherever it appears (a parameter such as `android.shell`'s `command`, an argument list, a
tool's command line in custody, an error):

- curl's `-u`, `-U`, `-b` and `-H` (also in clusters and with the value attached, `-sSu user:pw`), and HTTPie's `-a`;
- `--user` (run by an HTTP client, or a `user:password` value), `--proxy-user`, `--cookie`, `--oauth2-bearer`,
  `--auth`, and any long flag with a word such as `password`, `pass`, `token`, `secret` or `api-key` in its name
  (`--password`, `--http-password`, `--ks-pass`);
- single-dash credential flags of any tool: `-password`, `-passwd`, `-passphrase`, `-token`, `-secret`, `-apikey`,
  `-api-key`, `-authtoken`, keytool's `-storepass`, `-keypass`, `-srcstorepass` and `-deststorepass`, openssl's
  `-pass`, `-passin` and `-passout`;
- `sshpass -p <pw>` (attached or not) and the attached `-p<pw>` of the MySQL and MariaDB clients;
- header values in `-H`, `--header` and `--proxy-header`, except plain headers (Accept, User-Agent, Content-Type,
  ...); header names stay, and `Sec-*` and `Access-Control-*` headers are not credentials;
- a QEMU `<name>-secret=<id>` option, since its value could be a secret as well as an id.

Flags that are not credentials stay readable (`-p 8080`, `ssh -p 22`, `pm --user 0`, `git -b`), and so do values that
only point at a credential (`env:NAME`, `file:path`, `fd:N`, `stdin`, `-H @file`), switches such as `--no-password`,
`--ask-pass`, `--password-stdin`, `--password-file` and `--cookie-jar`, and flags whose name ends in `-file`, `-env`,
`-jar`, `-stdin`, `-fd` or `-url`. A lone `mysql -p` is followed by its prompt, so the next argument is not taken for a
password. Unquoted values that are code or prose are not taken for credentials: types in demangled C++, declarations
(`token: string;`), references (`${TOKEN}`, `process.env.TOKEN`), format fields (`%s`), placeholders in angle brackets
(`<your-token>`, up to 64 characters) and switch values (`password=on`, `token: true`; on, off, yes, no, true, false,
enabled, disabled). Names of several words that end in `file`, `files`, `path`, `name`, `type` or `size`
(`password_file`, `key file`) are not credential names. A quoted value after a credential name is always masked.

In URLs, user info (any scheme) becomes `***`, and query values are masked in the custody log; records that show a URL
as fetched (`web.acquire`) mask only the credential-shaped ones (a token, a session id; `page=2` stays), keeping
placeholders such as `{id}`, `${x}` and `:id`. A path segment shaped like a credential (a long token, a JWT) and a
`;name=value` path parameter with a credential name (`;jsessionid=`, `;sid=`, `;token=`) are masked too (only the
value: the segments after it stay, also in the addresses `web.bundle`, `apk.strings` and `native.triage` list), as is a
fragment that holds `=` or a token. `Authorization` values are masked after `Bearer`, `Basic` or `Token`, also in
prose; with `Digest` everything after the scheme is.

Methods that report secrets they find (`web.bundle`, `apk.strings`, `native.triage`, `android.logcat`, ...) mask them
the same way, and so does the report. A masked value reads `<lead>…(N chars, fp 1a2b3c4d)`: at most four leading
characters, the length, and a fingerprint keyed by the case's own secret (`.nebula/secret.key`), never a plain hash.
The same value has the same fingerprint everywhere in a case, and the fingerprint means nothing outside it. Masking
is stable: a mask that is already in a text is left as it is when the text is masked again, and a value written next
to one is still masked. The clear value stays in the evidence. Pass credentials in files (`headers_file=`) rather
than in parameters.

Every value nebula masks that looks like a credential (8 to 512 characters, one word, not only digits, not a SHA-1,
SHA-256 or SHA-512, not an opencode session id, and random enough) is remembered in the case's register,
`.nebula/register`: one line per value with its keyed fingerprint, its length and whether it was found or given, never
the value. The file is owner-only, only appended to, never read or written through a link, and read only up to 64 MiB.
A remembered value is masked wherever it shows up later in the case, with the same fingerprint, even where no rule
would have caught it (a token from a bundle repeated in a shell command).

A value found in evidence also leaves its prefix in the register: the keyed fingerprint of its first 8 characters,
with the value's own fingerprint and length (a line `<prefix fp> <n> prefix <fp> <length>`), never the characters.
A word, or a part of a word after punctuation, that starts with those characters is then masked to the end of the
word, in the custody log and in what agents write (`grep -c 'AKIACODEEXAMPLE'` is recorded as
`grep -c 'AK…(15 chars, fp …)'`): what an agent types to look for a value without typing all of it. To keep ordinary
text out of it: the 8 characters hold at least 4 past the part every value of a format shares (a Stripe `sk_live_`
key keeps 12, a `github_pat_` token 15), no prefix is kept for a JWT (its first part is a header many tokens share) or
for a value that starts like a word (lowercase letters, or a capital and lowercase letters, as `Password...`), a word
that reads as one is never masked as a prefix, and shorter text is not. A prefix is never registered as a value of its
own, and a request that carries one is not refused for it (only a whole value is a credential). Only values found
from now on leave a prefix. `case.secrets` finds prefixes too.

A value masked while evidence was examined (`apk.*`, `native.*`, `frida.*`, `web.*` but `web.acquire`,
`android.logcat`, `android.pull`, `android.pull_apk`, `android.shell` and `proxy.stop`) is marked *found*, unless the
examining call's own parameters held it (a command echoed back by the device). A credential found in evidence is a
finding, not a key: an active step whose parameters carry one (a token in a URL, a command for a device, a script) is
refused, and so is a `web.acquire` request that carries one in its URL, a header, `headers_file` or the user agent.
Nothing is sent, and the refusal is recorded. A scope rule that starts "Credentials found in evidence may be used"
allows them; it is part of the authorization, so only the examiner, or the lead with the examiner's approval, adds
it.

Harness session ids stay legible: under `session`, `parent_session`, `child_session` and `editor_sessions`, an
opencode `ses_` id, a UUID, a case id (`D-0012`) or a few short plain words are kept, and a `ses_` id is never masked
anywhere. Other values under those names (a web session cookie) are masked.

A tool's error message that goes into custody or a report has absolute paths replaced by `<path>` (also `~/...` and
Windows paths), since a path can name a client or a project the case has nothing to do with. The tool's own path, the
case folder and the system's folders (`/usr`, `/etc`, `/dev`, `/proc`, `/sys`, `/bin`, `/sbin`, `/lib*`) stay;
`/dev/shm` and `/dev/mqueue` do not. A broken `forensics.json` pin is described the same way: the pinned path stays,
any other path is `<path>`, and a step's error calls the file "nebula's forensics.json" (`toolkit.doctor`, which is
for the examiner, gives its path). The `apk.*` methods, `apk.extract`'s messages for the entries it
could not extract included, show a tool's output with the case folder as `<case>`, paths inside it relative to it and
other paths as `<path>`.

### Tools on this machine

`nebula fx toolkit.doctor` lists every tool the methods use, with its `status`, its version and how to install it. The
status is `ok`, `missing`, or `broken`: found, but its version query fails to start, crashes, times out after 20 s or
exits non-zero, as an apktool wrapper whose jar is gone does. A broken tool shows `found: false`, its path and the
problem, and the answer counts them in `broken`. `versions=false` skips the version queries, and with them this check.
Records never show a broken tool's error message as its version. Each tool also says which methods use it (method
names, `apk.decompile`): `needed_by` lists those that cannot run without it, `optional_for` those that run without it
and say what they could not check, and `needed_when` narrows it where it applies (only for some images, say). When a
tool is missing or broken, or a pin has a problem, `to_add_a_tool` tells the examiner how to add one: install it, or
pin it in `forensics.json`.

A method whose tool is missing fails with `<tool> is not installed (<what it is for>)` and the advice that an agent
asks the examiner, through the lead, rather than looking for it elsewhere on the machine; `toolkit_doctor` shows what
is installed and how to add it. Errors name neither your home folder nor the config folder.

`nebula fx toolkit.install_script` makes a shell script that installs the missing tools on Arch Linux (pacman, an AUR
helper, uv tools and the Android SDK manager) and returns it as `script`, with the package lists (`pacman`, `aur`,
`uv`, `android_sdk`) and `repair`. It runs nothing but the found tools' version queries. Broken tools are listed in
the script as comments with the reason and how to reinstall them, since `pacman -S --needed` would skip them. Without
yay or paru, the script prints the AUR steps to do by hand and exits with code 1 there. It writes no file at a path
you give (`path=` is refused: it could overwrite case records or anything else). `save=true` keeps the script in the
case as a sealed derived artifact (kind `toolkit-install-script`, file `install-forensic-tools.sh`). Read it, then
run it yourself.

`nebula fx toolkit.clock` records this workstation's clock in custody, so the times in the case can be weighed: the
UTC and local time, the time zone and its offset, whether NTP keeps the clock in sync, the sync service and server,
how far off the service says the clock is, and whether the hardware clock keeps local time. It reads `timedatectl
show`, `timedatectl timesync-status` and `chronyc tracking` when they are there (5 s each), each recorded as a tool run
(`tool.run`), lists what it read under `sources`, and reports what none of them says as `unknown`. It never sets the
clock.

Tools are found on `PATH`, then in `~/.local/bin`, in the Android SDK (`ANDROID_HOME`, `ANDROID_SDK_ROOT` or
`~/Android/Sdk`) and in Ghidra's folder (`GHIDRA_INSTALL_DIR`). `NEBULA_FX_TOOL_DIRS`, a list of folders separated
like `PATH`, replaces those extra folders whenever it is set, even when empty (Windows cannot hold an empty variable:
name a folder that does not exist there); `PATH` is still searched. In the SDK
the newest `build-tools` version is searched first (`apksigner`, `aapt2`, `dexdump`).

`dexdump` is a toolkit tool that no method runs: agents run it on the DEX files of a decoded copy (`apk.decode`),
never on the original, and `toolkit.install_script` installs it with the build-tools.

`~/.config/nebula/forensics.json` pins a tool to one binary: `{"tools": {"jadx": "/opt/jadx/bin/jadx"}}`. A pin may
start with `~/`, a relative path is read from the config folder, and a bare name (`gdb-multiarch`) is looked up like
a tool. A pin that leads to no executable is an error, never a reason to run another copy: methods that need the tool
refuse with the problem, and `toolkit.doctor` shows it.

Every tool run in a case is recorded in custody (`tool.run`): the tool, its version, the command line with
credentials masked, the exit code, how much output it wrote, and the locale and time zone it ran with. A tool that
runs past its time limit is stopped with every process it started. A capture that ends on its duration
(`android.logcat seconds=`) ends normally.

### Reproducibility

Every tool runs with `LC_ALL=C.UTF-8` (`C` on a system without C.UTF-8), `TZ=UTC` and no `LANGUAGE`, so its messages,
dates and sort orders are the same on every examiner's machine. gdb's pane gets the same locale and time zone.

nebula's own build goes into the record: the derived artifacts nebula's own readers make (`web.*`, `apk.triage`,
`apk.manifest`, `apk.strings`, `apk.decode decoder=nebula`, `native.triage`) record its version and build, and the
report prints the build in its header, the case card, the tool inventory and its appendix, and in its JSON twin
(`nebula_build`). Each of those artifacts shows the build that made it next to its version, in the derived artifacts
table and the tool inventory (the record keeps it as `build` for `web.*`, `tool_build` for `apk.*` and `nebula_build`
for `native.triage`). The build is the source's `git describe`, with `-dirty` when the source had uncommitted changes,
or what the packager set (see CONTRIBUTING.md).

Such a result is reused (`reused: true`) only when the same nebula made it: the same version and build for `web.*`,
for nebula's own `apk.*` work and for `native.triage`. `force=true` always does the work again.

## A typical investigation

An Android app and its backend, from one terminal. Agents make the same calls through the MCP tools. The ids below
are examples; every call returns the real ones.

1. **Authorize, scope and acquire.** Open the case and take the app in as evidence.

   ```sh
   nebula fx case.create title="Example app review" authorized_by="Jane Roe, CISO" reference=PO-1234 \
       expires=2027-03-31 hosts=api.example.com,*.example.com packages=com.example.app
   cd ~/cases/2026-12-17-example-app-review
   nebula fx toolkit.clock                  # this machine's clock and its sync, for weighing the case's times
   nebula fx evidence.add path=~/delivery/app-release.apk source="vendor delivery, 2026-12-15" description="release build under review"
   ```

2. **Capture.** Start the recording proxy, boot a lab emulator behind it, add the proxy's CA and install the app from
   the evidence. Use the app as the test user, then stop the capture: its HAR becomes evidence and its routes are
   mapped.

   ```sh
   nebula fx emulator.create name=lab33 image='system-images;android-33;google_apis;x86_64'
   nebula fx proxy.start port=8080
   nebula fx emulator.start avd=lab33 proxy=127.0.0.1:8080 writable_system=true
   nebula fx android.install_ca serial=emulator-5554 system=true
   nebula fx android.install serial=emulator-5554 evidence=E-0001
   # use the app on the emulator as the test user
   nebula fx proxy.stop                     # the HAR becomes E-0002
   ```

3. **Static work.** Take the APK apart without running it.

   ```sh
   nebula fx apk.triage evidence=E-0001
   nebula fx apk.manifest evidence=E-0001   # manifest.md in D-0005
   nebula fx apk.strings evidence=E-0001
   ```

4. **Dynamic work.** Observe the running app, and keep its log.

   ```sh
   nebula fx frida.server serial=emulator-5554 path=~/tools/frida-server-16.5.2-android-x86_64
   nebula fx frida.run device=emulator-5554 package=com.example.app script=observe-http
   # log in as test user A
   nebula fx frida.stop summary="login as test user A"
   nebula fx android.logcat serial=emulator-5554 package=com.example.app seconds=60
   ```

5. **Findings.** Record what the evidence shows, tied to it, with the steps to check it again.

   ```sh
   nebula fx finding.add title="The app allows cleartext traffic to api.example.com" severity=medium \
       category=MASVS-NETWORK-1 evidence=E-0002,D-0005 \
       summary="network_security_config.xml permits cleartext for api.example.com, and the capture shows a login over http" \
       steps='["Read the cleartext rules in D-0005 manifest.md", "Find the http:// login request in E-0002"]'
   ```

6. **Review.** Another role checks the finding from its own pane (the reviewer, launched with
   `team.launch role=reviewer`).

   ```sh
   nebula fx finding.review id=F-001 verdict=verified notes="Re-read the config in D-0005; found the http:// login in E-0002"
   ```

7. **Verify.** Check the whole case and keep its custody head outside it.

   ```sh
   nebula fx case.verify | jq -r .chain.head > ~/case-heads/example-app-review.txt   # or copy chain.head by hand
   ```

8. **Report.** Build the report against the head you kept. It opens next to the panes when nebula runs.

   ```sh
   nebula fx report.build title="Example app review" head=$(cat ~/case-heads/example-app-review.txt)
   ```

## Web

### Captures and routes

`web.import_har` takes a HAR export (browser DevTools, mitmproxy, Burp, ZAP) as evidence, with the method "HAR
import" and the HAR's creator as the tool, and maps it with `web.routes`. A file that is not a HAR is refused before
it is acquired.

`web.routes` builds the route inventory. For each host, method and path template (`/users/{id}`) it records the
request count, the status codes and the response types. It records query parameter and body key names, and how
requests authenticate: the Authorization scheme, and cookie and header names, never values. It also records GraphQL
operations, WebSocket upgrades, first and last seen, the attributes of every cookie a route sets (Secure, HttpOnly,
SameSite, Path, Domain, expiry; `routes.md` reads "sets sid (no Secure; HttpOnly; SameSite=Lax; Path=/)"), and
whether each route is in scope, plus a summary per host. Hosts are shown in their ASCII form (`xn--`). Names that are
really values are masked, for example a token sent as a bare query string or a JWT used as a JSON key. The inventory
is written to `routes.json` and `routes.md` (derived kind `routes`), and the answer holds the busiest routes
(`limit`). The same HAR, host filter and scope reuse the last inventory sealed by the same nebula unless
`force=true`. An inventory that fails while it is written is closed as failed and never reused.

A HAR or text file is read only when it is a regular file of at most 256 MiB, and a `headers_file` of at most 64 KiB; a
folder, device, FIFO or socket is never read.

```sh
nebula fx web.import_har path=~/captures/checkout.har description="Checkout as test user A, Chrome DevTools export"
nebula fx web.routes evidence=E-0001 host='*.example.com' limit=50
```

### Acquisition

`web.acquire` is the one web method that reaches a target. It fetches one URL with curl: a GET with a 60 s limit,
without `~/.curlrc`, and redirects reported but not followed. It keeps the response body as evidence (method "http
get (curl)") and, as its children, the request as curl sent it (`<name>.request.txt`: the request line and every
header in the order sent, curl's own included, credentials masked), the raw response headers and, for https, the
certificate chain. A response that is not a success is named for what it is (`404 sitemap.xml`). Every URL keeps its
own request item even when its body is the same bytes as another's; the body record then lists the new name under
`acquired_as`. The record holds the status, the URL fetched, the final URL, the content type, the remote address, the
request and response headers, the size, the timings and the TLS verification result.

The URL's host, and a Host header if one is given, must be in scope. curl fetches the URL exactly as it was checked:
lowercase scheme and host, ASCII host, no fragment. The Host header is sent as the host it was checked as. A
redirect's Location is reported with whether it is in scope; acquire it next if it is. `user_agent=` sets the
User-Agent (not together with a User-Agent header), and a header without a value is refused.

The request never goes through a proxy the environment names: the proxy variables are cleared and curl gets
`--noproxy '*'`. `proxy=http://host:port` sends it through an HTTP proxy that must be in scope (no user info, no path);
the record keeps the proxy, whether curl used it, and `acquired_from` reads `<host> via proxy <host:port> (<ip>)`. For
https, the record also says which of `CURL_CA_BUNDLE`, `SSL_CERT_FILE`, `SSL_CERT_DIR`, `SSLKEYLOGFILE` and
`CURL_SSL_BACKEND` were set (`http.tls.environment`): a CA file by its SHA-256, never its path, and `SSLKEYLOGFILE` as a
warning that curl wrote the session keys to a file.

A request goes only to an address the case has observed: what its own records show the client requesting or
linking, made again from those records at each request (so it cannot drift from them):

- the root (`/`) of an in-scope host and its standard well-known files (`/robots.txt`, `/sitemap.xml`,
  `/.well-known/security.txt`, `/favicon.ico`), without a query and on any port;
- a URL acquired before (any acquisition of the same bytes), and the `Location` of a redirect it answered;
- the links, forms, scripts and other references (`href`, `src`, `action`, `formaction`, `poster`, `data`) of the
  pages acquired, resolved against the page's URL and its `<base href>`; the `<loc>` entries of an acquired sitemap;
  the `Sitemap:` lines of an acquired robots.txt (never its `Allow` or `Disallow` lines, which name paths, not links);
- the observed addresses (`to_request`, the addresses labelled `observed`, the page's scripts, the source map) of
  sealed `web.bundle` artifacts made from a file `web.acquire` fetched, and the GET routes of sealed `web.routes`
  artifacts made from a HAR imported with `web.import_har` or built from a proxy capture: what the target served and
  what a capture recorded, not a file the team added by hand or a source recovered from a map. Each is read only
  while the artifact is as its seal recorded it (its `derived.json`, `MANIFEST.sha256` and the file itself against the
  custody log and the manifest; a changed one is not read, and the refusal says so).

A `{placeholder}` in such an address (`/api/v1/users/{n}`, `/export?format={f}`, a route's `{id}`) matches one path
segment or query value, not `.`, `..` or one with a `/`, whose value appears as a whole token in the text of something
the case acquired (a response body, a bundle, a HAR, an app's resources; not the request and response headers of an
acquisition): a value the client shows. Otherwise the query must be the same set of parameters; a route's may be any
of the parameters it was seen with. With a Host header, the address is the one on the host it names. Anything else is
a lead (a path from robots.txt, a comment, a string no call uses, a guess): refused and recorded ("<url> is a lead, not
an address the case has observed ... Nothing was sent"), unless a scope rule starts "Leads may be requested", which
only the examiner, or the lead with the examiner's approval, adds (`case.scope add_rules="Leads may be requested: the
two paths robots.txt disallows, GET only"`). The scope check still comes first, whatever the rules say. A request to
the root of an in-scope host on another port is not a lead: the scope names hosts, not ports.

A URL with user info is refused. Put credentials in a file passed with `headers_file`; its contents never reach the
custody log, and curl reads them from a file rather than from its command line. Targets outside the scope and URLs
with user info are recorded in custody as refused, before any tool runs. Records and results show the URL as fetched
with only credential-like values masked (a token in the query or the path, a session id; `page=2` stays), the custody
log masks every query value, and request headers are masked except plain ones (Accept, User-Agent, ...).

```sh
nebula fx web.acquire url=https://app.example.com/static/js/main.js headers_file=~/case-secrets/session-headers.txt description="Main bundle as served to a logged-in user"
nebula fx web.acquire url=https://app.example.com/api/health proxy=127.0.0.1:8080
```

### Bundles and source maps

`web.bundle` reads a JavaScript bundle or an HTML page without running it, minified files included. It reports:

- URLs, API paths, hosts (ASCII form) and IPs with line and column (credential-like values masked), each host marked
  in or out of scope;
- network call sites (fetch, axios, XMLHttpRequest.open, $.ajax, WebSocket, EventSource, sendBeacon) with their URL
  argument (the second one for `XMLHttpRequest.open`, the `url` property of an options object) and, when the file
  tells, the address it resolves to: `config.apiBaseUrl + "/me"` with `apiBaseUrl` a constant. Every call's address
  is listed among the endpoints, with the call it came from;
- GraphQL operations, bundler and framework hints, and config-like keys (apiUrl, baseURL, endpoint, ...);
- for HTML, the `<script src>` list and the inline scripts.

Credential-like values are reported masked, with a fingerprint. An inline source map is extracted to `inline.map` in
the artifact. Output goes to `bundle.json` and `bundle.md` (kind `bundle`).

Every address `web.bundle` lists carries a `label` and a `reason`:

- `observed`: the client's own code requests it (a call site that resolves to it, with the call kind in `call`; a
  link, form action or script of the page; the source map the file names). An in-scope one has `in_scope: true` and
  `request`, the absolute URL to request on the origin that served the file.
- `lead`: a string that no call requests (a constant, a client-side route, a message, a comment, or a piece of an
  address a call builds, named in `part_of`).

A fetch or XMLHttpRequest address built from a literal and a variable resolves to a template (`"/export?format=" + f`
is `/export?format={f}`). Call sites say which headers the code sends (`sends_headers`) and its credentials mode
(`credentials`, `include` when it sends the browser's cookies). `to_request` lists each in-scope observed address
once, with the URL, the call, where it is, and a note when the code sends a credential or fills in a value;
`bundle.md` opens with them ("What the client requests (observed)"), and `labels` states the rule. Out-of-scope
addresses are recorded, never requested. Observed addresses are requested plainly (no credential found in evidence, no
parameter value the code does not show), which an observation-only authorization allows; `web.acquire` takes them
from the sealed artifact (see [Acquisition](#acquisition)) and refuses a lead unless a scope rule allows leads.

`web.sourcemap` writes every source a map carries (v3, index maps included) under `sources/` with a sanitized
relative path (`webpack://`, `file://` and every `..` dropped). Nothing can land outside that folder. `sources.json`
lists each path, its original name, size, SHA-256 and whether the map held its content. A path segment is cut at 200
bytes, at most 32 segments and 2000 bytes in all, and a name cut short keeps a hash of the whole. Given a file inside
a derived artifact, such as the extracted `inline.map`, it acquires that file as evidence that records the artifact it
came from and the original evidence as its parent. Run `web.bundle` on the recovered files for their endpoints and
secrets. `web.bundle` and `web.sourcemap` reuse an earlier result of the same nebula unless `force=true`;
`web.bundle`'s also needs the same scope hosts.

```sh
nebula fx web.bundle evidence=E-0003
nebula fx web.sourcemap evidence=derived/D-0004-bundle/inline.map
```

## Network capture (`proxy.*`)

`proxy.start` runs mitmdump in a pane with nebula's capture addon, which decides what the proxy may see by where the
traffic really goes. In `mode=scope`, the default:

- TLS is decrypted only when the CONNECT target is one of the hosts (default: every host of the scope), the SNI names
  one of them or none, and the server's certificate names a host of the scope. TLS to any other host passes through
  untouched, and a certificate that does not cover the name fails the handshake rather than being decrypted. A
  connection to an in-scope IP address without SNI is decrypted whatever its certificate names. CIDR ranges cannot be
  given to mitmproxy and are listed as `not_intercepted`.
- A request is recorded only when the host it is sent to is one of the hosts, whatever its Host header says. A flow
  whose Host header or SNI names another host is marked as a `mismatch`, with which names differ. A decrypted request
  for a host outside the scope is killed.
- Plain HTTP to other hosts is forwarded, not recorded. Each connection the addon leaves alone gets a line in
  `unrecorded.jsonl`: its destination, the CONNECT target, SNI and Host header it gave, the method, why it was left
  alone and what was done with it, never its content.
- A scope with no host the proxy can name is refused rather than recording everything; the refusal points to
  `mode=observe`, or to the lead for the scope.

`mode=observe` forwards, decrypts and records nothing: `unrecorded.jsonl` lists every host the client tried to reach
(CONNECT target, SNI, Host header), which answers whom an app talks to without contacting anyone. It needs the
authorization but no hosts, and refuses `hosts=`.

While it runs, the addon reads the case's scope again every 2 seconds. A host removed from the scope is no longer
intercepted, and once the authorization ends or the case is closed nothing is decrypted, recorded or forwarded. A host
added to the scope meanwhile is not picked up: the capture only narrows, so start a new one. These changes are kept
as scope events (`stopped`, `resumed`, `hosts_left_scope`, `hosts_back_in_scope`).

Flows go into a derived artifact (kind `proxy-capture`): `flows.jsonl` (one line per flow, with TLS details),
`bodies/` by SHA-256, `flows.mitm` (the recorded flows only, written by the addon), `unrecorded.jsonl`,
`capture.json`, and `nebula-capture.json` with the mode, the hosts and when the authorization expires, beside the
addon and a README. mitmdump itself writes no file there. These are the raw capture and hold the traffic in clear,
headers and cookies included; what nebula shows or records from them is masked.

`proxy.status` shows the mode, the address, the flows recorded so far, the hosts they went to, mismatches and the
latest flows (URLs without user info or query, never a header value), what was not recorded (`not_recorded`), whether
the addon still runs and its scope events, and the hosts no longer in the scope. Without a running proxy it shows the
last sealed capture.

`proxy.stop` sends Ctrl+C to mitmdump and waits (`wait`, default 20 s) until the addon confirms that mitmdump stopped.
Only then does it acquire the capture as evidence:

- in scope mode, `capture.har`, a HAR that nebula builds from `flows.jsonl` (creator nebula, bodies up to 1 MiB
  inline, each entry's destination and the names the client gave under `_nebula`);
- in observe mode, `unrecorded.jsonl`, if the client asked for any connection.

It writes a summary (what was not recorded, mismatches, scope changes while it ran, hosts no longer in the scope),
seals the capture and maps its routes with `web.routes`. When mitmdump's end cannot be confirmed, nothing is acquired
and the capture stays open: call `proxy.stop` again. A capture in which the addon never started is closed as failed,
with the pane's last lines, masked, as `pane.txt`. The HAR keeps the headers as recorded; the summary and the answer
show none of their values. If `summary.json` or `summary.md` in the capture folder is a symbolic link, `proxy.stop`
is refused before anything is acquired, and the capture stays open: remove the link and call `proxy.stop` again, and
the capture is acquired once.

`proxy.ca` describes the mitmproxy CA: its SHA-256 fingerprint, the SPKI hash Chromium takes, and the file name an
Android system store gives it. It never returns a private key. With `path=`, the file is read only when it is a
regular file of at most 1 MiB, and a file in any case's `.nebula` folder is refused, whether the path leads there
directly or through a link, and whether the file exists.

`proxy.browser` opens a clean Chromium profile through the proxy, trusting only the proxy's CA key:

- The url must be http(s) and in scope, and the browser opens it as checked (lowercase host, no fragment).
- A URL with user info or a credential in it is refused, and so is a lead: the page it opens is a request like
  `web.acquire`'s, so it must be an address the case has observed (the host's root, a link of an acquired page, ...;
  see [Acquisition](#acquisition)) unless a scope rule allows leads. What you then do in the browser is yours.
- A proxy that is still starting, or one in observe mode, is refused.
- The profile artifact (kind `browser-profile`) holds the session's cookies and storage: seal it when you are done.

```sh
nebula fx proxy.start port=8080 hosts=example.com,api.example.com
nebula fx proxy.start mode=observe       # whom does the app talk to? nothing is forwarded
nebula fx proxy.status recent=20
nebula fx proxy.browser url=https://example.com/
nebula fx proxy.stop wait=20
nebula fx proxy.ca
```

## Android packages (`apk.*`)

Static examination of APKs (OWASP MASTG static analysis, mapped to MASVS v2). Every method takes `evidence`: an
evidence id (`E-0001`), or a path that is acquired as evidence first. A path is relative to your working directory or
starts with `~/`, and a file taken from a derived artifact keeps that origin. These methods only read evidence and
write derived artifacts; none reaches a host or a device.

- `apk.triage` describes an APK without decompiling it. nebula reads the ZIP central directory itself and checks it
  (bounds, ZIP64, data before or after the archive, duplicate names, names that climb out of it, entries that overlap
  or point outside it, encrypted entries, local headers that disagree, entries that inflate far beyond their size).
  When it refuses the file, `unzip -Z1` lists the entry names instead, and the triage says so (`zip.reader`). It
  reports DEX files, native libraries by ABI, frameworks (Flutter, React Native and Hermes, Xamarin/.NET,
  Unity/IL2CPP, Cordova, Capacitor, Ionic, NativeScript, Kotlin, Jetpack Compose, Qt, Godot, Unreal, Cocos2d-x,
  Solar2D, Python, Go), commercial protector names (as identification only), build metadata, the identity from `aapt2
  dump badging` and the signature from `apksigner`. When apksigner cannot parse the manifest, it is run again with the
  minimum SDK aapt2 read (else 24), and `signing` says so (`assumed_min_sdk`). A missing tool is reported as not
  checked.
- `apk.extract` copies matching entries out as new evidence, children of the APK (`source` is `E-0001!/<entry>`),
  each checked against its size and CRC-32. In patterns, `*` and `?` stay within a folder, `**` crosses folders, and a
  pattern without `/` matches file names anywhere. A directory entry that holds data is extracted only by its exact
  name, stored as `<folder>.dirdata`. A call writes at most 200 entries (refused and failed ones count) and `max_bytes`
  bytes (default 2 GiB), and stops before an entry that would leave the case's disk with less than 256 MiB free; the
  answer then gives `remaining` and `next` (`start=` continues). Every call that matches anything writes a listing
  (derived kind `apk-extract`: `extract.json`, `extract.tsv`) of the entries extracted, refused (unsafe names,
  overlapping or out-of-bounds entries) and failed (over 512 MiB, compressed other than stored or deflate, CRC or size
  mismatch); each extracted evidence names it in `listing`, with its ZIP entry, index, CRC-32 and time. One entry that
  cannot be read or stored is listed and the others go on.
- `apk.decode` runs apktool (manifest and resources, and smali unless `smali=false`). An apktool run that exits with an
  error is a failed artifact, its output kept, even when it wrote a manifest. `decoder=nebula` decodes with nebula's
  own readers instead, no tool needed (derived kind `apk-decode`): the manifest and `res/xml` as text, read by
  resource id the way Android does, `res/values*` from resources.arsc, `res/raw`, and the DEX string tables in
  `dex/<entry>.txt` (at most 64 DEX files, 64 MiB each and 256 MiB in all).
- `apk.decompile` runs jadx and reports the largest packages and the methods it could not decompile.
- `apk.manifest` reads the decoded manifest: permissions, application flags, every component with its effective
  export state and why, deep links, provider authorities, `meta-data` (values masked when their name is a credential's)
  and the network security config. It returns observations, each with a MASVS v2 reference, for the analyst to check
  before turning them into findings.
- `apk.strings` searches the manifest, resources, assets and code for URLs, API paths, IPs, hosts in or out of scope
  and secrets, each with `file:line`. The code is jadx's output when `apk.decompile` ran, else the smali, else the DEX
  string tables of nebula's own decode (line N is string N-1; an asset hit cites `E-0001!/<entry>`). Well-known library
  packages are skipped unless `libraries=true` (the DEX tables cannot be split by package, which the result notes).
  `max_files` is 1 to 200000. `limits` says what was cut: `files_listed`, `files_not_read`, `max_files`, `files_cut`,
  `hits_dropped`, `libraries_skipped`, `binary_skipped`, and with nebula's decode `entries_not_read` and
  `entries_unreadable`.

Without a working apktool, or after apktool failed on the APK, `apk.manifest` and `apk.strings` read nebula's own
decode, and do not run the same apktool version on that APK again (`apk.decode force=true` retries it). `decoder` and
`decoder_note` in the manifest result, and `resources_source` and `code_source` in the strings result, say which.

Without `force=true`, a step reuses the newest sealed artifact made from the same input the same way (`reused: true`),
even when a newer one was made another way; with it, the work is done again (`reused: false`). The same way means:

- `apk.decode`: a clean apktool decode (exit 0) with smali serves a later request with or without smali; one without
  smali serves only `smali=false`.
- `apk.decompile`: the same `deobf`.
- `apk.strings`: the same `libraries` and `max_files`, the same decode and decompilation, and the same scope hosts.
  After a scope change `in_scope` is worked out again, and the older result is reused once the scope is back.
- `apk.manifest`: the same decode, so a newer decode is read again.
- `apk.triage`: done again when a tool it could not run then (missing or broken) can run now.

Results that nebula made itself (`apk.triage`, `apk.manifest`, `apk.strings`, `decoder=nebula`) are reused only from
the same nebula version and build. Tool versions are not compared: after upgrading apktool or jadx, use `force=true`
for a new run. `apk.extract` never reuses; the same bytes extracted again are a duplicate of the evidence.

A tool that is installed but cannot run (see `toolkit.doctor`) stops `apk.decode` and `apk.decompile` before
anything is written: the error names the tool, the problem and how to reinstall it, and the custody log records an
error. When apktool or jadx runs and fails, the attempt stays in the case as a failed artifact (status `failed`, with
the reason and the tool's output) that nothing reuses. `apk.triage` reports a tool that cannot run as
`not checked (<problem>; reinstall <tool>: ...)`. A step that stopped before writing anything is discarded, and the
discard is recorded. Tool messages in records show the case folder as `<case>`, paths inside it relative to it, and
other paths as `<path>`.

Secrets are shown masked: a short prefix, the length and a fingerprint keyed per case, never in clear and never a
plain hash. The evidence keeps the values. Credentials in ZIP comments and build metadata are masked too. Text from the
APK is escaped in the `.md` and `.tsv` files, so a name cannot add a heading, a table row or a column.

Nothing is read through a symbolic link, junction or shortcut a decoder leaves, whether it is a file, a folder inside
the output or a whole folder the step reads (`assets/`, `unknown/`, `res/`); FIFOs, sockets and devices are never
opened. File counts leave links out, and the case records them as links in `MANIFEST.sha256`. A decoded manifest
reached through a link is refused, and `apk.decode` fails, leaving a failed artifact, when apktool leaves
`AndroidManifest.xml` as a link. `apk.extract` refuses entry patterns that climb out of the archive, are absolute,
name a drive or hold control characters, and the custody log records those as `refused`. Entries whose own names do so
are reported, never written.

```sh
nebula fx apk.triage evidence=~/samples/app-release.apk          # ZIP directory, DEX, ABIs, frameworks, protectors, aapt2 identity, apksigner
nebula fx apk.extract evidence=E-0001 entries='lib/*/*.so,assets/*.bundle'   # entries become evidence, children of E-0001
nebula fx apk.decode evidence=E-0001 smali=false                 # apktool: manifest and resources (smali unless smali=false)
nebula fx apk.decode evidence=E-0001 decoder=nebula              # no tool needed: manifest, resources, DEX string tables
nebula fx apk.decompile evidence=E-0001 deobf=true               # jadx: Java sources, largest packages, decompilation errors
nebula fx apk.manifest evidence=E-0001                           # components and export state, deep links, network security config, MASVS observations
nebula fx apk.strings evidence=E-0001 libraries=true max_files=50000   # URLs, endpoints, IPs, hosts in or out of scope, masked secrets with file:line
```

## Android devices (`android.*`)

Every step that reaches a device checks the serial against the scope before adb runs, and app data needs the package
in scope too. A refusal (a device, app, host or path outside the scope, a folder holding every app's data, a
credential where it would be recorded) is thrown before any tool touches the target, and the custody log records it
as `refused`. Acquisitions become evidence with the device, its model and build fingerprint as their origin.

Package names are case-sensitive in every step, as in the scope: `com.Example.App` is another app than
`com.example.app`, and refusals name the package exactly as given. That holds for `package=`, a `/data/data/<pkg>` or
`/data/user/N/<pkg>` path, a shell command naming the app, and the package an APK declares to `android.install`. A
`package=` value that is not an Android package name (segments of letters, digits and `_` that each start with a
letter, at least two) fails with `not an Android package name`. Error messages that quote what the device answered
(adb, `pm path`, `adb pull`, logcat, screencap, `adb install`) have credentials masked.

### Devices

`android.devices` lists what adb sees and, for each online device, its identity (getprop), SELinux mode, whether an
`su` binary exists (looked up, never run) and the clock offset. Inside a case, `in_scope` says whether the case covers
the device; devices outside it are listed but not queried. `android.screenshot` acquires the current screen as PNG
evidence.

```sh
nebula fx android.devices
nebula fx android.screenshot serial=emulator-5554
```

### Apps and files

`android.packages` lists installed apps with their APK path, uid and versionCode, in-scope apps first, and keeps the
raw list as evidence. `android.pull_apk` acquires an in-scope app's base APK and splits (splits name the base as
parent), plus its `dumpsys package` state, with the install and update times in ISO form and the device's time zone.
`android.pull` acquires a file or folder as one tar evidence item, as the shell user, as the app (`as=run-as`,
debuggable apps) or as root on a lab device (`as=root`). App storage needs the app in scope. Folders that hold every
app's data are refused, matched case-insensitively on shared storage: `/`, `/data`, `/sdcard`, `.../Android/data`,
`/data/misc`, `/data/system` (and its `_ce` and `_de` forms, like `/data/misc_ce` and `/data/vendor_de`),
`/data/dalvik-cache`, the `/data/app-*` folders, `/data/misc/profiles`, `/data/anr`, `/data/tombstones`,
`/dev/block`, raw block devices and `/dev/mapper/<name>`, the keystore and the account databases.

`android.pull` resolves the path on the device before it reads anything. The path as given is checked first; then the
device says where it leads (`readlink -f`, run as the identity that will read it: `su 0` for root, `run-as` for the
app, for its user from a `/data/user/N/` path, the shell otherwise), and the resolved path is checked against the same
rules. A path the device cannot resolve is an error. With `as=run-as` the resolved path must stay inside that app's
private data, so a link out of it is refused. tar reads the resolved path, and the answer gives it as
`resolved_path` (the evidence record keeps it too when it differs). Android before 7 (API 24) runs run-as for user 0
only.

Shared storage does not tell letter case apart, so an app folder there (`.../Android/data|obb|media/<pkg>` under
`/sdcard`, `/storage/emulated/N`, `/data/media/N`, ...) is also the folder of every app whose name differs only in
case. `android.pull` and `android.shell` refuse such a folder while an app outside the scope is installed under such
a name, and say which one; adding it with `case.scope add_packages=` (if the authorization covers it) lifts the
refusal. The check reads the device's package list (`pm list packages`, recorded in custody). Private app storage
(`/data/data`, `/data/user/N`) tells cases apart and is not affected. The member list of a pulled tar shows file
names masked like other text.

```sh
nebula fx android.packages serial=emulator-5554 filter=example third_party=false
nebula fx android.pull_apk serial=emulator-5554 package=com.example.app
nebula fx android.pull serial=emulator-5554 path=/data/data/com.example.app/databases as=run-as
```

### Logs and shell

`android.logcat` acquires the log buffers, one in-scope app's process, or a live capture for `seconds` that ends when
the time is up. The whole log is kept as evidence. The answer holds counts by level, the time span, and credentials
seen in the log as rule, line and keyed fingerprint, never the value or its hash.

`android.shell` runs one command in the device's shell and keeps its output as evidence. Before it runs, it is
refused if it names an installed app outside the scope (system apps included, also when quoting splits the name), a
path into such an app's storage, a pattern or variable over every app's folders (`/data/data/*`), or the keystore or
account databases. Commands that reach every app are refused too, each with the method made for it:

- `logcat` (use `android.logcat`), `bugreport` and `bugreportz`, `pm list packages` (use `android.packages`);
- `dumpsys` and `cmd` without a service, or with a service other than those that describe the device (battery,
  batteryproperties, thermalservice, hardware_properties, uimode) or one in-scope app named in the command (package,
  activity, meminfo, gfxinfo, dbinfo, procstats, jobscheduler, batterystats, appops);
- `pm dump`, `pm query-*` and `pm resolve-*` without an in-scope package;
- `am start`, `startservice`, `broadcast` and `instrument` without an in-scope component (`-n`) or package (`-p`),
  and `am dumpheap`, `profile` and `attach-agent` without the in-scope package as the process;
- `service call`, and `content` without a `content://` URI written out. Every content authority the command names
  must belong to an in-scope app.

Absolute paths in the command are also resolved on the device, and the resolved paths are checked against the same
rules; a path the device cannot resolve is checked as written. These checks read the command's text; the device's
scope is the guarantee.

The answer holds at most 64 KB of output, cut on a character boundary and marked `truncated`, with `bytes`, `exit`,
`timed_out` and, when the command was stopped, `partial`. `timeout` is 1 to 3600 seconds (default 120). With
`save=true` (the default) output that is not empty is kept as evidence.

The credentials a command carries (`curl -u user:password`, `-H 'Authorization: Bearer ...'`, `--cookie`, URL user
info and query values such as `?access_token=`) reach the device as written and are masked everywhere else: the
answer, the call's custody entry, the adb line in custody and the evidence record (command and stderr). stderr is
masked the same way in the answer and the record, which matters for `curl -v`, which prints the request's
Authorization and Cookie headers there. The evidence file keeps the output exactly as the device printed it, so it
holds a credential only if the device printed one back. `secrets_masked` counts the values masked in the part of the
output and stderr the answer shows.

`android.components` shows the state of an in-scope app's components (activities, services, receivers, providers) on
a device without starting any: `dumpsys package` names them and the enabled state set for the user, and `cmd package
query-*` gives each one's manifest flags and the permission that guards it. Up to 50 components; all the outputs are
kept together as one text evidence item. Providers show their authorities; their exported flag is in the manifest
(`apk.manifest`).

```sh
nebula fx android.logcat serial=emulator-5554 package=com.example.app seconds=60 buffers=main,crash
nebula fx android.shell serial=emulator-5554 command='ls -l /data/data/com.example.app/files' timeout=30
nebula fx android.components serial=emulator-5554 package=com.example.app
```

### Lab setup

`android.install` installs an APK from the evidence (an id, or a file relative to your working directory) on a lab
device, after reading its package name with aapt2 or apkanalyzer and checking it against the scope. Without either
tool the install is refused, and the refusal says why each could not be used: a `forensics.json` pin that leads
nowhere, or a tool that is there but cannot run (`broken` in `toolkit.doctor`). When aapt2's two readings of the
package name disagree, the install is refused. The answer says whether the device then lists the package
(`confirmed`), with a `warning` when it does not. `android.install_ca` installs the
interception proxy's CA on a lab device, the standard MASTG test-lab setup. By default it pushes the certificate to
`/sdcard/Download` and returns the steps to add it by hand. With `system=true` it goes into the system store (Android
13 and older, emulator started with `writable_system=true`). A file holding a private key is refused.

```sh
nebula fx android.install serial=emulator-5554 evidence=E-0003,E-0004
nebula fx android.install_ca serial=emulator-5554 system=true
```

## Emulator and QEMU

### Android Emulator (`emulator.*`)

`emulator.list` shows AVDs, installed system images, running emulators and whether KVM is available.
`emulator.create` creates an AVD from an installed image and never downloads one; for a missing image the answer
gives the `sdkmanager` command. google_apis images allow adb root; Google Play images do not. The answer records the
avdmanager and image revisions and the SHA-256 of the AVD's `config.ini`.

`emulator.start` boots an AVD for the case's lab, cold by default. Its network (`network=`) is one of:

- `none`, the default: the guest reaches no network (user-mode networking restricted on the radio and Wi-Fi);
- `proxy`, implied by `proxy=`: TCP goes through that HTTP proxy, which must be on this machine (the case's mitmdump)
  or a host in the scope. DNS and UDP leave without it. Any other proxy is refused before a folder or pane exists;
- `full`: every network this machine reaches, only with the authorization in force, and recorded.

Wi-Fi through netsim is turned off whenever the network is restricted or proxied or a capture runs, since netsim
bypasses all three. The restricting flags are used only when the emulator lists them; when it has neither, the start
is an error, and one missing is reported in `network_flags_missing`. The emulator always gets `-no-metrics` and
`-crash-report-mode disabled` where it has them, and its own downloads (the daily update check) go to a closed port.

By default the emulator opens in a nebula pane. `headless=true` runs it as its own process with no window and no pane,
its output in `emulator.log` in the session folder; the start is recorded with its pid. Every start opens a derived
session folder with `emulator.json`, the lab record: the AVD's `config.ini` hash, the system image and its revision,
the emulator's revision, the network and its flags, the command and the environment (credentials masked).
`tcpdump=true` captures the emulator's traffic into `capture.pcap` there. `gdb_port` opens QEMU's gdbstub on
127.0.0.1. The case keeps its emulators under `emulators`, by serial.

nebula keeps a record of which case started which emulator, for the whole machine, in
`~/.local/state/nebula/emulators/<serial>.json` (`$NEBULA_STATE_DIR` moves it). A console port counts as taken while
adb lists it or while an emulator started on it less than 120 s ago is alive.

`emulator.stop` stops an emulator this case started, or one whose serial the scope lists by name; another case's
emulator is refused even when lab devices are allowed. The stop counts only once the emulator has left adb's list
(`wait`, default 30 s) and, with tcpdump, once its capture has stopped growing. Until then nothing is sealed, the case
keeps the emulator, and the failure is recorded. Then the session folder is sealed, and with tcpdump the capture is
acquired as evidence (method `emulator -tcpdump`). A capture holding only a pcap header (the traffic went through
netsim) or nothing at all is not acquired, and the folder is marked failed (`pcap_failed`, and `pcap_header_only`
with a warning). After the authorization ended, the stop still runs as cleanup (recorded with `cleanup` and
`after_authorization`) and acquires nothing; a case cannot be closed while the emulator's session is open.

```sh
nebula fx emulator.list
nebula fx emulator.create name=Pixel_API33 image='system-images;android-33;google_apis;x86_64'
nebula fx emulator.start avd=Pixel_API33 proxy=127.0.0.1:8080 writable_system=true tcpdump=true
nebula fx emulator.start avd=Pixel_API33 headless=true          # network=none: the guest reaches nothing
nebula fx emulator.stop serial=emulator-5554
```

### QEMU (`qemu.start`)

`qemu.start` boots a disk image from the evidence without writing to it: the image is the read-only backing file of
a qcow2 overlay in a derived folder, and every write of the guest lands in the overlay. Only raw images and
standalone qcow2 (no backing file and no data file, checked over the whole chain `qemu-img info --backing-chain`
describes, which is kept as `image-info.json`) are taken, since other formats open files their header names.
`format=` takes only `raw` or `qcow2`. There is no network unless `network=user`, which gives the guest outbound NAT
that the scope cannot restrict and needs the authorization in force. `gdb_port` opens QEMU's gdbstub on 127.0.0.1,
and `paused=true` starts with the CPU halted until a debugger continues. If the overlay cannot be made, or QEMU's
pane does not open, the folder is marked failed. Seal it with `derived.seal` when QEMU exits.

`extra` is an allowlist. Allowed are switches such as `-nographic`, `-snapshot` and `-no-reboot`; machine, CPU,
memory, boot, `-device` for devices that reach nothing of this machine, and `-display` (none, gtk, sdl, curses,
egl-headless, cocoa); firmware and kernel files by absolute path outside the evidence (`-bios`, `-kernel`, `-initrd`,
`-dtb`); `-serial`, `-parallel`, `-monitor` and `-qmp` on stdio, none, null or vc; `-vnc` on a loopback address only
(`127.0.0.1:<n>`, `localhost:<n>`, `[::1]:<n>`), without `websocket=` or `reverse=`; and file secrets. Refused, each
with what to use instead: the gdbstub flags (`gdb_port=`), networks (`-nic`, `-net`, `-netdev`), disks and drives,
`-pflash`, sockets, logs and pid files, plugins, migration, and any option not on the list. An argument that names the
case's evidence or carries a credential is refused as well. Give QEMU secrets as files and name them by id:
`-object secret,id=vnc0,file=<path>` with `password-secret=vnc0`. `-object secret,...,data=...` is refused.

```sh
nebula fx qemu.start arch=x86_64 image=E-0007 gdb_port=1234 paused=true headless=true extra='["-bios","/usr/share/ovmf/x64/OVMF.4m.fd"]'
nebula fx qemu.start arch=x86_64 image=E-0007 extra='["-object","secret,id=vnc0,file=/home/me/lab/vnc.pw","-vnc","127.0.0.1:0,password-secret=vnc0"]'
```

## Frida (`frida.*`)

### Devices, apps and frida-server

These methods find the device and the app and prepare frida-server on an examiner-controlled device. They never
download anything. Every device id except `local` must be one of the case's devices; emulators count while the scope
allows lab devices. A device outside the scope is refused before any tool runs, and custody records the call as
`refused`.

`frida.devices` lists the devices Frida sees. `frida.ps` lists the apps (or, with `apps=false`, the processes) on a
device, in-scope apps first. `frida.server` without `path` only says which frida-server build the device needs. With
`path`, it checks the file before adb runs: not inside any case's `.nebula` folder (directly or through a link), not
still xz-compressed, an ELF binary. It then pushes the file, starts it as root and confirms with frida-ps.

```sh
nebula fx frida.devices
nebula fx frida.ps device=emulator-5554 in_scope_only=true
nebula fx frida.server serial=emulator-5554 path=~/tools/frida-server-16.5.2-android-x86_64
```

### Observation sessions

`frida.run` loads one observation script into an in-scope app, in a nebula pane: a built-in one from `frida.scripts`
(they enumerate, trace and log; none changes arguments, return values or control flow), or your own file. `mode` is
spawn (default) or attach. `frida.trace` runs frida-trace on Java methods (`java`, `class!method` globs) or native
functions (`native`, limited to `modules` when given). Each session is a derived artifact (kind `frida` or
`frida-trace`) holding the exact script or handlers, `launch.json` and the tool's log. Script parameters are written
into `script.js`, so a parameter that looks like a credential is refused, and `launch.json` records the command line
with credential flags masked. A script file of your own in any case's `.nebula` folder is refused. A `package` that is
not an Android package name is refused (outcome `refused`). If the pane cannot open, the artifact is discarded and the
discard is recorded. One session of each kind is open at a time.

`observe-http` logs one `http` entry per request: `{via, method, url, header_names: [name, ...]}`, or with
`params='{"values": true}'` `{via, method, url, headers: [[name, value], ...]}`. Bodies are never logged; record them
with the proxy. Describing a value never runs the app's code: `trace-java` names an object by its runtime class and
shows only JDK value types (String, boxed numbers, UUID, BigDecimal, ...) by their text, enums by their name, and the
JDK's own collections and maps by their size.

`frida.stop` ends the session. Call it rather than quitting frida in the pane yourself. It looks at the session's
pane first, twice a moment apart, and types `exit` (frida) or Ctrl+C (frida-trace) only while the tool runs there,
never into a shell the tool has left (`pane_check` says what it saw, `not_sent` when it typed nothing). Then it waits
until the tool has ended (`wait`, default 15 s).

- It acquires the log as the tool wrote it (`session.log` or `trace.log`) as **evidence**. That file stays in the
  session folder as the tool wrote it, in clear.
- It writes `session.masked.log` or `trace.masked.log`, a copy with credentials masked: header values (names stay),
  tokens, and the arguments and return values of methods named for credentials (login, getToken, verifyPin,
  SecretKeySpec). The answer's `log` points to it: that is the copy to read and to show.
- It writes a summary (entries by kind) and seals the artifact. The result also says when the app, the device or the
  authorization is no longer in the case's scope.
- A session whose tool never wrote its log is closed as **failed**, with the pane's last lines kept as `pane.txt`; so
  is one whose log is a symbolic link.
- When the end cannot be confirmed (the tool still runs, the window cannot be asked), nothing is acquired and the
  session stays open. `stopped=true` says you have seen the tool quit; the pane is still checked when it can be. An
  error leaves the session open too.
- If `summary.json`, `summary.md` or the masked copy of the log is a symbolic link, it is refused before anything is
  acquired, and the session stays open: remove the link and call `frida.stop` again.

```sh
nebula fx frida.scripts
nebula fx frida.run device=emulator-5554 package=com.example.app script=observe-http params='{"values": true}'
nebula fx frida.trace device=emulator-5554 package=com.example.app java='com.example.*!*login*' native=SSL_write modules=libssl.so
nebula fx frida.stop session=frida summary="login flow, 12:00-12:05Z"
```

## Native code (`native.*`)

### Triage and YARA

`native.triage` describes a native binary without running it:

- file(1) output;
- for ELF, nebula's own bounds-checked parser: class, machine, Android ABI (only when the file shows an Android sign),
  interpreter, segments, sections with entropy, NEEDED/SONAME/RUNPATH, exports with JNI entry points decoded to Java
  names, imports, and a hardening summary (PIE, NX, RELRO, canary, FORTIFY, stripped, text relocations, CET/BTI);
- for other files, `rz-bin -I`, a binwalk signature scan (nothing is extracted) and entropy by block;
- the strings, with the addresses and credential-like values they hold.

It writes `triage.json`, `triage.md` and `strings.txt` into a derived artifact (kind `native-triage`). Each list
holds at most 20000 entries and each name 300 characters; the result says what was cut, and returns at most 100 JNI
entry points, 50 needed libraries, 100 addresses and 50 secrets (`jni_count` is always the full count). Credentials
are masked everywhere nebula writes them, `strings.txt` included, with a keyed fingerprint so the same value can be
followed across files (`strings.masked` counts them, `strings.secrets` those a key-format rule names). The clear value
stays in the evidence. Since `strings.txt` is masked, scan the evidence (or a decoded artifact) with YARA, not a
triage folder.

A second call reuses the last sealed triage of the same evidence made by the same nebula version with the same tools
(each tool missing then is still missing), after checking its `triage.json` against the artifact's manifest, unless
`force=true`. A triage that stops half way is kept as a failed artifact once any tool ran. A library given by path
from inside a derived artifact (a decoded APK's `lib/`) is acquired with that artifact as its source and the APK as
its parent.

`native.yara` scans evidence, or a derived artifact's folder, with your rules (`yara -s -r -w`). `rules=` is a `.yar`
or `.yara` file or a folder of them, never in a case's `.nebula` folder. A rules folder with a link that leads out of
it is refused; a single rules file may be a link to another regular `.yar` or `.yara` file. The rule files are copied
into the artifact with their hashes, and yara runs those copies. In a target folder, a link that leads out of it or a
file name with a colon or a control character is refused, and FIFOs and devices are skipped. A matched string is
masked whole when its identifier names a credential (key, secret, token, pass, cred, auth, bearer, cookie, session) or
a credential rule finds one in it, whether yara prints it as text, hex or UTF-16. A scan that does not run to its end
(an error, the 30-minute limit, a signal) is kept as a failed artifact with the matches printed before it stopped,
marked `complete: false` and INCOMPLETE in `matches.md`, and the call fails. Rules that fail to compile leave a failed
artifact too.

```sh
nebula fx native.triage evidence=E-0007
nebula fx native.yara rules=~/rules/android target=E-0007
```

### Debuggers

`native.gdb` runs gdb on the case's binaries, core files or a remote target, into a derived artifact (kind
`gdb-session`). Targets:

- QEMU's gdbstub (`qemu:PORT`);
- a gdbserver (`remote:HOST:PORT`);
- a core file with its executable (`core:E-0008 file:E-0007`);
- a binary loaded only to be read (`file:E-0007`).

Every target besides files needs a current authorization, ports on this machine included, since one can be a forward
to a device; another host must also be in scope, and gdb is given the host as it was checked. Static work
(`native.triage`, `native.gdb` on `file:` and `core:`) goes on without an authorization. What listens on a local port
is recorded as `local_targets` (from `ss`).

gdb starts with `-nx` (no `.gdbinit`), auto-load off (no script in a binary runs), auto-connect-native-target off
(nothing runs or attaches on this machine), no host source files shown, and `DEBUGINFOD_URLS` empty (no symbol server
is asked about what it loads). `commands=` are gdb commands from an allowlist: inspection and stepping (info, x,
print, bt, break, watch, continue, step, finish, disassemble, `set var`, `set architecture`, ...), `target remote`
(checked like `target=`, or a serial line under `/dev`), `symbol-file` and the like on case files (an `E-` id or a
path in the case), and `dump`/`gcore` into a plain file name in the artifact. `run`, `start` and `attach` are allowed
only after a remote target is connected. Everything else (shell, make, python, source, `$_shell`, jit-reader-load,
auto-load settings, `set logging`, monitor, ...) and credentials are refused.

With the nebula window, gdb opens in a pane with its log and command history kept in the open artifact; seal it with
`derived.seal` when you are done. Without a window, or with `batch=true`, it runs `gdb -batch` with the commands
(`timeout`, default 300 s, at most 3600), keeps the transcript and seals the artifact: a non-zero exit is sealed with a
note, while a timeout or a crash leaves a failed artifact and the call fails. The answer then holds the last 6000
characters of the output, masked.

`native.lldb` debugs the native code of a debuggable, in-scope Android app on a device in scope, the way Android
Studio does:

1. It pushes the NDK's lldb-server and copies it into the app's data directory with run-as.
2. It starts lldb-server on the device's loopback in a pane and forwards the port.
3. It attaches lldb in another pane, started with `--no-lldbinit` and without loading scripts from symbol files.

A release build is refused, with no workaround. It needs the nebula window, and fails before writing anything
without it. Every change to the device is recorded, and `native.lldb_stop` undoes them. Quit lldb first so its
transcript is saved. A setup that stops half way leaves a failed artifact, and remembers any device changes for
`native.lldb_stop`.

Seal each session with `derived.seal` when you are done. The tools write their own session files (gdb's log and
history, lldb's transcript, rizin and Ghidra projects), so these hold what the tools showed, values from the
evidence included; nebula cannot mask them.

```sh
nebula fx native.gdb target=qemu:1234 arch=aarch64 commands='["break *0x401000", "continue"]'
nebula fx native.gdb target=file:E-0007 batch=true commands='["info functions Java_", "disassemble Java_com_example_app_Native_check"]'
nebula fx native.lldb serial=emulator-5554 package=com.example.app
nebula fx native.lldb_stop
```

### rizin and Ghidra

`native.rizin` opens the original read-only (never `-w`) in a pane. Its working folder is a derived artifact for
projects and notes; `analyze=true` runs the initial analysis.

`native.ghidra` imports the binary into a Ghidra project inside a derived artifact and runs the headless
auto-analysis in a pane. Give `processor=` when auto-detection fails, then open the project in Ghidra.

If nebula is not running, no pane can open, and the empty artifact is discarded (recorded in custody; its id is not
given out again).

```sh
nebula fx native.rizin evidence=E-0007 analyze=true
nebula fx native.ghidra evidence=E-0007 processor=ARM:LE:32:v8
```

## Report (`report.build`)

`report.build` writes the investigation report from the case record. The report is a nebula view document
(`reports/report-<yyyyMMdd-HHmm>.neb`, in UTC, with `-2`, `-3` added when the name is taken), with a machine-readable
JSON twin next to it. It has these parts:

- summary and conclusion;
- authorization and scope, with the steps the case's rules refused, by kind: scope, authorization, review gate,
  closure, role, path, a case file changed outside nebula, steps the harness blocked (`activity.record kind=blocked`)
  and requests the examiner rejected (`kind=approval reply=reject`);
- methodology: the standards, and the phases the custody log shows were performed. ISO/IEC 27037, 27041, 27042 and
  27043, NIST SP 800-86 and the ACPO principles are always listed; OWASP WSTG v4.2 only when the case has web work, and
  OWASP MASTG, MASVS v2 and NIST SP 800-101 Rev. 1 only when it has mobile work (the twin lists the others under
  `standards_not_applicable`);
- verified findings by severity, with evidence hashes and reviews;
- verified findings that changed after their review, marked REVIEW STALE: they are not conclusions until they are
  reviewed again;
- unverified findings in a separate marked section (`include_drafts=false` leaves them out);
- refuted and withdrawn findings in an appendix;
- the evidence register;
- derived artifacts: sealed, failed, open and discarded, with their corrections and annotations
  (`derived.annotate`);
- a lineage diagram, the timeline and the tool inventory, nebula's build included;
- failed steps, and unfinished steps (a `started` entry without an outcome);
- an integrity statement from a fresh `case.verify`. It covers the chain, originals, manifests, the case files
  against their custody hashes, reviews, and the tool results a harness kept in `.nebula/results/` (listed in
  Appendix B with their SHA-256 and check). Any failure is also stated at the top of the report;
- the case kit: a *Case kit* row in the verification table and, when kit files changed since `kit.installed`, a *Case
  kit changes* table (file, change, whether it sets permissions, tools or code or only instructions, the entry that
  installed it and its SHA-256). A changed file that sets what the agents may do is also a limitation. Neither makes
  the integrity statement fail (`limitations.kit_drift` and `kit_drift_security` in the twin);
- the integrity history: earlier failed verifications, case files changed outside nebula and adopted, custody
  repairs, and earlier reports built on a failed check;
- for a closed case, or one closed and reopened, "After the case was closed": the closing entry and the post-closure
  journal, with its check;
- limitations, the files in `notes/` with their SHA-256 (a link is named, not read), and a sign-off block.

The record is read as one consistent state: if the custody log moves while the report is built, it is read again, up
to three times, and the report says how it was read ("Record read as" in its verification table; `custody.snapshot`
in the twin).

Machine records in the report and its twin (custody details, tool output, commands, evidence sources, the scope) have
credentials masked as in the custody log, with a fingerprint keyed to the case: tokens, passwords, cookies, header
values, URL query values. Text the team wrote is printed as written, placeholders (`<masked>`, `[redacted]`,
`fp d5a5c710`) and nebula's masks included: it was checked when it was stored, and the report masks in it only values
in the case's register and values in a strict credential format. `rewritten` lists each place where that changed the
text (where, and the length before and after, never the value), with a `warning` to reword it. Home folders print as
`~/...` and paths inside the case relative to it, in the report and the dashboard. Text from the case cannot change
the document's structure. Long text is cut to fit (a finding's text at 4000 characters, a table at 400 rows, the
lineage diagram at 120 nodes, ...), and each cut is said where it happens and listed in `truncated` and in the twin.

The report is only written inside `reports/`: `path=` elsewhere, and links or junctions on the way (at `reports/`,
`.nebula` or the dashboard), are refused and recorded as refused. An existing report is never replaced unless
`replace=true`; the refusal names the existing file's SHA-256. The files are written under temporary names, made
exclusively, and put in place only when both are whole, so a failed build leaves nothing. With `replace=true` the
custody entry keeps the SHA-256 of the files replaced. The new files are written first; each then takes its name in one
step, and the files replaced are removed only once both new ones are in place. A replacing build that fails leaves the
earlier report and its twin as they were, and its error gives their SHA-256. The folders from the case root down to
the report's are opened one at a time without following a link, and the files are written through those folders, so a
folder swapped for a link while the report is written leads nothing out of the case. `head=` checks
that a custody head you kept outside the case is still in the log. The report's and the twin's SHA-256, their
case-relative paths and nebula's build go into the custody log. When nebula runs, the report opens next to the agent
that asked for it.

The answer holds `path`, `json`, `file` and `json_file` (case-relative), `sha256`, `json_sha256`, `build`, `sections`,
`custody_head`, `integrity_ok`, `checker` (the view checker's errors and warnings) and `findings` (counts of verified,
stale, unverified, refuted and withdrawn), and when they apply `truncated`, `integrity_problems`,
`earlier_integrity_failures`, `refused_steps`, `unfinished_steps`, and `rewritten`
(`[{where, before_length, after_length}]`, at most 50) with its `warning`. The JSON twin is format 4: it adds
`rewritten` (`count`, `places`), `after_close` and `kept_results`.

```sh
nebula fx report.build title="Example app review" include_drafts=false head=$(cat ~/case-heads/example-app-review.txt)
nebula fx report.build path=reports/final.neb replace=true
```

## Team (`team.*`) and the case kit

An investigation is worked by a team of roles: `lead`, `web`, `mobile-static`, `mobile-dynamic`, `network`, `native`,
`reviewer` and `reporter`. Each teammate is a coding agent in its own nebula pane, with `NEBULA_CASE` pointing at the
case. Its role is how the custody log records who did what: in opencode the role is the agent it runs as
(`forensic/<role>`), which the case plugin reports with every call; the other agents get `NEBULA_ROLE`. The team
coordinates through the task board (`task.*`), which is the source of truth. The lead plans by the methodology, adds
tasks for each role, launches the team and watches it. It sends every finding through an independent review, verifies
the case and presents the report.

`case.create` installs the case kit in the new case. It never overwrites existing files and never writes through a
link: a link at a kit file's own name is replaced by the file, and a link on the way to it (a folder) leaves that file
unwritten. It records one `kit.installed` custody entry that lists each file it wrote with its SHA-256. That entry
fixes which version of the method and the briefs the team followed; it also lists the files kept, the links replaced,
the files refused or removed, the warnings, and the command the opencode plugin runs (`fx_command`). `case.create`
returns the kit's warnings as `warnings`: an `AGENTS.md` or `CLAUDE.md` in a folder above the case, which agents
would load as instructions, an `opencode.json` in the case that nebula did not write, and what keeps opencode from
being isolated in the case (see [opencode in a case](#opencode-in-a-case)). The kit contains:

- `AGENTS.md`: the rules, the case card filled in from `case.json` (the authorization and the scope are not copied,
  because they change while the case runs: agents read them live with `team_context` or `case_info`), the method in
  brief, the roles, the tools by area, how to work in nebula and the folder layout;
- `CLAUDE.md` and `GEMINI.md`, which point at `AGENTS.md`;
- `.nebula/methodology.md`, `.nebula/roles/*.md` and `.nebula/playbooks/*.md`;
- Claude Code subagents in `.claude/agents/forensic-<role>.md`. A subagent shares its session's pane, so its steps are
  recorded under that session's role and pane: an independent review needs an agent of its own
  (`team.launch role=reviewer`);
- MCP configuration that gives Claude Code and Gemini started in the case the nebula tools: `.mcp.json` and
  `.gemini/settings.json`. Each runs this nebula binary with `mcp` and `NEBULA_CASE`. opencode gets the tools from the
  case plugin instead, not from MCP;
- the opencode files, described next.

### opencode in a case

opencode 2 is the default agent of `team.launch` and `team.assemble`. For it the kit writes:

- `opencode.jsonc`, which:
  - makes `forensic/lead` the default agent;
  - lets the edit tools write under `notes/` and `work/`, and in `derived/` leaves each write to the case plugin
    (allowed only into the folder of an open artifact the agent's own role began, in the session that began it), and
    names the files that matter most once more: `evidence/`, an artifact's `derived.json` and `MANIFEST.sha256`,
    `reports/`, `custody.log`, the state files, `.nebula/`, `.opencode/`, the opencode, MCP and agent instruction
    files (`opencode.jsonc`, `opencode.json`, `.mcp.json`, `AGENTS.md`, `CLAUDE.md`, `GEMINI.md`, `.claude/`,
    `.gemini/`);
  - asks you before every live step (`nebula_active`), before any change that widens the scope or touches the
    authorization (`nebula_authority`), before a web search and before work outside the case folder;
  - denies reads of opencode's own copies of the tool results it cut (`*/opencode/tool-output/*` in its data folder);
  - allows only the kit's skills;
  - turns nebula's global MCP server off in the case (`mcp.servers.nebula` with `disabled: true`), so the case is
    worked only through the plugin's tools;
  - keeps the rest of your opencode setup out of the case with opencode policies: `mcp.use` denied for every server
    (yours included: none starts, and no MCP instructions or Code Mode catalog reach an agent) and `plugin.use` denied
    for every plugin but the case's own (`*/.opencode/plugins/nebula.js`). Servers and plugins added later are covered
    too.
- `.opencode/plugins/nebula.js`: the case plugin, with the nebula-fx that installed it (the environment variable
  `NEBULA_FX`, a program path, overrides it).
- `.opencode/agents/forensic/<role>.md`: one agent per role, with the role's brief, offered exactly the methods of its
  brief's `tools:` line (`team.brief` lists them as `tools`). The lead may start the other roles as subagents; the
  others start none. The reviewer has no edit tools and no live steps. No agent has Code Mode (`execute` is denied).
- `.opencode/skills/playbook-<name>/SKILL.md`: the playbooks as skills.
- `.opencode/commands/case/`: `/case/status`, `/case/plan` and `/case/verify` (as the lead), `/case/review` (in a
  reviewer subtask) and `/case/report` (in a reporter subtask).
- `.nebula/opencode/methods.json`: the method list, which the plugin uses when nebula-fx does not answer.

The plugin makes every method a native tool named `nebula_` plus the method with dots as underscores
(`nebula_task_update`), except `activity.record`, `case.create`, `case.list` and `case.open`; the `case` parameter is
left out, since the case is the folder. Each call runs `nebula-fx call <method>` in the case folder, without a shell,
and gets the caller's identity from opencode: the session, its parent for a subagent, the agent (`forensic/web` is the
role `web`), the message and the tool call, and the pane and socket that `nebula opencode-start` stored in the root
session. The custody log records them under `via` with `harness: opencode`. The `NEBULA_*` variables of the
environment opencode was started from are never used for identity, so one opencode server can serve several panes and
roles. The plugin also:

- asks before each live step and before a widening or authorization change (`add_rules` with a rule that starts
  "Credentials found in evidence may be used" or "Leads may be requested" is one), and records each answer
  (`activity.record`, `kind=approval`, `reply` `reject`, `once` or `always`). An approved authority change reaches
  nebula-fx as `NEBULA_APPROVAL`, which is what lets the lead change the authorization fields. "Always" covers the
  same method on later calls for a live step, but only the exact same change for the scope or the authorization.
  Where nobody can answer (`opencode run` without `--auto`), the step is rejected;
- records the agent's own shell commands (command, exit code, folder), fetches, searches, edits and writes, and the
  subagents and subagent sessions it starts;
- names the opencode process every call comes from (`via.process`), and records a session that another opencode
  process worked on before (`kind=session`, `details.resumed`; see
  [Activity the harness saw](#activity-the-harness-saw)). opencode's shared service resumes a case's interrupted
  sessions by itself after a crash or a restart (a standalone run that was killed, a restarted service): the work goes
  on there with the service's own environment, and its approvals go to whoever uses the service. That is recorded and
  `team.status` warns about it; stop the service's session if the work was not meant to go on there;
- blocks, and records as `kind=blocked`:
  - nebula-fx run from the shell (`nebula-fx`, `nebula fx`);
  - adb, fastboot, frida, objection, emulator and qemu from the shell;
  - curl, wget, httpie, nc, socat, telnet and the like aimed at a host in scope;
  - nmap and mitmproxy (reading a saved capture with `-r` is allowed);
  - `webfetch` of a host in scope (use `nebula_web_acquire`, which keeps the response as evidence).

  The check looks through `sudo`, `env`, `timeout` and similar wrappers and into `sh -c` (and the other shells') once
  or twice;
- keeps nebula's identity variables (`NEBULA_ROLE`, `NEBULA_SESSION`, `NEBULA_APPROVAL`, ...) out of the agent's shell
  commands;
- puts the case context (`team.context` for the agent's role) into each session's system prompt, and refreshes it
  when `scope.json` or `case.json` changes;
- removes what a broader policy (yours, the system's or an organization's, which outrank the case's) still lets in:
  every MCP server, `execute`, and the tools of other plugins; and strips the Code Mode catalog, MCP server
  instructions and other plugins' context from the prompts of `forensic/*` agents. It refuses `execute` and tools
  called through it for them (`activity.record`, `kind=blocked`). At its first prompt it records what runs in the case
  (`kind=isolation`: plugins still loaded and servers connected, by name, and how many servers it kept out, without
  their names); a loaded plugin or a connected server is a warning in `team.status`, `team.launch`, `team.context` and
  `kit.installed`. Such a plugin's hooks still run: only removing the broader allow keeps it out;
- blocks shell commands that look outside the case and records them (`kind=blocked`, with the whole command as the
  agent wrote it): paths in a home folder (`~`, `~user`, `$HOME`, the XDG folders, `/home`, `/root`) outside the case,
  and listings or searches of folders outside it (`ls /opt`, `find /`, `du -sh /*`, `grep -r ... /etc`, `cd /opt`, a
  bare `cd`, `tar`, `cp` or `chmod -R` on `/`). It reads the command as the shell does: quotes, escapes, `$(...)` and
  backquotes, here-documents and here-strings, `sh -c`, `eval`, `bash <<EOF`, `xargs`, `find -exec`, loops and
  wrappers (`sudo`, `env`, `timeout`, ...). The program of jq, awk, sed, `python -c`, `node -e`, `perl -e` and the
  like, a grep or rg pattern, text given to `echo`, and a here-document fed to a program that is not a shell are data,
  not paths, though a home path named inside such a program is still refused; a script for a shell is checked as
  commands. Only an unquoted `/`, or a path outside the case, given to a lister or searcher counts as a sweep. It
  follows a `cd` inside the command and the call's working folder. A program `toolkit.doctor` resolves (an Android
  SDK's `apkanalyzer` or `aapt2` in your home folder) may be run by its path with the case's files as its arguments;
  listing or reading its folder stays blocked, and the message names the program the toolkit knows there. The message
  says to ask the lead (the lead: the examiner) and to use `nebula_toolkit_doctor`. Work on the case's files,
  opencode's temporary folder and single system files (`cat /etc/os-release`) runs as before. This is a guard against
  mistakes, not a boundary: a command that builds a path at run time gets past it;
- lets an agent write with the edit tools into the folder of an open derived artifact its own role began
  (`nebula_derived_begin`), in the session that began it, asking nebula-fx (`derived.get`) at each write. A sealed or
  failed artifact, another role's or another session's, a loose file in `derived/`, an artifact's `derived.json` or
  `MANIFEST.sha256`, and a path through a link are refused and recorded (`kind=blocked`, `tool=edit`). The lead and
  agents without a role write into no artifact;
- keeps a tool result too large for opencode (over 50 KiB or 2000 lines) in the case instead of opencode's data
  folder. The whole result goes into `.nebula/results/<time>-<tool>-<call>.json` (or `.txt`; folder 0700, files 0600,
  never overwritten). The agent gets its first lines (up to 16 KiB and 400 lines, long lines cut at 2000 characters)
  and a note with the file's path and how to page through it (the read tool with offset and limit, grep, or a narrower
  call). Custody gets `kind=result` with the size and SHA-256. A long shell output, which opencode's shell saves in
  its own data folder, is copied there too (up to 256 MiB) and the result names the copy. Results within the limits
  are marked whole, so opencode never cuts them into its folder. opencode's shell still writes every command's output
  to its data folder (`~/.local/share/opencode/shell/<project>/`, kept 7 days), outside the case; the plugin cannot
  stop that. Those files hold every command's raw output, credentials it printed included: delete that folder after a
  sensitive case;
- removes instruction files in folders above the case (an `AGENTS.md` or `CLAUDE.md` in your home folder or a parent
  folder) from opencode's system prompt, also when a session is compacted.

opencode loads those files from every folder up to your home folder and has no setting to stop it. Claude Code loads
them too, and the plugin cannot help there. `case.create`, `kit.installed`, `team.launch` and `team.status` warn about
each one: keep cases in a folder without one.

Outside a case folder the plugin does nothing. If nebula-fx cannot list its methods and the kit's copy cannot be read
either, the plugin offers a single tool, `nebula_unavailable`, that says why.

A `/case/review` subtask runs in a child session of the session that started it, so it may review only findings that
session did not write or change; an independent reviewer of the lead's own findings is a pane of its own
(`team.launch role=reviewer`).

A case made by an older nebula keeps working: `team.launch` adds the opencode files (keeping the others), and the old
`opencode.json` is removed only when it is exactly the one nebula wrote. Any other `opencode.json` stays, with a
warning, because opencode reads it too.
An `opencode.jsonc` an earlier nebula wrote has no policies and is kept as well; `team.status`, `team.launch`,
`team.context` and `kit.installed` say so. Delete `opencode.jsonc` and `.opencode/plugins/nebula.js`, and the next
`team.launch` writes them again.

The sources are in `forensics/` and are compiled in. A case keeps the copy it was created with.

Agents copy the kit's tool calls as they are, so the kit writes every call one way: the MCP tool name and `key=value`
arguments with the parameter names of the tool's schema (`task_update id=T-004 status=claimed`), or on the command
line `{{cli}} task.list role=web`. In opencode the same tools carry the prefix `nebula_` (`nebula_task_update`).
`tests/test_fx_team.cpp` checks every call in the kit against the real schemas (tool names, parameter names, value
types, required parameters), and fails when a method is missing from the "Tools by area" table of
`forensics/AGENTS.case.md`. A new method goes into that table, and a changed parameter into every kit file that calls
it.

- `team.roles` lists the roles with the title, summary and playbooks of each.
- `team.brief` returns a role's brief (mission, tools, procedure, rules, done criteria), its playbooks and the methods
  the role is given (`tools`). Inside a case it reads the case's own copy in `.nebula/`. `playbooks=false` leaves the
  playbooks out.
- `team.context` gives a role the case context as the custody log records it now: the case and its question, the
  authorization and whether it is in force, the scope, the role's open, claimed and blocked tasks (the lead also gets
  the board, and the lead and the reviewer the findings waiting for review), what this machine lacks, and the rules
  that always hold (among them: stay in the case folder, and ask the lead, who asks the examiner, for anything from
  outside it). `text` says it all as Markdown; the case plugin puts it in every opencode session's system prompt.
  Without `role=`, or with a name that is no role, it gives the case and the rules. Its "This machine" part says
  whether the nebula window answers (`nebula`: `reachable` or `unreachable: ...`; views, and the methods that open a
  pane, fail without it), the tools the role's methods use that are missing or whose pin in `forensics.json` is
  broken, with the methods that need them (`missing_tools`: `[{tool, problem, needed_by, optional_for}]`; the lead and
  an agent without a role hear of every method's), the isolation warnings of
  [opencode in a case](#opencode-in-a-case) and the sessions that moved to an opencode process the team did not
  start (as `team.status` says them). A tool that is installed but cannot run shows only in `toolkit.doctor`.
- `team.launch` starts a teammate: a coding agent (default `opencode`; for opencode the agent `forensic/<role>` on a
  session nebula names) in a new pane in the case directory, with a first prompt that points it at its brief and its
  tasks. It refuses unknown roles and `agent=shell` before anything reaches the window, and installs the kit (keeping
  existing files) when a file the agent needs is missing. It returns the pane, and for opencode `harness_agent` and
  `session`; `replaced_pane` when the role had a member already, and the kit's `warnings`. `model=` is passed on; for
  opencode it is `provider/model[#variant]`.
- `team.assemble` starts several teammates at once (default: the lead). It checks every role before starting any.
- `team.status` shows each member's pane, agent and opencode session (`pane_session` when the pane's opencode reports
  another one now), its agent state (`working`, `idle`, `blocked`, `done`; `gone` when the pane was closed; `unknown`
  when nebula cannot be reached), the subagent sessions started in the case (from the custody log, the last 30), task
  counts per role, blocked tasks, the findings waiting for review (drafts, needs-work, and verified ones whose review
  went stale), and warnings about instruction files above the case folder, about opencode's isolation in the case,
  and about each session that moved to an opencode process the team did not start: the case plugin's latest
  `kind=session` record with `details.resumed` for that session, unless the new process is one the team started (the
  process that made the first entry of a session `team.launch` opened). The warning names the session, its agent, when
  and to what it moved (`opencode's shared service`, `a standalone opencode`, ... with its pid and start time) and
  `case_custody session=<id>` to see what it did there. A resumed session is not listed among the subagents. It works
  without the nebula window.

```sh
nebula fx team.roles
nebula fx team.brief role=reviewer playbooks=false
nebula fx team.context role=web
nebula fx team.launch role=mobile-static where=split-right prompt="Triage E-0001 first."
nebula fx team.launch role=native agent=claude
nebula fx team.assemble roles=lead,web,reviewer
nebula fx team.status
```

## The machine interface

Harnesses and scripts drive the same methods through two subcommands of `nebula-fx` (also `nebula fx`):

- `nebula-fx methods` prints every method as one JSON array of `{name, tool, summary, kind, needs_case, schema}`:
  `tool` is its MCP tool name (`case_info`), `kind` is `read`, `write` or `active`, and `schema` is the JSON Schema of
  its parameters, the one `nebula fx help <method>` prints.
- `nebula-fx call <method>` reads the parameters as one JSON object on stdin (empty input is `{}`), runs the method
  with the same checks and records as every other way, and prints one JSON object on stdout.

| Exit | `call` prints | Means |
|---|---|---|
| 0 | `{"ok": true, "result": ...}` | the step ran |
| 1 | `{"ok": false, "refused": false, "error": "..."}` | the step failed: a mistake in the call (a missing or mistyped parameter), a tool that failed |
| 2 | `{"ok": false, "refused": false, "error": "..."}` | bad usage: an unknown method, stdin that is not one JSON object |
| 3 | `{"ok": false, "refused": true, "error": "refused: ..."}` | the case's rules refused the step |

`case.verify` through `call` exits with 0 and reports a case that does not verify as `"ok": false` inside `result`.

With `key=value` arguments, `nebula fx <method>` prints the result as JSON and exits with 0; with 1 when the step
failed or was refused (the message says which), the method is unknown or a value does not fit its type; with 2 when
an argument is not `key=value` or no method is given; and with 4 when `case.verify` finds that the case does not
verify.

```sh
nebula-fx methods | jq -r '.[] | select(.kind == "active") | .name'
echo '{"status": "draft"}' | nebula-fx call finding.list | jq '.result.matching'
```
