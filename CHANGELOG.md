# Changelog

All notable changes to nebula are documented here. Release tags match `project(nebula VERSION …)` in `CMakeLists.txt`.

## Unreleased

### Added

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
