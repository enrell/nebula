<h1 align="center"><img src="docs/media/logo.png" alt="nebula" width="600"></h1>

<p align="center">
  <b>A desktop workspace where a team of AI agents investigates web and mobile apps.</b><br>
  Agents on <a href="https://opencode.ai">opencode</a>, Claude Code and Google Antigravity side by side, on Linux and Windows.
</p>

<p align="center">
  <a href="https://github.com/enrell/nebula/actions/workflows/ci.yml"><img alt="ci" src="https://github.com/enrell/nebula/actions/workflows/ci.yml/badge.svg"></a>
  <a href="LICENSE"><img alt="license: MIT" src="https://img.shields.io/badge/license-MIT-blue"></a>
</p>

## Agents, side by side

Open a folder, press `Ctrl+N` and write the task. An agent runs on opencode, or on your own Claude Code or Antigravity, and several folders stay open at once. Each agent shows whether it is working, needs a permission or asked you something. Resume any opencode session as an agent, move one to another folder with its conversation, follow its subagents, and see or stop what it left running in the background. Files, a terminal, a side chat, pull requests and a browser open beside the conversation. The window can run on Windows while the agents work on a Linux machine over SSH. [The app →](docs/app.md)

## Evidence you can defend

`nebula-fx`, the forensic engine, keeps a case: who authorized it, what is in scope, the evidence (copied, hashed, read-only), the findings and their reviews, and a hash-chained custody log of every step. Agents use it through MCP, and you from a terminal. It drives adb, apktool, jadx, the Android Emulator and QEMU, Frida, mitmproxy, gdb, lldb, rizin, Ghidra and YARA, and refuses active steps outside the recorded scope. [Investigations →](docs/forensics.md)

## Build

There is no packaged release of the app yet: releases up to 0.6.0 are the earlier Qt window, which this app replaces.

    just app-build                      # the app and its bundles: app/target/release/bundle (Rust, bun, WebKitGTK 4.1)
    just app-windows                    # the Windows app, cross-compiled in a container
    just fx-build                       # nebula-fx: build-core/nebula-fx (CMake, Qt >= 6.5)
    just app-remote-install <host>      # nebula-core on a machine you reach over SSH

Put `nebula-fx` beside the app's program or on `PATH`, and `nebula fx ...` and `nebula mcp` run it.

## Documentation

| Guide | Covers |
|---|---|
| [The app](docs/app.md) | the window, agents, tools, settings, remote machines |
| [Investigations](docs/forensics.md) | cases, evidence, custody, the team, every forensic method |
| [Contributing](CONTRIBUTING.md) | building, testing, what a good pull request looks like |
| [Security](SECURITY.md) | the security model and private reporting |

[MIT](LICENSE) licensed.
