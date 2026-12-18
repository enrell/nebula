# Agents

Launching, profiles, exact status and the MCP server. Back to the [README](../README.md).

## Profiles

A named API key (Anthropic, OpenAI, OpenRouter, Gemini or any OpenAI-compatible endpoint, set up under Settings > Providers), injected as env vars (`ANTHROPIC_API_KEY`, ...) into the panes that use it. Keys live in the system keyring via Secret Service (`secret-tool`; falls back to a 0600 file), never in `settings.json`/`session.json`. Set a default profile, a per-space profile (right-click a space), or pick one per launch. `nebula ctl profile.list|set|remove|default|test`.

## Launcher

Open it with `Ctrl+Shift+L` or the `+` next to *agents*, then pick claude/codex/opencode/gemini/devin/aider/shell (add your own in `~/.config/nebula/agents.conf`, one `name = command` per line), profile, model, directory, where to open it (split/tab/space), optionally a fresh **git worktree + branch** so parallel agents don't collide, and an initial prompt. `nebula ctl agent.launch agent=claude prompt="fix the flaky test" worktree=true branch=fix/flaky`. `Ctrl+Shift+M` broadcasts one prompt to several agents.

opencode 2 takes its model and agent only when a session is created, not on its command line. When you give either, the pane first runs `nebula opencode-start`, which creates the session with them, then opens opencode on it. The model is `provider/model[#variant]` (`anthropic/claude-sonnet-4-5`); the agent is an opencode agent (`build`, `plan`, or one of your own), given as `harness_agent` to `agent.launch`. nebula picks the session id itself (`ses_...`) unless you pass `session=`, so it knows from the start which session the pane runs. See [automation](automation.md).

## Status

Every agent shows its state as a mark in the sidebar, on its pane title and in the status bar. Each mark is told apart by its shape and its motion, not only its color:

<p><img src="media/status.gif" alt="the sidebar's agents list: a working agent with spinning dots and a running clock, a blocked one with a pulsing ring, and two done ones with a check" width="500"></p>

| Mark | State | Meaning |
|---|---|---|
| spinning dots (yellow) | working | busy, with how long it has been working: `working 2m 13s` |
| dot with a pulsing ring (red) | blocked | waiting for you, with how long it has waited |
| check (green) | done | finished while you were elsewhere |
| hollow ring | idle | waiting for a prompt |

Only working and blocked move, so anything that moves is either busy or needs you. If a working clock climbs far past what the task should take, look at that agent.

## Hooks and state

Exact `working / blocked / done` state instead of screen heuristics (Settings > Agent integrations). Claude Code (`~/.claude/settings.json`), Devin (`~/.config/devin/config.json`; `%APPDATA%\devin\config.json` on Windows) and codex (`notify`, turn completion only) get hooks. Your files are merged, never overwritten, and backed up as `*.nebula-bak`; Remove restores them. Hooks run `nebula ctl pane.report_state` and are silent no-ops outside nebula. On Windows, where there is no `sh` to wrap the command in, they run `nebula.exe ctl --hook pane.report_state ...`, which is silent, always succeeds, and does nothing outside a nebula pane.

opencode 2 needs no plugin for its state (the plugin a forensic case writes is about the case's tools, see below): its TUI reports its own state on its output (OSC 7501), working, blocked on a permission or a question, and idle at the end of a turn, with the session each report is about. nebula reads it in every pane, so the state is exact without any setup, and the session it names becomes the pane's (restore reopens it; `pane.find` finds the pane by it). The plugin an older nebula installed for opencode 1 (`~/.config/opencode/plugins/nebula.js`) is removed at startup, and only when the file starts with nebula's own marker: a file of yours at that path is left alone.

nebula writes these config files whole or not at all: the new text goes to a temporary file that replaces the old one, so a full disk or a crash leaves the file as it was, and a file that is a link (dotfiles) is written through the link with its permissions kept. A file nebula cannot read is never overwritten ("nothing was changed"), and a JSON file with comments (opencode and gemini accept them) is not rewritten, since rewriting would lose them: the error asks you to add the entry by hand.

## MCP server

`nebula mcp` (stdio). Install it for claude/opencode/codex/gemini/devin from Settings > Agent integrations, or add it yourself (for example `claude mcp add --scope user nebula -- /path/to/nebula mcp` or `devin mcp add --scope user nebula -- /path/to/nebula mcp`). For opencode 2 the entry goes under `mcp.servers.nebula` in `~/.config/opencode/opencode.json` (`{"type": "local", "command": ["/path/to/nebula", "mcp"], "disabled": false}`); the `mcp.nebula` entry an older nebula wrote for opencode 1 is moved there, and an `mcp.nebula` entry that nebula did not write is left alone and the install refused, since it would be a second server under the same name. Tools: `whoami`, `list_panes`, `list_agents`, `list_spaces`, `list_profiles` (never secrets), `read_pane`, `send_text`, `send_keys`, `launch_agent`, `wait_for_state`, `broadcast`, `close_pane`, `create_space`, `view_show`, `view_components`, `view_get`, `view_export`, `view_snapshot` (see [views](views.md)). This lets one agent delegate to and supervise others. It is real terminal control: only install it in agents you trust.

The same server carries every forensic method as a tool (`case_create`, `evidence_add`, `apk_manifest`, `frida_run`, `derived_begin`, `report_build`, ...; see [investigations](forensics.md)), and its instructions tell the agent how a case works. Tools that reach a target say so in their description and are refused without a current authorization; a refused call returns an error that says why, and the case's custody log records it with the outcome `refused`. Inside a case folder, agents need no setup: `case.create` writes `.mcp.json` (Claude Code), `.gemini/settings.json`, opencode's `opencode.jsonc` and `.opencode/`, and `AGENTS.md` (with `CLAUDE.md` and `GEMINI.md` pointing at it), so an agent started there has the tools, the case card and the method.

In a case folder opencode does not use the MCP server: the case's `opencode.jsonc` turns nebula's global server off, and the case plugin (`.opencode/plugins/nebula.js`) gives each agent `forensic/<role>` exactly its role's forensic tools as native tools (`nebula_task_list`, `nebula_web_acquire`, ...), with the caller's session, agent and tool call taken from opencode. The workspace tools (`list_panes`, `send_text`, ...) are not offered in a case, your own MCP servers and opencode plugins are kept out by the case's policies, and no agent has Code Mode. A live step or a scope or authorization change waits for your approval, and your answer is recorded in the case. Instruction files in folders above the case (an `AGENTS.md` or `CLAUDE.md` in your home folder) are kept out of opencode's prompt there. See [opencode in a case](forensics.md#opencode-in-a-case).

`team.launch` starts an agent in a role, which is how the custody log and the review gate know who did what: opencode (the default) as the agent `forensic/<role>` on a session nebula names, the other agents with `NEBULA_ROLE`. An agent in a nebula pane without a role is recorded as `agent:pane-<N>`, never as `examiner`, the name for you at the window; one whose harness names itself (`NEBULA_HARNESS`), outside a pane and without a role, as `agent:<harness>[/<agent>]`. Roles are compared trimmed and in lowercase, and the caller's pane and harness session are recorded with every step. Findings are reviewed by the reviewer or the examiner, never by their author or editors, nor from their panes or harness sessions, nor from a session one of those started.

When opencode calls the MCP server for one of several sessions, it names the session in the call (`_meta`), and nebula takes the caller from that: the pane that runs the session (`agent:pane-<N>`), or `agent:opencode` when no pane runs it. Such a call never inherits the role, case or approval of the environment the server was started in. See [automation](automation.md).

## Summaries

Optional and off by default, because it sends terminal output to your provider: a one-line "what it did" when an unfocused agent finishes, shown in the sidebar and the desktop notification. Toggle under Settings > Agents & AI. `nebula ctl llm.ask prompt="..."` is a plain one-shot chat request against a profile.

## Agent state

Agent = foreground process (claude, opencode, codex, gemini, devin, aider, ...). State is classified from the bottom of the screen with per-agent patterns (permission prompts -> `blocked`, "esc to interrupt" and title spinners -> `working`; for opencode 2.5, "esc interrupt", its "Permission required" prompt and its question footer), plus output activity for unfocused panes, with debounce so spinners don't flicker. A hook or opencode's own report overrides the patterns. `done` = finished while you were elsewhere; cleared when you focus it. Notifications via `notify-send`.
