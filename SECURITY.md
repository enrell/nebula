# Security Policy

## Supported versions

nebula is pre-1.0. Only the latest release receives security fixes.

| Version | Supported |
|---|---|
| latest release | yes |
| older releases | no |

## Reporting a vulnerability

Please **do not open a public issue** for security problems.

Report privately through GitHub: go to the
[Security tab](https://github.com/enrell/nebula/security/advisories/new) of
this repository and choose *Report a vulnerability*.

Include the affected version and build (the commit it was built from), your
distro, steps to reproduce and the impact you expect. You can expect an acknowledgement within
a few days. Fixes are released as a new version and credited in the release
notes unless you prefer otherwise.

## Security model

nebula runs coding agents that read files and execute commands as you. What is
and is not a vulnerability follows from that:

- **The app's local server** listens on 127.0.0.1 only, behind a random token:
  the agents' MCP endpoint and, when nebula-core serves a UI, its WebSocket,
  each with its own. A way to use one without its token, or the WebSocket
  with the agents', is a vulnerability.
- **opencode**, when nebula starts it, listens on 127.0.0.1 with a random
  password. What its agents may do without asking is opencode's permission
  configuration.
- **Claude Code**, for the agents that run on it, is the `claude` installed
  on the machine, unmodified, run through Anthropic's Agent SDK by a helper
  process that nebula-core starts and talks to over standard input and
  output. nebula never reads its credentials, has no sign-in for it, and
  removes `ANTHROPIC_API_KEY`, `ANTHROPIC_AUTH_TOKEN` and
  `ANTHROPIC_BASE_URL` from its environment. Its own permission rules decide
  what asks. An agent works with permissions bypassed only when the person
  picks that mode (YOLO) for it, or for new agents in Settings; the board's
  agents never do, whatever the settings say.
- **Antigravity**, for the agents that run on it, is the `agy` installed on
  the machine, unmodified, run as `agy acp`, the interface its maker offers
  other apps, over standard input and output. nebula never reads its
  credentials, has no sign-in for it and never starts it with permissions
  skipped. It writes files without asking, outside the folder too, in every
  mode: nebula says so and gives it no role that must only read. A way to
  have it run a command nebula was told to refuse is a vulnerability.
- **Keys**: a provider's key goes to opencode's own store and a variable to
  your environment, in a file only you can read. The core does not log
  either, send it to an agent or put it in the state it sends the window,
  which shows a variable's value only when you ask. The programs you run,
  agents with a shell included, can read your environment: that is not a
  vulnerability. A tool call that gets nebula to hand out a value, or to set
  a variable you did not confirm, is.
- **Connectors** run or call MCP servers you add, with your account there.
  Each use asks first unless you turn that off.
- **Going back to before a message** keeps copies of the workspace's files, what
  git ignores left out, in nebula's settings folder, readable only by you:
  a secret in a file git does not ignore is copied with it. It writes and
  removes files only inside the workspace. A way to make it write through a
  link or outside of the folder is a vulnerability.
- **The board** runs commands: the checks, the setup and, when you press Play,
  the command that opens it, all confirmed by you for a
  project, as you, in a task's worktree, on code an agent wrote. What you
  confirmed is kept in nebula's settings, never in the project, so a
  repository cannot confirm its own commands. A way to
  make it run a command you did not confirm, or to merge, push or open a
  request without your click, is a vulnerability. Planners and reviewers are
  refused edits and most commands, and implementers `git push` and pull
  requests, by the engine's own permission rules: that keeps a cooperating
  agent in its role and is no sandbox. Your own rules for Claude Code apply
  to them too.
- **Another machine** is reached with the system's `ssh` and your keys, through
  a forwarded local port. Nothing listens beyond 127.0.0.1 on either side.
- **Background commands**: Stop ends commands an agent started, and on Linux
  also those another opencode runs for the same session. A way to make it end
  an unrelated process is a vulnerability.
- **MCP server** (`nebula mcp`): only install it in agents you trust. What
  agents read (tool output, evidence, web pages) is untrusted, and prompt
  injection through it is an inherent risk. When opencode names the calling
  session in a tool call (`params._meta`), the call never inherits the role,
  case, approval or harness ids of the environment the server was started in,
  which belong to another client.
- **Forensic cases** (`nebula fx`, `nebula-fx`, and the forensic MCP tools: `case_*`, `evidence_*`, `derived_*`,
  `finding_*`, `task_*`, `timeline_*`, `activity_record`, `toolkit_*`, `web_*`, `apk_*`, `android_*`, `emulator_*`,
  `qemu_*`, `frida_*`, `proxy_*`, `native_*`, `report_*` and `team_*`):
  - **Trust model.** Roles (`NEBULA_ROLE`), the examiner's approval (`NEBULA_APPROVAL`) and the harness's identity
    (`NEBULA_HARNESS`, `NEBULA_SESSION`, `NEBULA_PARENT_SESSION`, `NEBULA_AGENT`, ...) come from the caller's
    environment. They are attribution and an audit trail: the custody log records who claimed to act, through which
    harness and session, and with which approval, and the rules built on them (only the lead and the examiner change
    the scope, only the examiner or an approved lead changes the authorization, only the reviewer or the examiner
    reviews, never from the author's pane or session) keep a cooperating agent in its role. They are not a boundary
    against a model that has a shell: such an agent can set these variables, run `nebula-fx` as `examiner`, or write
    the case folder directly. What prevents that is the agent harness's own permissions and running only agents you
    trust; what shows it afterwards is the custody log and `case.verify` against a head kept outside the case.
  - **opencode in a case.** The case plugin runs each method as `nebula-fx call` without a shell, with every `NEBULA_*`
    variable of opencode's own environment removed and the caller's identity taken from what opencode says about the
    call (session, parent session, agent, message, tool call). The custody `via` of such a call is that statement, not a
    proof, and the `NEBULA_APPROVAL` the plugin passes after you approve a change is recorded as given. The plugin's
    screening of shell commands and fetches (nebula-fx, device tools, network tools aimed at the target, `webfetch` of a
    host in scope) is a guard against mistakes, not a boundary: an agent with a shell can hide a command (through a
    variable, a script file or another interpreter) and could run nebula-fx with forged `NEBULA_*` variables. What is
    enforced is nebula-fx's own checks (the scope, the authorization in force, the review gate, the state files'
    hashes), the read-only evidence files, and opencode's permission rules for its own tools (edits only under `notes/`
    and `work/`, and in `derived/` only where the case plugin answers opencode's ask with allow: the open artifact the
    agent's role began, in the session that began it, as `derived.get` says; without the plugin opencode asks you; no
    Code Mode; your approval for live steps, scope and authorization changes, web searches and work outside the case).
    The case turns nebula's global MCP server off, so opencode agents in a case get no terminal-control tools, and its
    opencode policies deny every other MCP server and every plugin but the case's own, so your servers' tools and
    instructions and your plugins' hooks stay out of the case. A broader policy (yours, the system's or an
    organization's) outranks the case's: the plugin then removes the MCP servers, `execute` and other plugins' tools it
    is shown, strips their instructions from `forensic/*` agents' prompts and refuses their Code Mode calls, but a
    plugin let in that way still runs its hooks. What got in is recorded once per opencode start (`kind=isolation`) and
    shown as a warning; an `opencode.jsonc` written by an earlier nebula has no policies and is reported too. The
    plugin's screening of shell commands that look outside the case (paths in a home folder, listings of folders outside
    it) is, like the rest of its screening, a guard against mistakes. It parses the command as the shell does (quotes,
    here-documents, `$(...)`, `sh -c`, `eval`) and lets the programs `toolkit.doctor` resolves run by their path, but a
    path built at run time, a script file or another interpreter gets past it. Instruction files in folders above the
    case (an `AGENTS.md` or `CLAUDE.md` in your home folder, which may hold private context) are kept out of opencode's
    prompts only: Claude Code still loads them, hence the warnings from `case.create`, `team.launch` and `team.status`.
    The kit files, the plugin included, are code and instructions the harnesses run: opencode's edit tools may not
    change them, but a shell can. `kit.installed` records their hashes, and `case.verify` reports a kit file changed
    since then (`kit_drift`, with a warning for the files that set permissions, tools or code) without failing the
    check. The isolation record counts the MCP servers the case kept out and names only servers that connected and
    plugins that loaded, so your server names stay out of custody, and the plugin's records and messages show paths
    relative to the case or as `~/...`. Tool results larger than opencode carries are kept in the case under
    `.nebula/results/` (0600, hashed in custody, checked by `case.verify`), and the agents are denied opencode's
    `tool-output` folder. These files hold results as the tools returned them: nebula's are masked like every result,
    and a shell command's output is as the command printed it (like files in `work/`). opencode's shell still keeps
    every command's output in its data folder (`~/.local/share/opencode/shell/<project>/`, 7 days), outside the case,
    credentials a command printed included: delete that folder after a sensitive case. opencode's shared service
    resumes a case's interrupted sessions by itself after a crash or a restart (a killed standalone run, a restarted
    service), and the work goes on there with the service's own environment and with its approvals going to whoever
    uses it. Every call names the opencode process it came from (`via.process`, the process facts in the isolation
    record), the plugin records a session that goes on in another process (`kind=session`, `details.resumed`), and
    `team.status` and `team.context` warn about a session that moved to a process the team did not start. That makes
    the move visible; it does not stop it: stop the service's session yourself if the work was not meant to go on
    there.
  - **Authorization and scope.** Every method that reaches outside the case (a host, a device, an app process) is
    refused unless the case holds a complete authorization that is in force: after `granted`, before `expires`, on an
    open case, and with a `scope.json` that matches the scope the custody log recorded. A date that does not parse
    counts as no authorization. An active step is recorded as started before it reaches its target, and does not run
    if that entry cannot be written. Each method checks its own target against the scope before it runs a tool, and
    the custody log records each refused step with the outcome `refused`. Hosts are parsed fail-closed: a host or URL
    that tools could read differently (user info, a backslash, whitespace or control characters, `%` or non-ASCII in
    the host, an IPv4 address in any form but dotted decimal, a bad port, a trailing dot) is out of scope, and tools
    are given the host or URL as it was checked. A pattern that covers far more than an engagement names (`*.com`, an
    IPv4 range wider than `/8`) is refused unless it is asked for with `broad=true`, and is then recorded as broad.
    `web.acquire` refuses a URL with user info, checks a `Host` header and a `proxy=` against the scope too, and never
    uses a proxy the environment names. It, and the page `proxy.browser` opens, also go only to an address the case has
    observed the client request or link (an in-scope host's root and well-known files, URLs acquired before and their
    redirects, the links of acquired pages and sitemaps, the observed addresses of sealed `web.bundle` artifacts of
    files `web.acquire` fetched and the routes of sealed `web.routes` artifacts of imported or captured HARs,
    recomputed from those records at each request and read only while the artifacts match their seal), and
    refuse a lead, recorded, unless a scope rule starting "Leads may be requested" allows leads: that rule, like the
    found-credentials one, is part of the authorization (the examiner's, or the lead's with approval). The index takes
    what the case's records say: a HAR an agent forges and imports, or a lead the target's own pages link to, gets past
    it, and a root on another port of an in-scope host is not a lead (the scope names hosts, not ports). Probing stays the examiner's decision, and the custody log shows every request and refusal. Package names are compared exactly, letter case included. Shared storage
    ignores letter case, so `android.pull` and `android.shell` refuse an app folder there while an out-of-scope app
    whose name differs only in case is installed. A way to make a method act on a host, package or device outside the
    scope, or without a current authorization, is a vulnerability.
  - **Network capture.** `proxy.start` decides by where the traffic goes, not by what the client claims: TLS is
    decrypted only when the CONNECT target is an in-scope host, the SNI names one or none, and the server's
    certificate names an in-scope host; anything else passes through untouched. A request is recorded only when the
    host it is sent to is in scope, whatever its Host header says; a mismatch is marked, a decrypted request for an
    out-of-scope host is killed, and each connection left alone is listed (`unrecorded.jsonl`, never its content).
    The addon re-reads the scope every 2 seconds: a host removed from it is no longer intercepted, and once the
    authorization ends or the case is closed nothing is decrypted, recorded or forwarded. `mode=observe` forwards,
    decrypts and records nothing, and only lists whom the client tried to reach. `emulator.start` gives the guest no
    network by default; `proxy=` takes only a proxy on this machine or an in-scope host, and the full network needs the
    authorization in force.
  - **Limits of the scope checks.** `android.shell` checks the command's text (apps, paths, patterns over every app's
    folders, commands that reach every app such as `logcat`, `dumpsys` without an in-scope package or `service call`)
    and resolves the absolute paths it names on the device; variables, command substitution or a `cd` and a relative
    path can still hide a target from it, so the device being an authorized lab device is the guarantee. In proxy mode
    the emulator's DNS and UDP do not go through the proxy. A connection to an in-scope IP address that sends no SNI
    is decrypted whatever the certificate names. A host added to the scope while a capture runs is not intercepted
    until a new one starts. `qemu.start network=user` gives the guest outbound NAT that the scope cannot restrict; it
    is off unless asked for, and needs the authorization in force.
  - **Paths on a device.** `android.pull` asks the device where a path leads (`readlink -f`, as the identity that will
    read it: root, the app through `run-as`, or the shell) and checks the resolved path against the same rules before
    tar reads it, so a link on the device cannot lead a pull into another app's data or a folder that holds every
    app's data. Through `run-as`, the resolved path must stay inside that app's private data.
  - **Commands.** External tools run from argument lists, never through a shell, with `LC_ALL=C.UTF-8` (or `C`) and
    `TZ=UTC`. Commands typed into panes (emulator, mitmdump, frida, gdb, lldb, rizin, Ghidra) quote every argument
    for the pane's shell (POSIX sh, fish, PowerShell, cmd), and a control character in a command, its environment or
    its folder is refused, since a pane would read it as a key press. A tool that runs past its time limit is stopped
    with every process it started. A way to inject a command through a case value, a file name or a tool parameter is
    a vulnerability.
  - **Debuggers on this machine.** gdb starts with `-nx` (no `.gdbinit`), auto-load off (no script a binary carries
    runs), auto-connect-native-target off (nothing runs or attaches on this machine), host source files hidden and no
    symbol server (`DEBUGINFOD_URLS` empty). Its `commands=` come from an allowlist; shell, python, source, `$_shell`,
    jit-reader-load, auto-load settings, `set logging`, monitor and the like are refused, as are `run`, `start` and
    `attach` before a remote target is connected, and file commands outside the case. Every target besides `file:`
    and `core:` needs a current authorization, `127.0.0.1` too, since a local port can be a forward to a device; what
    listens on it is recorded. lldb starts with `--no-lldbinit` and loads no scripts from symbol files.
  - **QEMU.** `qemu.start` takes only raw images and standalone qcow2 (no backing file, no data file, over the whole
    chain `qemu-img info` describes), since other formats open files their header names, and runs the image as the
    read-only backing file of an overlay. Its `extra` arguments are an allowlist: no networks, disks, sockets, logs,
    pid files, plugins or migration; firmware and kernel files only by absolute path outside the evidence; serial
    lines and monitors only on stdio, none, null or vc; `-vnc` only on a loopback address, without `websocket=` or
    `reverse=`; secrets only as files. An argument that names the case's evidence or carries a credential is refused.
  - **Credentials.** What a step records (its parameters, a short result, an error, the command line of each tool it
    runs) and the case store's own custody entries (titles, notes, review notes, rules, reasons, commands, evidence
    names and sources) have credentials masked: header values (also as `[name, value]` pairs), cookies, URL user info,
    query values, credential-shaped path segments and `;jsessionid=`-style path parameters, fields named like
    credentials, the values of credential flags in command lines (`curl -u`, `-b`, `-H`, `--password`, `--cookie`,
    keytool `-storepass`, `sshpass -p`, `mysql -p<pw>`, ...), and anything the secret rules find. Secrets found in
    evidence are shown masked, as a short prefix, the length and a fingerprint: HMAC-SHA256 under the case's own key
    (`.nebula/secret.key`, 32 random bytes, created with owner-only permissions), never a plain hash. Fingerprints match
    within a case, and a report shared without the case folder lets no one test guesses against them. Masking again
    leaves a mask as it is. Generated reports and their JSON twins mask machine records (custody details, tool output)
    the same way; text the team wrote was already checked as it was stored (credentials found in evidence and strict key
    and token formats, listed under `masked` in the answer), and the report masks in it only registered values and
    strict formats again, listing where under `rewritten`. A value that only its place marks as a credential (after a
    name such as `password=`, in a header written as prose) is not masked in text the team wrote, neither when it is
    stored nor in the report, so that placeholders stay as written; the custody entry of the call still masks it.
    Reports and the dashboard print home folders as `~` and case paths relative to the case. The text files nebula
    derives from evidence (`strings.txt`, YARA output, summaries, proxy and Frida summaries, the masked copies of Frida
    logs) are masked like the custody log. A tool's error message in custody or a report (a broken tool pin and
    `apk.extract`'s messages included) shows paths outside the case and the system's folders as `<path>`. A credential
    that reaches the custody log, or a report's machine records, in clear is a bug; report it.
  - **Credentials found in evidence.** Each credential-shaped value nebula masks is entered in the case's register,
    `.nebula/register`, as its fingerprint, its length and whether it was found in evidence or given by a caller,
    never the value; the file is owner-only, only appended to and never read or written through a link. A registered
    value is masked wherever it shows up later in the case. A found credential is a finding, not a key: an active
    step whose parameters carry one, and a `web.acquire` request that carries one, are refused and recorded, unless a
    scope rule starting "Credentials found in evidence may be used" allows it. That rule is part of the authorization:
    only the examiner, or the lead with the examiner's approval, adds it. The check sees only the values nebula
    masked; a credential that no rule took for one, or one an agent transforms before use, gets past it. Harness
    session ids (opencode's `ses_` ids, UUIDs) are identifiers and stay legible in the record. A value found in
    evidence also leaves its prefix in the register: the keyed fingerprint of its first 8 characters (at least 4 past
    the part its format shares), with the value's fingerprint and length, never the characters. A word that starts
    with it is masked in custody and in what agents write, so typing the start of a secret into a command does not put
    it in the record; a JWT's header, a value that starts like a word, a word itself and text shorter than the prefix
    are not masked that way, so a prefix shorter than that, or one hidden in a longer word, gets past it. Anyone with
    the case's key and the register could test guesses of those characters, as they could of the values; both live in
    the case folder beside the evidence that holds the values themselves. `case.secrets` names the places where a
    found value or its prefix is still in clear (state files, notes, work, reports, derived records, the custody log),
    by fingerprint, never the value.
  - **Where clear values stay.** The evidence originals (an acquired HAR and Frida log included); the case's state files
    and evidence records, which keep what people and agents wrote (apart from credentials found in evidence and strict
    key and token formats, masked as they are stored); large tool results kept in `.nebula/results/`; and raw tool
    output in derived folders: a proxy capture (`flows.jsonl`, `bodies/`, `flows.mitm`), a browser profile (cookies and
    storage), a Frida session's own log (`session.log`, `trace.log`, kept as the tool wrote it beside its masked copy),
    decoded and decompiled trees, sources recovered from source maps, and the session files of interactive tools (gdb's
    log and history, lldb's transcript, rizin and Ghidra projects), which hold what those tools showed. Treat the case
    folder as holding the evidence's secrets. Pass credentials in files (`headers_file=`), not in parameters; QEMU
    secrets go in files too (`-object secret,file=`).
  - **Evidence and custody.** Evidence is copied, hashed as it is read from the source and again on the copy, and
    stored read-only. The custody log is a SHA-256 hash chain of JSON lines. Every change to the case's state files
    (`case.json`, `scope.json`, `findings.json`, `tasks.json`, `timeline.json`) is recorded with the file's new
    SHA-256, and every acquisition and every sealed or failed derived artifact with the SHA-256 of its record. Each
    entry is synced to disk before the step returns; a change whose entry cannot be written or synced is undone, and a
    log with a damaged last line refuses new entries until `case.repair`. A state file changed outside nebula is never
    carried forward: the next write to it is refused and recorded (`state.mismatch`) until the lead or the examiner
    adopts it (`case.adopt_state`, which keeps the version found and both hashes); an edited `scope.json` is never
    read as the scope. An artifact's `MANIFEST.sha256` hashes its regular files and lists links as links
    (`# link "<path>" -> "<target>"`) and FIFOs, sockets and devices by name: nothing is read through a link, and
    nothing that could block is opened, so a tool's link to a file outside the case never puts that file's hash or
    contents in the record.
  - **A closed case.** Its custody log ends at the closing entry. What runs on it afterwards (`case.verify`,
    `report.build`, `activity.record`) and every refused attempt are kept in a hash-chained post-closure journal
    (`.nebula/after-close.log`, chained from the closing entry, checked by `case.verify`); reopening seals the journal
    into the custody log with its SHA-256. The case store refuses writes to a closed case, and a case cannot be closed
    while a derived artifact is open. Tool results a harness keeps in `.nebula/results/` are recorded in custody with
    their SHA-256 and checked by `case.verify` and the report. Who began an open derived artifact (`begun_by`,
    `begun_session`) is read from its `derived.begun` custody entry, never from the `derived.json` its tool can write.
  - **No writes through links.** Case files are never written through a link: a state file is written whole to a new
    file made exclusively beside it, synced and renamed over its name, and a link found at a case file or on a folder
    on the way refuses the write before anything is written. Reports, their twins and the dashboard are also written
    to new files made exclusively and then put in place, only inside `reports/` and `.nebula/`. On Linux these writes
    open the folders from the case root down one at a time without following a link (`O_NOFOLLOW` directory handles)
    and make, rename and remove names only through the handle of the folder that holds them, so a folder swapped for
    a link between nebula's check and its write leads nothing out of the case, not even a temporary file; a report or
    dashboard whose folder moved meanwhile is taken back. On Windows nebula checks the path for links and junctions
    before each step and again afterwards, which leaves that window open there.
  - **What `case.verify` detects:** an entry that was edited, removed from the middle, reordered or rewritten in another
    form; an evidence folder or acquisition without its counterpart in the log; an evidence record, an original or an
    extra file that does not match what the log recorded; a sealed or failed artifact whose record, manifest, files or
    links changed (a link added, removed or pointed elsewhere, a file replaced by a link), and a discarded one that is
    back; an evidence folder, record or original, an artifact folder, record or manifest, or a state file that was
    replaced by a link (reported, never read through); a state file edited outside nebula (an edited `scope.json` also
    stops every active step); a verified finding whose content or cited evidence changed after the review; and active
    steps that started and never recorded how they ended. With `head=`, a log that was cut back or rewritten after that
    head was taken; a tool result kept in `.nebula/results/` that is missing, a link or changed; a post-closure journal
    whose entries were edited or whose chain is broken, and a sealed one that changed. It reads the record in one
    snapshot under the case lock, so a step recorded while it runs is not reported as a change. It also reports, without
    failing, the kit files that changed, went missing or became links since `kit.installed`. On the command line it
    exits with 4 when the case does not verify.
  - **What it cannot detect:** a person with write access to the case folder who rewrites the log, the records and the
    files consistently; the chain is not signed, and the case's key lives in the folder too. The chain detects changes,
    it does not prevent them. Without `head=`, the last entries removed together with what they recorded. Changes inside
    open derived artifacts, in `notes/`, `reports/` and `.nebula/` (but for kept tool results and post-closure
    journals); a kit file changed for a while and put back since (the check compares the kit as it is now with what
    `kit.installed` wrote). To show a third party that the log was not cut back or rewritten, keep the custody head that
    `case.verify` and every report state somewhere the case's writers cannot reach, and pass it back with `head=`:
    entries up to that head are then covered, later ones only by the chain.
  - **Review.** Findings are reviewed by the reviewer or the examiner, never by their author or anyone who changed
    them, nor from their panes or harness sessions, nor from a session one of those started. A verification needs
    notes that name what was re-checked. Like roles, these are checks on what the caller says about itself (see the
    trust model): the gate keeps one agent from approving its own work, it does not authenticate people.
  - **Untrusted files.** Files written from untrusted input (source maps, APK entries, tar archives pulled from
    devices, decoder output) stay inside their derived folder: no absolute paths, no `..`, no symlink escapes. The
    examination methods read a tool's output only through regular files: links, junctions and shortcuts a decoder
    leaves are not followed, and FIFOs, sockets and devices are not opened. `frida.stop` and `proxy.stop` refuse
    before acquiring anything when a file they would write is a link. `evidence.add` and every `evidence` parameter
    refuse a file in the case's own `.nebula/` folder (its secret key and run state) and a path inside the case that a
    link leads out of; `proxy.ca path=`, `frida.server path=`, `frida.run script=` and `native.yara rules=` refuse a
    file in any case's `.nebula/` folder, through a link too, and `proxy.ca` reads only a regular file of at most
    1 MiB. A `case.json` planted inside evidence or a derived folder is never taken for the case. An escape is a
    vulnerability.
  - nebula ships no capability to bypass security controls (certificate pinning,
    root or debugger detection, anti-tamper) and no exploitation. The Frida
    scripts it includes observe; they do not change arguments, return values or
    control flow.

Out of scope: an attacker who already runs code as your user, behaviour of
third-party agent CLIs you launch inside nebula, and bugs in the third-party
tools the forensic layer drives (adb, apktool, jadx, Frida, mitmproxy, QEMU,
gdb, Ghidra, ...).
