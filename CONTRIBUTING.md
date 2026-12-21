# Contributing to nebula

Thanks for helping. This guide covers building nebula, where things live, and above all what makes a pull request
easy to review and merge.

## Build and run

You need Qt >= 6.5 (Quick, WebEngine, WebChannel), libvterm >= 0.3, CMake and Ninja; `node` only if you touch
`renderer/` or the opencode case plugin. [`just`](https://github.com/casey/just) wraps the usual loops:

| Recipe | What |
|---|---|
| `just build` / `just run` / `just install` | release build / build and run / install |
| `just system-install` / `just system-uninstall` | build the checkout and install it on your desktop (on Arch as a pacman package) / remove it |
| `just dev` | debug build, isolated instance (own socket and state); QML reloads from disk on save |
| `just watch` | rebuild and restart the dev instance when C++ changes |
| `just test` | C++ unit tests (including the view checker running in Qt's JS engine) |
| `just e2e`, `just e2e-persist`, `just e2e-agents`, `just e2e-views` | end-to-end tests against a throw-away instance |
| `just renderer` | rebuild and test the views renderer (`renderer/dist` is committed) |
| `just screenshots` / `just media` | regenerate the screenshots (headless) / the README GIFs and view images (Xvfb, Mesa, ffmpeg, xdotool) |
| `just ctl <args>` / `just dctl <args>` / `just events` | talk to the running / dev instance, stream agent events |
| `just pkg` / `just release-local` | Arch package from the checkout / every release artifact in docker containers |
| `just lint` / `just fmt` | static checks / formatting |
| `just fx-build` / `just fx-test` | core-only build in `build-core/` (`nebula-fx` and the unit tests) / its unit tests |
| `just e2e-forensics` / `just fx-doctor` | the forensic end-to-end test through `nebula-fx` / which investigation tools are installed |
| `just e2e-opencode` | the opencode case kit inside the real opencode 2, with a fake model and no network |
| `just app-dev` / `just app-window` / `just app-build` | the desktop app (`app/`): its UI in a browser / its window with the UI reloading / its release bundles |
| `just app-test` / `just app-shots` | the app's unit tests, type check and whole-UI end-to-end test (fake opencode, Chrome) / screenshots of every screen |
| `just app-model-test` / `just app-bench` | the app's harness against a real opencode and model (spends tokens) / the core's speed |

The desktop app needs Rust and [bun](https://bun.sh); its window needs WebKitGTK 4.1 on Linux and WebView2 on
Windows. See [docs/app.md](docs/app.md).

On Windows (no `just` needed): Visual Studio 2022 C++ tools, Qt 6.8 for MSVC 2022 with WebEngine, WebChannel and
Positioning, CMake and Ninja, in an "x64 Native Tools" prompt. libvterm comes from `third_party/libvterm`.

    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64
    cmake --build build && ctest --test-dir build --output-on-failure
    bash tests/e2e_windows.sh build/nebula.exe        # in Git Bash: the end-to-end test (PowerShell on a pseudo console)

The platform split is small: `src/ptyprocess.h` (forkpty in `ptyprocess_posix.cpp`, ConPTY in `ptyprocess_win.cpp`),
`src/platform.*` (shell, quoting, notifications), `src/procinfo.*` (what `/proc` gives on Linux) and `src/win/`, plain
Win32 without Qt, which `tests/win_probe.cpp` exercises on its own. New code should go through those, not `#ifdef`s.

**Core-only build.** The forensic layer, `nebula-fx` and every unit test build without the window, with only Qt Core,
Network and Qml: no Qt Quick, WebEngine or libvterm. Without Ninja, leave out `-G Ninja` (or pass
`-G "Unix Makefiles"`):

    cmake -S . -B build-core -DCMAKE_BUILD_TYPE=Debug -DNEBULA_CORE_ONLY=ON
    cmake --build build-core -j
    ctest --test-dir build-core --output-on-failure
    ./tests/e2e_forensics.sh ./build-core/nebula-fx      # case, evidence, scope, review gate, report, tampering, MCP

`tests/e2e_forensics.sh` drives `nebula-fx` in a throw-away `HOME`; CI runs it with `./build-dev/nebula-fx`.

**The opencode case plugin** (`forensics/opencode/nebula.js`) has two tests. The ctest `opencode_plugin` runs
`node --test tests/opencode/plugin.test.mjs` against a fake nebula-fx (`tests/opencode/fake-fx.mjs`) and a mocked
opencode; it is left out at configure time when `node` is not installed. `tests/e2e_opencode.sh [nebula-fx]
[opencode]` (`just e2e-opencode`) creates a case and runs `opencode run` in it as the case's agents, against a fake
model on 127.0.0.1 (`tests/opencode/fake_llm.py` playing `tests/opencode/e2e_scenario.py`): it checks each role's
tools, the custody records and their identity, approvals, the shell and fetch blocks, the edit denials and the system
prompt. It isolates `HOME`, `XDG_*`, `TMPDIR` and the socket, runs opencode with `--standalone` and, where the system
allows it, in a network namespace with only loopback. It needs opencode 2 (`$OPENCODE` or the one on `PATH`) and
python3, and prints "skipped: ..." and exits 0 without them; CI runs it the same way. `E2E_KEEP=1` keeps its folder
after a failure.

**Run the unit tests under bash and fish.** Commands nebula types into panes are quoted for the pane's shell, which
comes from `settings.json` or else from `$SHELL`, and some tests run the quoted line through the real shells. Run
`SHELL=/bin/bash ctest ...` and `SHELL=/usr/bin/fish ctest ...` (with fish installed) before a change to quoting,
launching or pane commands.

**A test never writes in the real home folder.** A unit test that needs a home folder calls
`TestEnv::setHome(dir)` from `tests/testenv.h`. It sets `HOME`, plus `USERPROFILE`, `APPDATA` and `LOCALAPPDATA` on
Windows, and ends the test if nebula's home or config folder did not move. Links in tests are made with
`TestEnv::link`, since `QFile::link` makes a `.lnk` shortcut on Windows, not a link.

**Build id.** Every build writes `build*/generated/nebula_build.h`, which defines `NEBULA_BUILD`: `git describe` of
the tree, with `-dirty` when it has uncommitted or untracked changes, or `unknown` outside a git checkout. It is worked
out at every build, not at configure time, and rewritten only when it changes, so a changed id recompiles what uses
it. Every target that links `nebula_core` gets the header as a forced include. Packagers can set it with
`-DNEBULA_BUILD_ID=...`. Case records and reports name it, so a result can be traced to the source that made it.

Every test and screenshot script runs headless in a throw-away `HOME` and never touches your real session.

## Where things live

| Path | What |
|---|---|
| `src/terminalsession.*`, `src/terminalview.*` | terminal emulation (libvterm) and drawing |
| `src/host.*`, `src/hostclient.*` | the pty host daemon that keeps shells alive across GUI restarts |
| `src/workspace.*` | spaces, tabs, the split layout, keybindings, the modal view stack |
| `src/apiserver.*`, `src/cli.cpp`, `src/tools.cpp`, `src/mcp.cpp` | automation API, `nebula ctl`, MCP tools for agents |
| `src/opencode.*` | opencode 2: models, `nebula opencode-start`, the command line a pane restores |
| `src/forensics/` | the forensic layer: the case store (`case.*`), the method table (`fx.*`) and each area's methods |
| `src/fxmain.cpp` | `nebula-fx`: the forensic command line and MCP server without the window |
| `forensics/` | compiled-in files of the forensic layer: the case kit (role briefs, playbooks, the method, the opencode plugin, agent preamble and `/case/...` commands), the Frida scripts and the mitmproxy addon |
| `tests/opencode/` | the opencode case plugin's tests: unit tests with a fake nebula-fx, and the fake model and scenario of `tests/e2e_opencode.sh` |
| `src/views/` | view panes: checker host, file sandbox, `nebula-view://` scheme |
| `renderer/` | view components: schemas and checks (`src/components`), page renderer (`src/page`), tests |
| `qml/` | the Qt UI |
| `app/core/` | the desktop app's core (Rust): the opencode client (`opencode.rs`), the harness (`harness.rs`), timelines, the Case catalog, playbooks, its MCP server and the UI bridge (`web.rs`) |
| `app/src-tauri/` | the desktop app's window (Tauri 2) |
| `app/src/` | the desktop app's UI (Svelte 5): screens in `screens/`, shared parts in `components/`, state in `lib/app.svelte.ts` |
| `app/tests/` | the fake opencode, the end-to-end tests (`e2e/`) and the desktop app's own test (`desktop/`) |
| `tests/` | unit, end-to-end, QML sanity and media scripts |

## What makes a good pull request

A reviewer should understand **why** the change exists, **what it changes for people using and developing
nebula**, and **how you know it works**, without running it first. The pull request template asks for exactly this.

### 1. One purpose

A PR does one thing: a fix, a feature, a refactor. Mixed PRs are hard to review and hard to revert. If you found
something unrelated on the way, open a separate PR (or an issue).

### 2. Reasoning: what and why

Start with the problem, not the diff:

- **What was wrong or missing**, and who noticed it (a user report, a failing test, your own use).
- **Why this approach**: the options you considered and why you picked this one. "Moved X into Y because both
  the checker and the page need it" is worth more than a list of changed files.
- **What it deliberately does not do**, and follow-ups you expect.

### 3. Developer and user experience

Describe how the change feels to the people who meet it:

- **Users**: what they see or do differently. New keybindings, settings, defaults, messages.
- **Agents**: new or changed MCP tools, `nebula ctl` methods, view components; show the call and its output.
- **Developers**: new commands, files, dependencies, build steps, and anything a packager has to know.

Before/after snippets work well:

```text
before: nebula ctl view.show file=r.md     → opens next to the pane, squeezing it
after:  nebula ctl view.show file=r.md     → opens as a modal; `where=right` still docks it
```

### 4. Show it: images for anything visual

**Every change a user can see needs images in the PR description**: a screenshot, and a GIF when it moves or
has several steps (open, dock, hide). Show before and after when you change existing UI.

- Produce them with the scripts, not from your own session: `just screenshots` (headless) or `just media`
  (real WebGL, needs Xvfb, Mesa and ffmpeg). Both use a throw-away `HOME` with stand-in agents, so no personal
  data, paths or accounts leak into the repository.
- If you change what the README shows, commit the regenerated images in the same PR.
- Keep GIFs short (under ~20 s, under ~3 MB) and at a readable size (about 1000 px wide).

### 5. Tests: what ran, what did not

- Add or update tests with the change: C++ unit tests (`tests/test_*.cpp`), `renderer/test` cases for view
  components, the `tests/e2e_*.sh` scripts for API and UI flows.
- List what you ran and the result, and say plainly what you could **not** test and why (another distro, a GPU,
  Wayland only). Reviewers can then test exactly that.
- CI runs the unit tests, every end-to-end script, the QML sanity check (fails on any QML warning) and checks that
  `renderer/dist` matches its sources.

### 6. Risks

Call out anything that needs a careful look: compatibility (settings, `session.json`, API), packaging and new
dependencies, security (anything that reads files, runs commands or talks to the network; see
[SECURITY.md](SECURITY.md)), performance.

## Code

- Match the surrounding code: naming, idiom, comment density. Comments explain *why*, not what.
- Keep one source of truth. For example, view components are defined once in `renderer/src/components`, and the
  checker, the page and the MCP tool descriptions all derive from that list.
- No new warnings: our own targets build with the flags of the `nebula_warnings()` function in `CMakeLists.txt`
  (`-Wall -Wextra`; `/W3 /utf-8 /permissive-` with MSVC), and the QML sanity check fails on QML warnings. A new
  target of ours calls `nebula_warnings(<target>)`.
- Files under `forensics/` are compiled into the `nebula_fxkit` object library as resources by a glob that CMake
  re-checks at every build, so a new kit file needs no `CMakeLists.txt` change. A new source file under `src/` still
  goes into its list there (`NEBULA_FX_SOURCES` for `src/forensics/`).

### Adding a view component

1. `renderer/src/components/<name>.js`: `summary`, JSON Schema, a valid `example`, and `resolve()` for the checks
   a schema cannot express (files, columns, ranges), reporting with `ctx.error(path, message, hint)` so every
   problem has a line number and a way to fix it.
2. Register it in `renderer/src/components/index.js` and add a renderer in `renderer/src/page/components.js`
   that draws only from the resolved props and uses the theme's CSS variables.
3. Add `renderer/test/cases/*.md` cases (valid and invalid), run `just renderer` and commit `renderer/dist`.
4. Document it in the README's Views table, and include a screenshot in the PR.

## Commits

Short imperative subject with the area first (`Views: …`, `Terminal: …`), then a body that says why. Rebase or
squash fixups before review so the history reads as a story.

## Security issues

Do not open public issues for vulnerabilities; see [SECURITY.md](SECURITY.md).
