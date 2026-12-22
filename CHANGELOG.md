# Changelog

All notable changes to nebula are documented here. Release tags match `project(nebula VERSION …)` in `CMakeLists.txt`.

## Unreleased

### Removed

- **The Qt window** (`qml/`, its terminal, panes, views, launcher, `nebula ctl` and the automation socket), replaced by the desktop app, with its packages, installers (`install.sh`, `install.ps1`) and release workflow. `nebula-fx`, the forensic engine, stays; its steps that opened a pane, and opening a `.neb` report, have no window for now.

### Added

- **The desktop app** (`app/`, Tauri 2): a new window for investigations run by several opencode agents, replacing the Qt window for that work. See [docs/app.md](docs/app.md).
  - **The window**: navigation on the left (search, new agent, automations, code review, the investigations and their agents), the agent in the middle, and a panel of tools on the right, in tabs, that can take the whole window. Both sides are resized by their edge and closed with a button or a key. The home screen asks *What should we work on?* and picks the machine and the folder.
  - **Agents**: up to eight, opened with one key (`Ctrl+N`): the first message is the task and the goal, and names it; `Ctrl+Shift+N` sets a name, goal, model and skills up front; the navigation shows each one's state and whether it needs you (a permission) or asked you something, and how its last answer opens. Sessions stream reasoning, tool calls and text; the composer always names the agent a message goes to and picks its model.
  - **Answers that flow**: text shows at an even pace instead of in bursts, as Markdown from its first word, with the end of the conversation in view until you scroll up. Answers and blocks of code have a button to copy them, and `↑` in an empty message brings back what you sent.
  - **Agents on Claude**: beside opencode's, agents that run on the Claude Code installed on the machine, through Anthropic's Agent SDK and with your own sign-in: its models and efforts, permissions, questions, plans to approve, subagents, background commands, commands, images, sessions to resume, plan limits, and how many work at the same time. Settings says so when the installed Claude Code is older or much newer than the one nebula was made for.
  - **Agents on Antigravity**: agents that run on Google's Antigravity CLI (`agy`) installed on the machine, through the Agent Client Protocol it offers other apps and with your own sign-in: its models and efforts, modes, permissions, questions, images, commands, connectors and sessions to resume. It writes files without asking, so it neither plans nor reviews the board's tasks.
  - **Kinds of work**: Code, Investigation, General and Games, each with its own list, instructions for the agents, tools, connectors and default model; General needs no folder. What was there before is in Investigation.
  - **The board**, in Code and Games: a sentence becomes a card with a planner, and once you approve it an agent implements it in a branch and worktree of its own, nebula runs the project's checks, and another agent that can only read reviews it. What fails goes back on its own, up to three rounds; then you merge it, open a pull request or say what to change. What is merged is what was checked and reviewed, and a project's checks run only after you confirmed them on this machine. Each role has its model and effort, from any engine that can do it.
  - **Images, videos, sounds and 3D models** an agent makes show in the conversation, in the files and in what it changed, over SSH too; a **Gallery** in General and Games lists them.
  - **Images you send** show as small squares that open over the window, where one is marked (arrow, box, drawing, text), cropped, has a part hidden or gets a comment of its own before it goes.
  - **General** starts a conversation to study, research, write or make an image, with the agent told how. **Games** has design, code, art and sound as kinds of task, a playtest whose screens you and the reviewer see (Godot found on its own), and a Play button on what is ready.
  - **Several workspaces open at once**: opening a folder no longer closes the one before; its agents keep working, and the navigation shows them all.
  - **Models, providers and keys**: Settings lists every model with its context, output, efforts and price, connects opencode's providers by key or sign-in, adds one of your own after showing the change to the configuration, and keeps your environment variables. An agent that needs a key asks for it in a box (`nebula_env_request`) and is told only that it was saved.
  - **Connectors**: MCP servers (Higgsfield, Tripo or any other) set up once for every engine, by mode, asking before each use.
  - **Context**: how much of the model's context a conversation uses, what fills it, and a button to compact it, for every engine.
  - **Questions with options** from any engine are answered with a click or a key.
  - **Subagents**: the subagents an agent launches show in its session with their state and time, and open to their own conversation.
  - **Resume a session**: the engines' sessions, from this folder or any other, become agents with their whole conversation; one from another folder is resumed there, or, for opencode's, moved here.
  - **Move an agent to another folder**: its session moves there and that folder becomes the workspace.
  - **The composer**: `/` runs one of opencode's commands, `@` attaches a file of the workspace or another agent's context, images and files are pasted, dropped or attached, and an effort picker beside the model sets its variant.
  - **In the background**: what an agent left running shows above its composer, with its output as it comes and Stop. A command or subagent that holds an agent moves there with a button or `Ctrl+B`, for opencode and Claude. A command that ended unseen, or with its opencode, no longer stays as running, and Stop says whether it stopped anything. What is typed in the terminal always arrives in order.
  - **Appearance**: tool calls detailed or compact, colors, fonts and sizes, contrast, motion, diff view, wrapping and markers, and the home screen's background; `Ctrl +`, `Ctrl −` and `Ctrl 0` zoom the window, and every screen fits a small or zoomed one. **Session history** lists the engines' sessions to resume or archive.
  - **Tools**: Files (`Ctrl+P`), a Terminal in the workspace, a Browser, a Side chat about the agent's work, Subagents and Pull requests, beside Overview, Case, Requests, Tests and Review.
  - **Automations**: agents that start on a schedule in an investigation, from a template or your own prompt; agents can create one (`nebula_automation`).
  - **Code Review**: the pull requests waiting for your review, their diff, and an agent to review one.
  - **Settings** as a page, and **New investigation** from a template, which makes the folder and starts its agents.
  - **Overview**: the agent's to-do list, and each thing you asked with how it was answered, what it changed and how long it took. It is read from the conversation: no model is asked, so it costs nothing.
  - **Case**: the source of truth the agents keep (credentials, session cookies, JWTs decoded with their expiry, protections, cryptography, routes, hypotheses, measurements), editable, with changes since you last looked marked.
  - **Requests**, **Tests** and **Review**: the recorded requests side by side with the same route from another source; hypotheses and measurement charts; what each agent changed, with a question about a hunk sent to its author.
  - **Sharing and procedures**: another agent's context or the whole Case attached to a message, opencode skills loaded from the composer, and playbooks started with one click and followed step by step. A playbook that changes production asks first.
  - **Workspaces on another machine over SSH**: the desktop app (on Windows, say) runs nebula-core on a Linux machine you reach over SSH and becomes its screen, through a tunnel, with its folders browsed from the window; nebula-core and its opencode end there when the window closes or the connection drops (`just app-remote-install HOST`).
  - The opencode server nebula starts ends with it, even when nebula is killed or crashes (a job object on Windows, the parent-death signal on Linux), runs without a console window on Windows, and is started again if it ends while its workspace is open. `opencode` is found on PATH or where its installers put it, the OpenCode desktop app's CLI on Windows included.
  - Tests: core unit tests, the whole UI end to end against a fake opencode, the harness against a real opencode and model, the desktop app driven through its webview, and benchmarks (`just app-*`).
- **Forensic investigations**: nebula becomes a workspace where a team of agents investigates web and mobile apps under a recorded authorization and scope, following ISO/IEC 27037/27041/27042/27043, NIST SP 800-86/800-101 and OWASP WSTG/MASTG/MASVS. See [docs/forensics.md](docs/forensics.md).
  - **Cases**: authorization and scope (hosts, `*.domain`, CIDR, packages, devices), evidence copied, hashed as it is read and again on the copy, and stored read-only, derived artifacts with their tool, version, command and a manifest, a SHA-256 hash-chained custody log of every change and tool run, findings that stay drafts until someone else reviews them, a board, a timeline, and `case.verify`. Several agents can work on one case at once.
  - **Authorization in force**: active steps are refused outside the scope, before `granted`, after `expires` (a date, or a date and time with its offset), on a closed case, and when `scope.json` does not match the custody log. An `expires` before `granted` is refused. Each refusal, the case's own included (a path in `.nebula/` given as evidence, a link out of the case, a review by a finding's author or from their pane), is recorded with the outcome `refused`, apart from failures. Hosts are parsed fail-closed: user info, backslashes, whitespace, percent-encoding, IPv4 in any form but dotted decimal and the like are never in scope, and tools get the host or URL exactly as it was checked. Android package names are compared exactly, letter case included.
  - **Integrity checks**: every change to `case.json`, `scope.json`, `findings.json`, `tasks.json` and `timeline.json` is recorded with the file's SHA-256, and every acquisition and every sealed or failed artifact with its record's. `case.verify` checks the chain (each line exactly as written), every evidence folder, record and original, every sealed and failed artifact, the state files and the reviews against the log. `case.verify head=` and `report.build head=` show whether a custody head kept outside the case is still in the log. `case.repair` sets aside a custody line cut short by a crash, which otherwise stops new entries. Custody entries are synced to disk as they are written. Artifact manifests record symbolic links as links and never follow them, so nothing outside the case is hashed, and `case.verify` reports a link added, removed or pointed elsewhere. The chain detects changes; a head kept outside the case detects truncation.
  - **The review gate**: findings are reviewed by the reviewer or the examiner, never by their author or anyone who changed them, nor from their panes or harness sessions. `verified` needs references, sealed artifacts and notes of at least 40 characters naming a cited id; a refutation or a request for work needs 20. A review records what it saw: when the finding or its evidence changes, the review goes stale, and the report and the panel say so.
  - **Credentials stay out of the record**: custody entries (the store's own included), results and reports mask header values, cookies, URL user info and query values, credential flags in command lines (`curl -u`, `-H`, `--password`, `--cookie`, ...) and anything that looks like a secret, as a short prefix, the length and a fingerprint keyed to the case (`.nebula/secret.key`), never a plain hash. Masking twice gives the same text. The evidence and the tools' raw output keep the clear values.
  - **Methods** for web routes, bundles and source maps; APK triage, decoding, decompilation, manifest and strings; Android devices, live acquisition, the Android Emulator and QEMU; Frida observation and mitmproxy capture; native triage, YARA, gdb, lldb, rizin and Ghidra; and the report. Each is an MCP tool, a `nebula fx` command and, for the common ones, a button in the case panel. A tool that fails leaves a failed artifact with the reason, and a step that never ran is discarded, both recorded. `derived.begin`, `derived.seal` and `derived.fail` record work no method does. A step reuses an earlier artifact only when it was made from the same input with the same options; `force=true` redoes it. `toolkit.doctor` says which tools are installed, which are there but cannot run (`broken`), and how to get the others; nothing is installed for you. Tools can be pinned in `~/.config/nebula/forensics.json`, and a broken pin is an error, never a silent fallback.
  - **The team**: role briefs (lead, web, mobile static, mobile dynamic, network, native, reviewer, reporter), playbooks and the method are written into every case with `AGENTS.md`, `.mcp.json`, `.gemini/settings.json`, `opencode.jsonc` and `.opencode/`, so agents started there know how to work; `team.launch` starts one in a role. An agent in a nebula pane without a role is recorded as `agent:pane-<N>`, never as the examiner, and roles are compared trimmed and in lowercase.
  - **The case panel** (`Ctrl+Shift+I`): the authorization, the board, the findings and their reviews, the evidence and the custody log, live; review drafts, verify the case, build the report, launch the team. Lists update in place, keeping your scroll position and the review notes you are typing. A case that cannot be read says why. Everything agents wrote is shown as plain text. `case.dashboard` shows the same as a view, with the integrity problems and stale reviews.
  - **`nebula-fx`**: the forensic CLI and MCP server without the window, built with `-DNEBULA_CORE_ONLY=ON` where Qt WebEngine is not available. Values take their parameter's type (`reference=0123` stays text), and `key=@-` reads one from stdin.
- **Forensics, governance**:
  - The scope and the case record are the lead's and the examiner's; the authorization fields the examiner's, or the lead's with `NEBULA_APPROVAL`.
  - Broad host patterns (`*.com`, `*.co.uk`, IPv4 wider than `/8`) need `broad=true` and are recorded as broad.
  - Rules of engagement and a finding's steps are free text, never split at commas.
  - A closed case refuses every change but reopening (with `reason=`), `case.verify`, `report.build` and `activity.record`; its custody log ends at the closing entry, and what runs or is refused afterwards goes to a hash-chained post-closure journal that `case.info`, `case.custody after_close=true`, the dashboard, the report and `case.verify` show. A case does not close while a derived artifact is open; reopening seals the journal into the custody log.
  - A state file changed outside nebula is never written over: `state.mismatch` is recorded until `case.adopt_state` takes it in.
  - Active steps record a `started` entry first; `case.verify` and the report list those that never ended.
  - `case.verify` records its problems; `nebula fx case.verify` exits with 4 when the case does not verify.
  - Tasks: a claimed or blocked task is its holder's; `force=true` is the lead's; `dropped` needs a reason.
  - `evidence.transfer` records a handover; `derived.annotate` adds a correction or a note to a sealed artifact.
  - `activity.record` records what an agent's harness saw outside nebula's methods.
  - Harness identity in custody: `via` (harness, session, parent session, agent, message, tool call) and `approval`, from `NEBULA_HARNESS`, `NEBULA_SESSION`, `NEBULA_PARENT_SESSION`, `NEBULA_AGENT`, `NEBULA_MESSAGE`, `NEBULA_TOOL_CALL` and `NEBULA_APPROVAL`; without a role or pane the actor is `agent:<harness>[/<agent>]`.
  - The case never writes through a link, nor, on Linux, through a folder swapped for one while it writes.
  - `case.verify` reads the record in one snapshot under the case lock, so a step recorded while it runs is no longer reported as a problem. It also compares the case kit with what `kit.installed` wrote and reports each file that changed, went missing or became a link (`kit_drift`, `warnings`, louder for the files that set permissions, tools or code) without failing; the report and the dashboard show them under *Case kit changes*.
  - Credentials found in evidence: every credential-shaped value nebula masks goes into the case's register (`.nebula/register`, fingerprints only) and is masked wherever it shows up later in the case. An active step, or a `web.acquire` request, that carries one found in evidence is refused unless a scope rule starting "Credentials found in evidence may be used" (the examiner's, or the lead's with approval) allows it.
  - Review tasks: `task.add` and `task.update` take `findings=`; `finding.review` marks the reviewer tasks that list the finding and closes a task once all its findings have a verdict (`tasks_updated`).
  - A step whose tool is missing says to ask the examiner, through the lead, rather than look for it elsewhere on the machine; `toolkit.doctor` lists the methods that need each tool (`needed_by`, `optional_for`, `needed_when`) and how to add one (`to_add_a_tool`).
  - `finding.list` answers one-line summaries (`id=`, `full=true` for the whole text) and `case.custody` pages (`last` up to 100, `before=`, `action=`, `actor=`, `compact`, `fields`); both say when they are cut and give the call for the next page.
  - `web.bundle` labels each address `observed` (the client's own code requests it) or `lead`, with the reason, and lists what to request plainly in `to_request`; the kit states one observed-vs-lead rule.
  - Reports print what the team wrote as written: only registered values and strict credential formats are masked, and `rewritten` says where. Agent-written fields are masked as they are stored when they hold a credential found in evidence or a strict format (`masked`). Home paths print as `~` in the report and the dashboard.
  - `task.update` on a task someone else holds tells the lead or the examiner whose it is and that `force=true` takes it.
  - `case.verify` and `report.build` check the large tool results the opencode plugin keeps in `.nebula/results/`.
  - `derived.list` gives every artifact's folder and, with `derived.get`, who began it (`begun_by`, `begun_session`, as recorded in custody).
  - `dexdump` is a toolkit tool.
  - Leads are the examiner's call: `web.acquire`, and the page `proxy.browser` opens, go only to an address the case has observed (an in-scope host's root and well-known files, URLs acquired before and their redirects, the links, forms and scripts of acquired pages and sitemaps, the observed addresses of sealed `web.bundle` artifacts of fetched files and the GET routes of `web.routes` ones of imported or captured HARs, read only while they match their seal; a `{n}` filled with a value something acquired shows). Anything else is a lead, refused and recorded unless a scope rule starting "Leads may be requested" (the examiner's, or the lead's with approval, like the found-credentials rule) allows it. The kit has the lead ask the examiner instead of ordering leads requested.
  - `case.secrets` says where a credential found in evidence appears in clear in the state files (by field), `notes/`, `work/`, `reports/`, the derived records and hand-begun artifacts, the custody log and the post-closure journals, by fingerprint and place, never the value; the kit tells agents to use it and never to type a secret or part of one.
  - A value found in evidence also leaves its prefix in the register (a keyed fingerprint of its first characters, never them): a word of 8 or more characters that starts like it is masked in custody and in what agents write (`grep -c 'AKIACODEEXA…'`), with limits that keep plain words, a format's shared part (`sk_live_`) and JWT headers out.
  - `case.custody session=` gives the entries one harness session made.
- **Forensics, machine interface**: `nebula-fx methods` (every method with its tool name, kind and schema) and `nebula-fx call <method>` (JSON in on stdin, JSON out; exit 0 ok, 1 error, 2 usage, 3 refused).
- **Forensics, reproducibility**: tools run with `LC_ALL=C.UTF-8` (or `C`) and `TZ=UTC`, recorded per run; nebula's build is recorded with its own artifacts and printed in the report, next to each of them.
- **Forensics, methods**:
  - `toolkit.clock` records this machine's clock and its NTP sync; each `timedatectl` and `chronyc` run is a `tool.run`.
  - `android.components` shows an app's components and their state without starting any.
  - `apk.decode decoder=nebula` decodes without apktool; `apk.manifest` and `apk.strings` fall back to it.
  - `apk.extract` writes a listing (`apk-extract`), takes `max_bytes` and stops before the disk runs low.
  - `web.acquire` keeps the request as sent, names error responses, and takes an in-scope `proxy=`.
  - `web.routes` records the attributes of the cookies each route sets.
  - `proxy.start mode=observe` lists whom a client tries to reach without forwarding anything.
  - `emulator.start network=none|proxy|full` (none by default), a headless mode without a pane, and an `emulator.json` lab record.
  - `native.gdb batch=true` runs gdb without a window and seals the transcript.
  - `report.build replace=true`, which keeps the earlier report until the new one is in place; the report adds the integrity history, refused steps by kind, unfinished steps, annotations, the `notes/` files and nebula's build.
- **opencode in a case**: opencode 2 is the team's default agent. Each case gets a plugin and one agent per role (`forensic/<role>`) with exactly its tools, your approval for live steps and scope or authorization changes, custody records of the agent's own steps (shell, fetches, searches, edits, subagents, approvals), blocks on shell and fetch shortcuts around the case's tools, the live case context in the system prompt, the playbooks as skills and `/case/...` commands; nebula's global MCP server is off inside the case. New `team.context`; `team.status` lists sessions and subagents; `team.brief` lists a role's tools.
  - `case.create`, `team.launch` and `team.status` warn about an `AGENTS.md` or `CLAUDE.md` in a folder above the case (agents load them as instructions; the plugin keeps them out of opencode's prompt) and about an `opencode.json` in the case that nebula did not write (`warnings`).
  - The `AGENTS.md` card no longer copies the authorization and the scope: agents read them live (`team_context`, `case_info`).
  - The case panel's review notes show the rule and a character count.
  - The case keeps the rest of your opencode setup out: its `opencode.jsonc` denies every MCP server (`mcp.use`) and every plugin but the case's own (`plugin.use`), and no agent has Code Mode. Where a broader policy lets more in, the plugin removes the MCP servers, `execute` and other plugins' tools, strips Code Mode, MCP and other plugins' instructions from the `forensic/*` agents' prompts and refuses their Code Mode calls. It records what got in once per opencode start (`activity.record kind=isolation`), and `team.launch`, `team.status`, `team.context` and `kit.installed` warn about it, and about an `opencode.jsonc` an earlier nebula wrote without the policies.
  - Shell commands that look outside the case (a path in a home folder, a listing or search of a folder outside the case, anything on `/`) are blocked and recorded (`kind=blocked`), with the advice to ask the lead, or the examiner for the lead.
  - `team.context` tells the agent about this machine: whether the nebula window answers (`nebula`) and which tools its methods use are missing (`missing_tools`). A new rule that always holds: stay in the case folder and ask for anything from outside it.
  - The shell screen reads commands as the shell does (quotes, here-documents and here-strings, `$(...)`, `sh -c`, `eval`): jq, awk and sed programs, grep patterns, `python -c` programs and here-documents are no longer taken for paths, and blocked records carry the whole command.
  - Agents run the programs `toolkit.doctor` resolves (an Android SDK in the home folder) by their path; listing their folders stays blocked.
  - Tool results larger than opencode carries are kept in the case (`.nebula/results/`, recorded with their hash) instead of opencode's data folder; the agent gets their head and the path, and opencode's `tool-output` folder is denied.
  - Agents write with the edit tools into an open derived artifact their role began, in the session that began it; sealed, failed and other roles' artifacts stay closed.
  - The isolation record counts the MCP servers kept out instead of naming them; the plugin's records and messages show paths relative to the case or as `~/...`.
  - Every call names the opencode process it comes from (`via.process`; its pid, start time, mode: the shared service, a standalone run, a server, and version in the isolation record). A session another opencode process worked on is recorded when it goes on in a new one (`kind=session`, `details.resumed`), as when opencode's shared service resumes a killed run's sessions by itself, and `team.status` and `team.context` warn about a session that moved to a process the team did not start.
  - Adding a rule that allows found credentials or leads asks for your approval (`nebula_authority`), like other authorization changes.
  - The case panel lists a closed case's post-closure journal at the top of *Activity*, marked *after close*.
  - `just e2e-opencode` runs the kit in the real opencode 2 with a fake model, offline; CI runs it too and prints "skipped: ..." where opencode 2 is missing.
- **opencode 2**:
  - State straight from opencode's TUI (OSC 7501): exact working, blocked and idle without a plugin.
  - `agent.launch agent=opencode` takes `harness_agent`, `session` and `model` (`provider/model[#variant]`) and returns the session.
  - `nebula opencode-start` creates the session with its agent and model before the TUI opens on it.
  - Panes restore on their exact session.
  - The MCP server attributes a call to the opencode session it names (`_meta`), never to the server's environment.
- **Automation**: `pane.find agent_session=`; `agent_session` and `process` in `pane.get` and `pane.list`; `build` in `status`; `whoami` reports the harness and session.
- **`agent.launch env=...`**: environment variables for one agent's process. Names are checked, and values with control characters are refused before anything is launched.
- **`just system-install`**: builds the checkout and installs it on your desktop, as a pacman package on Arch (`just system-uninstall` removes it) and into `PREFIX` elsewhere. It clears a launcher entry and link that `install.sh` left in `~/.local` after its files were deleted. `just uninstall` also removes `nebula-fx` and the `.neb` type.

### Changed

- **A launch prompt with line breaks, tabs or other control characters** is pasted into the agent once it is ready instead of being typed on its command line, where the shell would take them as key presses.
- **The MCP server** introduces itself with nebula's version and with instructions for working in a case.
- **opencode integration**: no plugin is installed any more; nebula's opencode 1 plugin is removed at startup, only when it carries nebula's marker. The MCP entry is `mcp.servers.nebula`; an older nebula's `mcp.nebula` is moved there, and one nebula did not write is left alone (the install says so).
- **Agent config files** are written whole to a temporary file that then replaces them (a link is written through, and the file keeps its permissions), and are never overwritten when nebula cannot read them or when they hold comments.
- **Build id**: `git describe` of the source, with `-dirty` when it has uncommitted or untracked changes, worked out at every build (`-DNEBULA_BUILD_ID=` overrides it).

### Changed for scripts (forensic methods, against earlier development builds)

- `apk.strings`: `limits.files_cut_at_4_MiB` is now `limits.files_cut`.
- `toolkit.install_script`: `path=` is refused; the script comes back as `script`, or as a derived artifact with `save=true`.
- `qemu.start`: `-vnc` must listen on loopback (`127.0.0.1:<n>`, not `:0`), without `websocket=` or `reverse=`; `extra` is an allowlist; `format` is `raw` or `qcow2`; `network=user` needs the authorization.
- `emulator.start`: the case state moved from `emulator` to `emulators`, keyed by serial; the network is none unless asked; `headless=true` opens no pane.
- `emulator.stop`: waits for the emulator to leave adb (`wait=`), fails when it does not, and acquires no header-only pcap.
- `frida.stop`: `log` points to `session.masked.log` or `trace.masked.log`; `session.log` and `trace.log` stay as the tool wrote them.
- `proxy.start`: `har_dump` and `note` are gone from the result; mitmproxy writes no `capture.har`, nebula builds it at `proxy.stop`.
- `native.gdb`: targets on this machine need the authorization too; `session.json` has no `started`.
- `native.yara`: `rules=` takes only `.yar`/`.yara` files; an incomplete scan fails.
- `report.build`: `path=` must be inside `reports/`; an existing report is refused unless `replace=true`; the JSON twin is format 4 (with `rewritten`, `after_close` and `kept_results`), and its SHA-256 (`json_sha256`) is in the result and the custody entry; the result adds `rewritten` and `warning` when the report masked text agents wrote.
- `web.*`: `generated` is gone from `routes.json`, `bundle.json` and `sources.json`.
- Web and APK results nebula made itself before it recorded its build are made again once instead of reused; so are `native.triage` results another nebula build made.
- `team.launch` and `team.assemble`: the default agent is `opencode` (`agent=claude` for the old default); opencode members get no `NEBULA_ROLE`, their role is their agent `forensic/<role>`.
- The case kit writes `opencode.jsonc` and `.opencode/` instead of `opencode.json`, and removes the old `opencode.json` only when it is exactly the one nebula wrote.
- In a case, opencode's edit tools write under `notes/` and `work/` only, and into an open derived artifact the agent's own role began; everything else in the case folder (and outside it) is denied.
- `android.pull`: `/dev/mapper/<name>` is refused like the other raw block devices.
- `apk.extract`: messages show the case folder as `<case>` and paths outside it as `<path>`; a broken `forensics.json` pin names other paths as `<path>`.
- Harness session ids (`ses_...`, UUIDs) under `session`, `parent_session`, `child_session` and `editor_sessions` are no longer masked in custody, results and reports; other values there still are.
- A missing tool's error reads `<tool> is not installed (<purpose>). An agent asks the examiner (through the lead) ...`, and a broken pin's calls the file "nebula's forensics.json" instead of giving its path.
- `case.verify`: the result adds `kit_drift` and `warnings`, and the custody entry `kit_drift` (the first 50) and `kit_drift_total`; the report's JSON twin adds `limitations.kit_drift` and `limitations.kit_drift_security`. It also adds `results` (kept tool results) and `after_close` (post-closure journals), and fails on a problem in either.
- `finding.list` and `case.custody` return objects (`{findings, ...}`, `{entries, ...}`) instead of arrays; `finding.list` gives summaries unless `id=` or `full=true`, and `case.custody` the newest 50 entries unless `last=` (at most 100).
- A closed case: `proxy.stop`, `frida.stop` and `emulator.stop` are refused like other changes (a case no longer closes while one of their artifacts is open), and the steps that still run are recorded in `.nebula/after-close.log`, not in `custody.log`.
- `derived.begin` returns `dir` relative to the case (`derived/D-0002-<kind>`); `derived.list`'s `dir` is the artifact's folder, open ones included.
- Writes of agent text answer `masked` and `masked_note` when nebula masked a value before storing it.

### Fixed

- **Titles and summaries could be read as markup**: pane, tab, sidebar, view and dialog titles and agent summaries are shown as plain text, and the window's QML engine loads only local files and its own resources, so text from a terminal or an agent can no longer make the window fetch a URL.
- **Agents launched in fish panes** got a changed prompt, or an unclosed quote, when the prompt or model held a backslash: the command line is now quoted the way fish reads it.
- **MCP tools waited out their timeout** when nebula closed the connection, and could take an event line for the answer. They now skip events and fail at once with a message.
- **Dragging the explorer's edge could squeeze the panes to nothing**: a drag now leaves them at least 200 px, and the sidebar, explorer and case panel widths stay within bounds however they are set (a drag, `settings.set` or `settings.json`).
- **Forensic cases on Windows**:
  - **Link-safe writes**: a write in a case could follow a link to nowhere and create the file where it led. A folder on the way could also be swapped for a link while it was written into. Files are now made without following a link, and the folders on the way are held open, so Windows refuses to move them until the write is done.
  - **Busy files**: replacing or removing a case file could fail with "Access is denied" while another program, such as an antivirus or the search indexer, briefly held it. That step is now tried again for about a second.
  - **Hidden paths**: paths hidden from agents' messages were shown as `C:<path>` when written with forward slashes, and the paths nebula is meant to keep visible were hidden too.
  - **Home folder**: nebula reads the home folder from `USERPROFILE`, as opencode does, so both look for `~/.config/opencode` in the same place.
  - **opencode case plugin**: it writes case paths with `/`, finds the home folder written either way, and on teardown lets the custody records already queued finish.

### Removed

- **The built-in operator**: the agent that ran nebula for you (`Ctrl+Shift+I`) is gone, with its ACP/native drivers (`src/operator.*`, `src/nativeagents.*`, `src/acp.*`), the operator chat panel, its settings (`operatorAgent`, `operatorModel`, `operatorApproveAll`), the wizard step and `nebula ctl operator.ask`. External agents keep the same control through the `nebula mcp` server and the automation socket.

## 0.6.0 — 2026-11-29

### Added

- **Devin support**: panes running `devin` are recognized as agents, with working/blocked/done state from the screen or exact hooks; the launcher knows Devin (initial prompts go after `--`), sessions restore into the same conversation with `devin --resume`, Settings > Integrations installs the hooks and the nebula MCP server into Devin's config, and the built-in operator can use Devin's native ACP server.

## 0.5.3 — 2026-11-25

### Changed

- **A new icon**: a glowing spiral nebula around a terminal prompt, for the launcher, the tray and (new) the window itself on X11 and Windows.

### Fixed

- **The tray icon was a "missing icon" placeholder**: it was announced with neither a name nor a picture. It now carries the themed `nebula` icon and the built-in picture.

## 0.5.2 — 2026-11-25

### Changed

- **Files open in tabs of their own** in the main area (explorer, quick open, `nebula FILE`, the file manager): `.neb` and Markdown as a view instead of a modal, other files in the editor, never splitting a terminal. *Edit* on a view and *preview* on an editor open the other one in its own tab too, still following the text as you type. A file already open is focused. New `nebula ctl file.open`.

### Fixed

- **Ctrl+W on the only open file closed everything**: closing the last tab of a space that holds only files now leaves a shell in its place.

## 0.5.1 — 2026-11-25

### Changed

- **The explorer is on the right and closed until opened**, with `Ctrl+E` to open and close it (it moves the keyboard into the tree, and back to the pane when closed).

### Added

- **`Ctrl+W` closes the file** in an editor pane (asking when it has unsaved changes); in terminals it stays the shell's.

### Fixed

- **Kill all & quit, Discard and the tray's Quit did not quit** (0.5.0): Qt asks every window before quitting, and the window turned the request down to stay in the tray. The host was stopped while the window stayed open with dead terminals. Only the window's close button goes to the tray now.
- **nebula aborted on every quit once a view had been shown** (a core dump, and a crash notification on desktops that show them): the view checker's engine was torn down after the application.
- **Terminals stopped working when the pty host went away** (it crashed, was killed, or an old one shut down under a newer window): every pane was closed or left dead, and could save an empty session. The panes now stay; a new host starts and each pane gets its program back, as after a reboot.
- **The pty host crashed on every shutdown with a window attached** (its socket handlers ran on members already destroyed).

## 0.5.0 — 2026-11-25

### Added

- **Explorer**: the project's files as a tree next to the panes (`Ctrl+Shift+F`): open, create, rename, trash; git-ignored files dimmed; follows the disk. A click opens files in the editor (reusing it, as an IDE does), `.neb` and Markdown as views.
- **System tray**: closing the window keeps nebula in the tray; the icon or starting `nebula` again brings it back (`nebula ctl window.show`). Settings > General > *Keep running in the tray*.

### Fixed

- **The armed Kill all & quit button covered the sidebar footer icons.**

## 0.4.0 — 2026-11-25

### Added

- **Editor**: a native editor pane for code and text (no web engine). Syntax colours for about twenty languages, undo by word, find and replace with regular expressions, go to line, comment toggling, line moves, auto-indent and bracket closing, mouse selection. Unsaved text survives closing, reboots and Kill all & quit. Open files with `nebula FILE`, `Ctrl+Shift+P` (quick open) or `nebula ctl editor.open`; `.neb` views get an *edit* button and Markdown editors a live *preview*.
- **Sessions come back whole**: after a reboot or Kill all & quit each pane starts its program again. Agents reopen the exact conversation they were in, with their own flags (`claude --resume <id>`, `opencode --session <id>`, `codex resume <id>`; Claude Code's id comes from its hooks with no reinstall); editors, monitors, file managers and other interactive programs restart; anything else is typed at the prompt and waits for Enter. Settings > Session > *Restore programs* chooses how; *Discard session* starts empty next time.
- **Keybindings editor**: Settings > Keybindings can be searched, and shortcuts recorded (press the keys), removed and reset per action or all at once, with conflicts named; changes go to `keys.conf` as the smallest set of overrides, comments kept. Also `nebula ctl keys.list|keys.add|keys.remove|keys.reset`.
- **`.neb` documents**: `nebula FILE.neb` (also `.md`) opens a view document in the running instance, or starts nebula with it. Linux packages and `install.sh` register the `application/x-nebula-document` type and a `MimeType` / `%F` desktop entry; `install.ps1` associates `.neb` on Windows.

### Changed

- **Kill all & quit keeps the session** (it used to save an empty one); the new *Discard session* forgets it.

### Fixed

- **Install MCP for opencode** refused an `opencode.json` with a trailing comma ("is not plain JSON"). opencode and Gemini configs are read as JSONC; a file with comments is left alone with a message saying why, and `opencode.jsonc` is used when it is the one that exists.
- **"Increase font size" showed an empty key cap**: actions with several shortcuts are drawn one shortcut at a time.
- **A settings change made just before quitting was lost** (the save timer never fired).
- **Views crashed nebula or went blank**: QML freed the shared web profile once the garbage collector ran, so a view could lose its content, and the next view pane to appear (docking or popping out a view, opening another) crashed on the dangling pointer. The profile now has C++ ownership.

## 0.3.0 — 2026-10-14

### Added

- **Windows 10 1809+ and Windows 11 (x64)**: native builds with ConPTY-backed terminals, portable `nebula-windows-x86_64.zip`, and `install.ps1` (user install, no admin).
- **Windows CI**: end-to-end tests and install-doc screenshot on a real desktop session.
- **Windows integration**: settings under `%APPDATA%\nebula`, secrets in the Credential Manager, automation via the `\\.\pipe\nebula-<user>` named pipe, and Windows toast notifications.

### Changed

- Terminal I/O on Windows goes through a shared `Pty` abstraction (ConPTY on Windows, POSIX PTY on Linux).
