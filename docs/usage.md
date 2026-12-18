# Using nebula

Everyday use: keys, mouse, sessions, settings and files. Back to the [README](../README.md).

![nebula: Claude Code and another agent side by side, with live status in the sidebar](screenshots/main.png)

![settings](screenshots/settings.png)

## Getting started

1. Run `nebula`. On first launch a short **setup wizard** picks your font size, detects the agent CLIs on your machine, optionally saves an API key, and offers to install the state hooks (opencode 2 needs none: it reports its state itself). Reopen it any time from Settings > *Setup wizard*.
2. Press `Ctrl+Shift+L` to launch an agent (claude, codex, opencode, devin, ...), optionally in its own git worktree. Its status shows up in the sidebar and the status bar; `Ctrl+Shift+A` jumps to whichever agent needs you.
3. Close the window whenever you like: shells and agents keep running and are reattached next time.

## Keybindings

No prefix key; `Ctrl+Shift+?` shows them in the app.

| Keys | Action |
|---|---|
| `Ctrl+Shift+D` / `Ctrl+Shift+E` | split right / down |
| `Ctrl+Shift+W` / `Ctrl+Shift+Z` | close / zoom pane |
| `Ctrl+Shift+Arrows` | focus pane |
| `Ctrl+Shift+T`, `Ctrl+Tab`, `Ctrl+Shift+Tab`, `Ctrl+PgUp/PgDn`, `Alt+1-9` | new tab, next/prev, jump |
| `Ctrl+Shift+N` / `Ctrl+Shift+Q` / `Ctrl+Shift+R` | new / close / rename space |
| `Ctrl+Shift+PgUp/PgDn`, `Ctrl+Alt+1-9` | prev/next space, jump |
| `Ctrl+Shift+A` | jump to the agent that is blocked / done |
| `Ctrl+Shift+L` / `Ctrl+Shift+M` | launch an agent / broadcast a prompt |
| `Ctrl+Shift+O` | show / hide agent views (the modal) |
| `Ctrl+Shift+B` / `Ctrl+,` | toggle sidebar / settings |
| `Ctrl+Shift+I` / `Ctrl+E` / `Ctrl+Shift+P` | case panel / explorer / quick open |
| `Ctrl++` `Ctrl+-` `Ctrl+0` / `Ctrl+wheel` | font size |
| `Ctrl+Shift+C/V`, `Shift+PgUp/PgDn` | copy/paste, scrollback |

All `Ctrl+Shift+…` combos are unused by terminal programs, so nothing is stolen from your shell/TUIs; `Ctrl+E` is the exception (see [Explorer](#explorer)). Override in `~/.config/nebula/keys.conf`:

    Ctrl+Shift+D = split-right
    Alt+Left = focus-left
    Ctrl+Shift+Q = none

Actions: split-right split-down close-pane zoom-pane focus-left/right/up/down new-tab close-tab next-tab prev-tab goto-tab:N new-space rename-space close-space next-space prev-space goto-space:N kill-session discard-session next-attention toggle-views toggle-sidebar toggle-explorer toggle-case quick-open open-settings setup-wizard launch-agent broadcast toggle-help font-larger font-smaller font-reset.

## Case panel

`Ctrl+Shift+I` opens and closes the case panel, left of the explorer: the investigation the current space works in (a case folder, or a folder inside one). It shows the authorization and scope, the evidence count and the review state, the team (for each role the pane and agent `team.launch` started, and for opencode the agent `forensic/<role>` and its session), buttons that launch an agent in each team role (opencode by default), and four lists, *Findings*, *Board*, *Evidence* and *Activity* (the custody log), updated as agents change the case. An update keeps your place in a list and what you are typing.

- **Review** drafts from there: *Verify*, *Refute* or *Needs work*, with notes on how you checked. Notes that verify a finding need at least 40 characters and name an evidence or derived id the finding cites (`E-0003`, `D-0005`); notes that refute it or ask for work need at least 20. The notes field shows the rule and a character count, and *Record review* turns on once the notes are long enough. Your review is recorded as `examiner` and refused for a finding you wrote or changed. A verified finding that changed after its review is marked *review stale*.
- **A closed case** says so at the top, and offers no launch or review buttons: its custody log takes nothing more until the lead or the examiner reopens it with `case.update status=open` and a reason. A check or a report run meanwhile, and every refused attempt, is recorded in the case's post-closure journal (`case.custody after_close=true`), which the panel lists at the top of *Activity*, its entries marked *after close*, above the custody log that ends at the closing entry.
- ***Verify***, ***Report*** and ***Dashboard*** run `case.verify`, `report.build` and `case.dashboard`.
- **Without the window**, opencode works the case from its folder too: a plain `opencode` there runs as `forensic/lead`, the case's default agent, with the `/case/status`, `/case/plan`, `/case/review`, `/case/report` and `/case/verify` commands, and `opencode run --agent forensic/<role> "..."` runs one role. See [opencode in a case](forensics.md#opencode-in-a-case).
- **A case that cannot be read** (a damaged `case.json`, a newer format) shows why and its folder, with *Read again* and *Open a terminal there*, and nothing that would suggest it is fine. A case deleted while shown is dropped.
- **Without a case** it offers to start one: title, authorization, scope and a folder, `~/cases/<date>-<title>` unless you give another.

Everything the panel shows that agents or targets wrote (titles, notes, file names) is plain text, never markup. Drag its left edge to resize it (240 to 900 px); a drag never leaves the panes less than 200 px. See [investigations](forensics.md).

## Explorer

`Ctrl+E` (or the files button in the sidebar footer) opens and closes the explorer on the right of the panes: the current space's project, its git work tree or its folder, as a tree. It starts closed; drag its left edge to resize it. Note that `Ctrl+E` is then no longer sent to the terminal, where shells and TUIs use it for "end of line"; Settings > Keybindings can move it. Folders open and close, files git ignores are dimmed, the file in the focused editor is marked, and the tree follows the disk (files made by agents, builds or the shell show up on their own).

A click opens a file and keeps the keyboard in the tree; `Enter` or a double click opens it and moves into it. Every file opens in the main area in a tab of its own (a file already open is focused): `.neb` and Markdown as views (with an *edit* button), anything else in the editor. Arrows move and open folders, `F2` renames, `Delete` moves to the trash (after a confirmation). The header and the right-click menu create files and folders (`src/new.rs` creates the folder too), rename, trash, copy a path or open a terminal in a folder; the eye shows hidden files.

## Editor

A native editor pane for code and text, drawn like the terminal (no web engine), next to your shells and agents.

- **Open**: the explorer (`Ctrl+E`), `nebula path/to/file`, `Ctrl+Shift+P` (quick open: type part of a path; a path that does not exist yet is created on save) or `nebula ctl file.open file=PATH`. Each file gets a tab of its own; `.neb` and Markdown open as views, with an *edit* button. Opening a file that is already open focuses it. `nebula ctl editor.open file=PATH [line=N] [where=right|down|tab]` places an editor next to a pane instead.
- **Closing**: `Ctrl+W` closes the file (asks when modified). Closing the last tab of a space that holds only files leaves a shell in its place, never closing the space or nebula.
- **Keys**: `Ctrl+W` closes the file (asks when modified), `Ctrl+S` save (`Ctrl+Shift+S` save as), `Ctrl+Z` / `Ctrl+Y` undo / redo (typing undoes word by word), `Ctrl+X/C/V` (with nothing selected: the whole line), `Ctrl+A`, `Ctrl+F` find, `Ctrl+H` replace, `F3` / `Shift+F3` next / previous, `Ctrl+G` go to line (`120` or `120:8`), `Ctrl+/` toggle comment, `Ctrl+D` duplicate line or selection, `Ctrl+L` select line, `Ctrl+Shift+K` delete line, `Alt+Up/Down` move lines, `Tab` / `Shift+Tab` indent / outdent, `Home` (first non-blank, again: column 0), `Ctrl+Left/Right` by word, `Ctrl+Backspace/Delete` delete a word. Enter keeps the indentation and adds a level after `{ [ (` (and `:` in Python and YAML); brackets and quotes close as you type them and typing the closer steps over it.
- **Mouse**: click, drag to select (scrolls at the edges), double-click a word, triple-click or click the line numbers for lines, `Shift+click` extends, middle-click pastes the primary selection, wheel scrolls (`Shift` sideways, `Ctrl` zooms the font), the scrollbar drags.
- **Find bar**: match count, case (`Aa`), whole word (`W`) and regular expressions (`.*`, replacement with `\1`); matches are marked in the text.
- **Colours** for C, C++, Rust, Python, JavaScript/TypeScript, QML, Go, Java/Kotlin/C#, shell, JSON, YAML, TOML, INI, Markdown and `.neb`, CMake, Make/just, Lua, SQL, CSS and HTML/XML, recomputed only from an edit down, so large files stay fast.
- **Files** are written atomically, keeping their permissions, symlinks, line endings (LF or CRLF), BOM and final newline; binary files and files over 64 MB are refused. A file changed on disk reloads by itself, or, with unsaved changes, asks whether to reload or keep yours.
- **Nothing is lost**: unsaved text is kept with the session, so closing the window, a reboot or Kill all & quit bring it back; closing a modified editor (or its tab or space) asks to save, discard or cancel.
- **`.neb` and Markdown**: the *edit* button of a view opens its file in an editor tab, and the *preview* button of an editor shows the document in a view tab; either way they stay separate tabs, and the view follows what you type, before you save.
- **Automation**: `editor.list`, `editor.get [pane=ID] [text=true]`, `editor.save`, and `pane.send_text` / `pane.send_keys` type into an editor; `pane.close` refuses unsaved changes without `force=true`.

## Tray

Closing the window keeps nebula running in the system tray (the StatusNotifierItem tray of Waybar, Quickshell, KDE, GNOME with the AppIndicator extension, or the Windows notification area): agents keep notifying, and the tray icon, or starting `nebula` again, brings the window back as it was. The tray menu also quits (shells keep running in the host) or kills everything. Settings > General > *Keep running in the tray* turns it off; without a tray, closing quits the window as before.

## Mouse

Click a pane to focus; drag dividers (double-click resets to 50%); drag the sidebar edge to resize it. Double-click selects a word, triple-click a line, drag selects (auto-copies), middle-click pastes, `Ctrl+click` opens a link, right-click opens a context menu (copy/paste/split/zoom/close/settings). Hover a pane for split/zoom/close buttons; tabs and spaces have hover close buttons; double-click a space to rename. The scrollbar appears while scrolled back and is draggable.

## Sessions

Panes are owned by a small background daemon (`nebula --host`, started automatically), not by the window. Close the window, crash the GUI or `kill -9` it: shells and their jobs keep running. Next launch reattaches every pane, replaying up to 2 MB of output per pane (including alt-screen/mouse modes) so scrollback and TUIs come back as you left them.

The layout (spaces, tabs, splits, ratios, names, focus, zoom) is saved continuously to `session.json` in the state dir, together with what each pane is running. If the host is gone too (a reboot, or `kill-session`), the layout is rebuilt with fresh shells in the same directories and each pane gets its program back, under a `[nebula] session restored` note:

- **Agents** reopen the exact conversation they were in, with the flags they were started with and without their initial prompt: `claude --dangerously-skip-permissions --resume <id>`, `devin --resume <id>`, `opencode --session <id>`, `codex resume <id>`. The id comes from the agent's hooks (install them in Settings > Integrations; Claude Code's need no reinstall, the others do) or from its own arguments; without one it falls back to `--continue` / `resume --last`.
- **opencode** panes reopen on the session nebula started them on, or the last one their TUI reported (it reports its state and session on its own output, so no hook is needed). The model and agent stay with the session, so `-m`/`--model`, `--agent`, `--port`, `--hostname`, the old session and `nebula opencode-start` are dropped; `--standalone`, `--auto`, `--print-logs`, `--server` and `--log-level` are kept.
- **Interactive programs** (editors, pagers, `htop`/`btop`, file managers, `lazygit`, database shells, REPLs without a script, `ssh`, `tail -f`) start again by themselves.
- **Anything else** (a build, a script) is typed at the prompt and waits for Enter. It stays remembered until you do something in that pane, so a second reboot keeps it.

Settings > Session > *Restore programs* changes this: start them again (default), type every command at the prompt, or restore only the shells. Panes that survive in the host but not in the layout show up in a `recovered` space.

Closing a pane/tab/space kills its shells. `kill-session` (the power button, Settings, or `nebula ctl action.run action=kill-session`) terminates everything and quits, keeping the session for the next start; `discard-session` also forgets it, so nebula starts empty. Tests: `just e2e-persist`.

## Settings

Gear icon in the sidebar footer, or `Ctrl+,`. Stored in `~/.config/nebula/settings.json` (font family/size, sidebar width, shell, scrollback, copy-on-select, link clicks, focus-follows-mouse, notifications). Also scriptable: `nebula ctl settings.get`, `nebula ctl settings.set key=fontSize value=12`.

## Files and configuration

On Windows, `~/.config/nebula` is `%APPDATA%\nebula` and `~/.local/state/nebula` is `%LOCALAPPDATA%\nebula\state`.

| Path | What |
|---|---|
| `~/.config/nebula/settings.json` | Settings (also editable in the app; `nebula ctl settings.get/set`) |
| `~/.config/nebula/keys.conf` | Key overrides, one `Ctrl+Shift+D = split-right` per line (`none` unbinds) |
| `~/.config/nebula/agents.conf` | Extra launcher agents, one `name = command` per line (`mytool = mytool --fast`) |
| `~/.config/nebula/forensics.json` | Investigation tools pinned to one binary: `{"tools": {"jadx": "/opt/jadx/bin/jadx"}}` (see [investigations](forensics.md#tools-on-this-machine)) |
| `~/cases/` | New cases (`NEBULA_CASES_DIR` moves it) |
| `~/.config/nebula/secrets.json` | API keys, only when no system keyring is available (mode 0600); on Windows the Credential Manager is used |
| `~/.local/state/nebula/session.json` | Layout of spaces, tabs and splits |
| `~/.local/state/nebula/views/` | Inline content of open views |
| `~/.local/state/nebula/emulators/` | Which case started which Android emulator, one `<serial>.json` each (see [investigations](forensics.md#android-emulator-emulator)) |
| `$XDG_RUNTIME_DIR/nebula.sock` | Automation socket (`NEBULA_SOCKET` overrides; `NEBULA_STATE_DIR` moves the state dir); on Windows the named pipe `\\.\pipe\nebula-<user>` |

## Input methods

The terminal item implements Qt's input-method protocol (cursor rectangle, preedit rendering at the cursor, commit), so fcitx5/ibus composition works.
