<h1 align="center">nebula</h1>

<p align="center">
  <b>A team of AI agents that investigates web and mobile apps the way a forensic lab does.</b><br>
  A native workspace for Claude Code, Codex, opencode, Gemini, Devin and any other CLI agent, on Linux and Windows.
</p>

<p align="center">
  <a href="https://github.com/enrell/nebula/actions/workflows/ci.yml"><img alt="ci" src="https://github.com/enrell/nebula/actions/workflows/ci.yml/badge.svg"></a>
  <a href="https://github.com/enrell/nebula/releases/latest"><img alt="release" src="https://img.shields.io/github/v/release/enrell/nebula"></a>
  <a href="LICENSE"><img alt="license: MIT" src="https://img.shields.io/badge/license-MIT-blue"></a>
</p>

<p align="center">
  <img src="docs/media/hero.gif" alt="an agent finishes a sweep and shows its results as a view: stats, a rotating WebGL loss surface and a chart" width="900">
</p>

<p align="center">
  <a href="#install">Install</a> · <a href="docs/forensics.md">Investigations</a> · <a href="docs/usage.md">Guide</a> · <a href="docs/views.md">Views</a> · <a href="docs/agents.md">Agents</a> · <a href="docs/automation.md">Automation</a>
</p>

## An investigation, run by a team

Open a case with who authorized it and what is in scope, and a lead agent plans the work and launches the team: web, mobile static, mobile dynamic, network and native analysts, a reviewer and a reporter, each in its own pane with its own brief. By default they are opencode agents, each given exactly its role's tools, and every live step waits for your approval. They map a web app's routes from captured traffic, its JavaScript bundles and source maps; take APKs apart (manifest, components, deep links, network security config, frameworks, native libraries); run the app on an Android emulator on QEMU behind a recording proxy; observe it with Frida; and debug native code with gdb on QEMU's gdbstub or lldb on the device. [How it works →](docs/forensics.md)

## Evidence you can defend

Everything examined is evidence: copied, hashed as it is read and again on the copy, stored read-only. Every change to the case and every tool run, by every agent, goes into a hash-chained custody log with the tool, its version and the command, who asked and through which agent session, credentials masked. Tool output is kept apart from the originals, with a manifest. A finding is a draft until the reviewer (or you, as the examiner) reproduces it and tries to refute it, never from the pane or session that wrote it; if the finding or its evidence changes afterwards, the review goes stale. Active steps are refused outside the recorded scope, before the authorization starts and after it expires, and each refusal is recorded. `case.verify` checks the evidence, the artifacts and the case files against the log, and a custody head kept outside the case shows whether the log was cut back or rewritten. The method follows ISO/IEC 27037, 27041, 27042 and 27043, NIST SP 800-86 and 800-101, OWASP WSTG and OWASP MASTG/MASVS, and the report says which findings were verified, by whom, with which evidence hashes, and whether the case still verifies.

## Ask once, and nebula runs the agents

Run any CLI agent in spaces, tabs and splits. nebula knows which agent is **working**, **blocked** on a prompt or **done**, and `Ctrl+Shift+A` takes you to the one that needs you. The case panel (`Ctrl+Shift+I`) shows the board, the findings and their reviews, the evidence and the custody log as the agents work. opencode 2 reports its own state and session, so it needs no plugin, and its panes come back on the exact session. It works with your Claude Code or ChatGPT subscription, so no API key is needed.

## Results you can see, not scroll

<p align="center"><img src="docs/media/views-live.gif" alt="dragging a slider re-samples a vector field live, then a protein is rotated with the mouse" width="900"></p>

Agents answer with **views**: 26 components, from tables and charts to 3D WebGL plots, formulas with sliders, molecules and proteins, genomes, maps, Mermaid diagrams, citations and provenance. Every document is checked before it is drawn, and the agent is told exactly what to fix. It can take a snapshot of what you see, and you can export any view to HTML or PDF. [See them all →](docs/views.md)

## Close it, crash it: it keeps running

<p align="center"><img src="docs/media/persist.gif" alt="nebula is killed with kill -9 while a training loop and an agent run; the next launch shows both still running" width="900"></p>

A small background host owns your shells, not the window. Kill the window and your agents keep working; the next launch reattaches every pane, mid-output. After a reboot the layout comes back, and each agent's resume command is typed for you.

## Why nebula

- **Native and light**: C++ and Qt Quick with a real terminal (libvterm; ConPTY on Windows). It follows your Omarchy theme and font live.
- **Keyboard first**: almost every shortcut is `Ctrl+Shift+…`, which shells and TUIs leave alone, and you can rebind them all.
- **Made to be driven**: an MCP server gives agents the workspace and every forensic method; `nebula ctl` and `nebula fx` do the same from any script, and `nebula-fx methods` / `nebula-fx call` give a harness every method's schema and a JSON interface.
- **Uses the tools you trust**: adb, apktool, jadx, the Android Emulator and QEMU, Frida, mitmproxy, gdb, lldb, rizin, Ghidra, YARA. `nebula fx toolkit.doctor` says what is missing and how to get it; nothing is installed for you.
- **Private by design**: views run offline in a sandbox, the window's interface loads nothing from the network, API keys live in your keyring (the Credential Manager on Windows), and summaries are opt-in. Secrets found in evidence are masked in the custody log, in results and in reports; the evidence and the tools' raw output in the case folder keep them.

## Install

| Distro | |
|---|---|
| Arch / Omarchy | `sudo pacman -U https://github.com/enrell/nebula/releases/latest/download/nebula-<ver>-1-x86_64.pkg.tar.zst` |
| Debian 13, Ubuntu 25.04+ | `sudo apt install ./nebula_<ver>_amd64.deb` (from the [release](https://github.com/enrell/nebula/releases/latest)) |
| Fedora 41+ | `sudo dnf install <url of nebula-<ver>-1.x86_64.rpm>` |
| Anything else (Linux) | `curl -fsSL https://raw.githubusercontent.com/enrell/nebula/main/install.sh \| sh` |
| Windows 10 1809+, 11 | `irm https://raw.githubusercontent.com/enrell/nebula/main/install.ps1 \| iex` (in PowerShell) |

Portable builds, arm64 and building from source are covered in [docs/install.md](docs/install.md).

## Quick start

1. Run `nebula`. A short setup wizard finds your agents and offers to install the status hooks.
2. `Ctrl+Shift+I` opens the case panel: start a case with its authorization and scope, then launch the lead from the team buttons (or `nebula fx case.create ...` and `nebula fx team.assemble` in a terminal).
3. `Ctrl+Shift+L` launches any other agent, and `Ctrl+Shift+?` shows every key.
4. Close the window whenever you like: everything is still there next time.

## Documentation

| Guide | Covers |
|---|---|
| [Investigations](docs/forensics.md) | cases, evidence, custody, the team, every forensic method |
| [Using nebula](docs/usage.md) | keys, mouse, sessions, settings, files |
| [Agents](docs/agents.md) | launcher, profiles, state hooks, opencode, MCP server |
| [Views](docs/views.md) | every component, the checker, export and snapshots |
| [Automation](docs/automation.md) | the socket API, `nebula ctl` and the harness variables |
| [Contributing](CONTRIBUTING.md) | building, testing, what a good pull request looks like |
| [Security](SECURITY.md) | the security model and private reporting |

Inspired by [herdr](https://github.com/ogulcancelik/herdr). [MIT](LICENSE) licensed.
