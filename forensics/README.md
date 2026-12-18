# The case kit

What nebula compiles in (Qt resources under `:/nebula/forensics/`) and writes into every new case, so the agents
working on it know the method and the tools:

| Path | What |
|---|---|
| `AGENTS.case.md` | the case's `AGENTS.md`: rules, method, tools, roles (`{{...}}` fields are filled in per case) |
| `methodology.md` | the investigation method and the standards it follows |
| `roles/*.md` | one brief per role of the team (lead, analysts, reviewer, reporter); its `tools:` line lists the methods the role is given |
| `playbooks/*.md` | step-by-step procedures per kind of examination |
| `frida/*.js` | observation scripts for `frida_run` |
| `mitm/nebula_capture.py` | the mitmproxy addon `proxy_start` loads to record flows into the case |
| `opencode/nebula.js` | the case plugin for opencode 2, written to `.opencode/plugins/nebula.js` with the nebula-fx command baked in |
| `opencode/agent.md` | the opencode preamble of each role's agent (`.opencode/agents/forensic/<role>.md`), before the role's brief |
| `opencode/commands/*.md` | the case's opencode commands (`/case/status`, `/case/plan`, `/case/review`, `/case/report`, `/case/verify`) |

For opencode (the default agent of `team_launch`) the kit also writes, from these files: `opencode.jsonc` (the
default agent `forensic/lead`, the permissions that keep evidence and the case's state out of the edit tools, live
steps behind an approval, and nebula's global MCP server turned off in the case), one agent per role whose
permissions offer exactly the methods of its `tools:` line, one skill per playbook (`playbook-<name>`) and
`.nebula/opencode/methods.json` (the method list, should nebula-fx not answer). The plugin registers each method as
a native tool named `nebula_<method with _>` (`nebula_task_update`), takes the caller's identity from opencode
(session, agent `forensic/<role>`, message, tool call), records the agent's own shell commands, fetches, edits,
subagents and the examiner's answers to approvals in custody, blocks nebula-fx and tools aimed at the target from the
shell, and puts the live case context (`team_context`) into every session's system prompt.

Edit them here, not in a case: a case keeps the copy it was created with, so its record stays as it was.

Agents copy the calls in these files as they are, so every call is written one way: in backticks, the MCP tool
name, then `key=value` arguments with the parameter names of the tool's schema, as in
`task_update id=T-004 status=claimed` (opencode's `nebula_task_update` is the same tool: the checker reads both
names). A value is a word, `"double quoted"`, `'single quoted'`, a JSON list or
object (`steps=["...", "..."]`), or a `<placeholder>`; prose stays outside the backticks. A call with arguments
names every required parameter; a bare name (`case_verify`) only refers to the tool. The command line form is
`{{cli}} task.list role=web` in `AGENTS.case.md`. `tests/test_fx_team.cpp` checks every name and call against
the tools agents are given (`nebula fx help task.update` shows a method's parameters) and fails on a name that is
not a tool, a parameter the tool does not have, a value of the wrong type or a missing required parameter. It also
fails when a method is missing from the tools table of `AGENTS.case.md`, so a new method goes into that table and a
renamed parameter into every file that calls it, and when a role's `tools:` line names no method or gives a reviewer,
reporter or lead a live step. `tests/opencode/plugin.test.mjs` tests the plugin against a fake nebula-fx and
`tests/e2e_opencode.sh` runs the whole kit in the real opencode 2 with a fake model. `tests/test_fx_dispatch.cpp` checks that every file here is
compiled in byte for byte. The build compiles this folder once (the `nebula_fxkit` CMake target) and links it into
every program and test that needs it.
