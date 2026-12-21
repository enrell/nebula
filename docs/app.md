# The desktop app

`app/` is nebula's new window: a desktop app (Tauri 2) for running an investigation with several
[opencode](https://opencode.ai) agents. opencode does the agents' work. nebula starts or attaches to one opencode
server and adds the parts it lacks: what each agent is doing, the case's source of truth, the requests, the tests,
playbooks, and a review of what changed. The forensic layer (`nebula-fx`, [forensics.md](forensics.md)) is still the
C++ engine. `nebula mcp`, `nebula fx ...` and the other forensic subcommands run it from the app's binary.

## Screens

| Screen | What it is for |
|---|---|
| **Agents** (`Ctrl+1`) | Up to eight agents at once. `Ctrl+N` opens one at once, with every skill at hand: its first message is its task and becomes its goal, and its model names it. `Ctrl+Shift+N` opens one with a name, goal, model and skills to load up front. The sidebar shows what each one is doing in a few lines, written by its own model after each step, with its state: *Working*, *Needs you* (a permission), *Asked you* (its answer ended on a question), *Done*, *Stopped*, *Error*. The session streams reasoning, tool calls and text. The composer always shows who the message goes to. |
| **Live working** (right panel) | What the agent is trying, written by the agent itself (`nebula_live`) as it works: *trying*, *ok*, *failed*, *blocked*, *note*. Attempts still running when its turn ends show as *left open*. |
| **Playbooks** (right panel) | Procedures you start with one click, step by step: *New investigation*, *Load test*, *Review*, *Deploy*. A playbook that changes production asks first. The agent marks each step done; you can mark one done or blocked yourself. |
| **Case** (`Ctrl+2`) | The case's source of truth, written by the agents (`nebula_catalog_put`) and editable by you: credentials and session cookies, tokens (JWTs decoded, with their expiry), protections (anti-tamper, pinning, signing), cryptography, routes, hypotheses and measurements. Secrets are masked until you reveal them. Changes since you last looked are marked. |
| **Requests** (`Ctrl+3`) | Every request the agents recorded, in order, with status, latency and where it came from. Filter to the ones not yet analyzed or to the errors. A request opens to its headers and body, and **Compare** puts it beside the same route from another source, with the headers only one side sends marked. |
| **Tests** (`Ctrl+4`) | Hypotheses (open, confirmed, rejected: you decide) and the measurements, drawn as charts. |
| **Review** (`Ctrl+5`) | What each agent changed in the folder, file by file. `J`/`K` move between files, `R` marks one reviewed, and **Ask** sends a question about a hunk to the agent that wrote it. |

Other keys: `Ctrl+K` opens the command palette, `Ctrl+N` a new agent (`Ctrl+Shift+N` with options), `Alt+1`…`Alt+8` jumps to an agent, `Ctrl+J`
to the next agent waiting for you, `Ctrl+.` interrupts the current one, `Y`/`N` answers its permission.

When an agent starts waiting for you and the window is not in front, nebula sends a system notification ("C wants to
run git push"), flashes its taskbar entry and puts the count in the window title ("(2) nebula — lume"). An agent whose
turn ended with attempts still open shows *Paused · N open*, not *Done*. Letters are never reused in a workspace, so
the Case and the requests always point to the agent that wrote them; archiving an agent can be undone from its toast.

## Sharing between agents

- **Attach context**: the composer takes another agent's goal, summary, recent attempts and last answer, or the
  whole Case, and sends them with your message.
- **Send to**: under each answer, the other agents' letters add that answer (or the part you selected) to their
  draft as a quote. Asking about a request or a hunk does the same: it goes to the agent's draft, you stay where you
  are, and the toast opens the agent.
- **Load skill**: loads one of opencode's skills into the agent from the composer.
- Agents read each other through the `nebula_agents` tool and the Case through `nebula_catalog`.

## Settings and files

- Settings: `~/.config/nebula/app.json`, `%APPDATA%\nebula\app.json` on Windows (`NEBULA_CONFIG_DIR` overrides).
  `opencode` is looked up on PATH, then where its installers put it: the OpenCode desktop app's `opencode-cli.exe` on
  Windows, `~/.opencode/bin` and `~/.bun/bin`. Holds which opencode to start (or a server
  to attach to), the default model, the theme, and whether nebula asks each agent's model for its summary (one small
  extra request after a step, at most every 50 seconds per agent).
- A workspace's state: `<folder>/.nebula/app/state.json` (agents, live entries, playbook runs, what was reviewed) and
  `<folder>/.nebula/app/catalog.json` (the Case).
- Playbooks: built in, then `~/.config/nebula/playbooks/*.md` and `<folder>/.nebula/playbooks/*.md`. A playbook is
  Markdown with a front matter (`name`, `description`, `danger: true` for those that change production) and one
  numbered step per line.

## A workspace on another machine

The desktop app can open a workspace on a Linux machine you reach over SSH: on the welcome screen, **On another
machine, over SSH** takes a host from your SSH config (or `user@host`). nebula then runs there, with opencode, the
agents, the Case and the workspace's files, and this window is its screen. Its folders are browsed from the window:
type to filter, `Enter` goes in, `Backspace` goes up, a path typed in the filter (`~/cases`) goes there, `+` makes a
folder, and folders that already are workspaces are marked and open with one click. The title bar names the host; the command
palette has **Disconnect** and the hosts you used before.

- The other machine needs `nebula-core` on its PATH or in `~/.local/bin` (`just app-remote-install HOST`) and
  opencode. Its nebula settings and opencode are its own.
- nebula uses the system's `ssh` with your keys and no password prompt (`BatchMode`). It starts
  `nebula-core serve --lifeline` there and forwards a local port to it, so nothing listens beyond `127.0.0.1` on
  either machine.
- When the window closes, the connection drops or you disconnect, nebula-core there reads the end of its input and
  ends, closing its opencode. A dropped connection shows a toast with **Reconnect**.

## Security

The core listens on `127.0.0.1` only, on a random port, behind a random token: the agents' MCP endpoint is
`/mcp/<token>`. Opencode's own server is started with a random password. In the desktop app, the UI talks to the
core through Tauri's IPC, not the network. `nebula-core serve` (development and tests) also serves the UI and a
WebSocket bridge on the same port and token.

## Development

```bash
just app-dev ~/cases/lume
```

```bash
just app-test
```

- `just app-dev [FOLDER]`: the UI in a browser against a core with throw-away settings, using `opencode` from PATH.
- `just app-window`: the desktop window with the UI reloading from Vite. Needs WebKitGTK 4.1 on Linux.
- `just app-build`: release build and bundles in `app/target/release/bundle`.
- `just app-windows [IMAGE]`: the Windows `nebula.exe` cross-compiled in a container with `cargo-xwin`.
- `just app-test`: core unit tests, UI unit tests, type check, and the whole UI end to end against a fake opencode
  (`app/tests/fake-opencode.ts`) in Chrome.
- `just app-model-test OPENCODE MODEL`: the harness against a real opencode and model, in a throw-away home. Spends
  the model's tokens, so it is never run by CI.
- `just app-bench`: the core's own speed.
- `just app-desktop-test`: the built Linux app on WebKitGTK, driven through WebKitWebDriver on a headless sway (needs
  sway and webkit2gtk-4.1).
- `app/tests/desktop/desktop.spec.ts`: the same flow in the built Windows app, through its webview's debugging port
  (`WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9333` on Windows; `NEBULA_WINDOW_OFFSCREEN=1` keeps
  the window off the screen).

### Measured

On a Ryzen desktop (release build):

- **Core speed** (`just app-bench`):
  - reducing opencode's events into timelines: about 1.5 million events a second;
  - putting an entry in the Case: 4.5 µs;
  - saving 2,500 Case entries: 0.7 ms; loading them: 2 ms.
- **Real model** (`just app-model-test`): opencode 2.5.1 with `opencode/deepseek-v4.1-flash-free`, in WSL, over two
  runs (the free model's latency varies):
  - opencode's server ready: 0.24 s;
  - one agent calling two nebula tools and answering: 3.8 to 11.5 s, 3 steps; its first output after 1.7 s;
  - its summary: 1.0 to 2.4 s;
  - three agents prompted at once: each wrote its first output after about 0.6 s, and all had answered within 1.1 s.
