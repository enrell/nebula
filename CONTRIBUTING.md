# Contributing to nebula

Thanks for helping. This guide covers building nebula, where things live, and above all what makes a pull request
easy to review and merge.

## Build and run

nebula has two parts: the desktop app in `app/` (Tauri 2, a Rust core, a Svelte UI) and `nebula-fx` in `src/`, the
C++ forensic engine it runs. [`just`](https://github.com/casey/just) wraps the usual loops:

| Recipe | What |
|---|---|
| `just app-dev <folder>` / `just app-window` | the UI in your browser against a throw-away core / the desktop window, reloading from Vite |
| `just app-build` / `just app-windows` | the release build and bundles / the Windows app, cross-compiled in a container |
| `just app-test` | the app's unit tests, type check and end-to-end tests (a fake opencode, Claude Code and Antigravity, no model) |
| `just app-desktop-test` | the Linux desktop app itself (WebKitGTK) on a headless sway |
| `just app-shots <folder>` | screenshots of every screen |
| `just fx-build` / `just fx-test` | `nebula-fx` in `build-core/` / its unit tests |
| `just e2e-forensics` / `just fx-doctor` | the forensic end-to-end test through `nebula-fx` / which investigation tools are installed |
| `just e2e-opencode` | the opencode case kit inside the real opencode 2, with a fake model and no network |
| `just renderer` | rebuild and test the report format's checker and page (`renderer/dist` is committed) |

The app needs Rust and [bun](https://bun.sh); its window needs WebKitGTK 4.1 on Linux and WebView2 on Windows. See
[docs/app.md](docs/app.md).

`nebula-fx` needs CMake and Qt >= 6.5 (Core, Network and Qml), and `node` only for `renderer/` and the opencode case
plugin. Without `just`:

    cmake -S . -B build-core -DCMAKE_BUILD_TYPE=Debug
    cmake --build build-core -j
    ctest --test-dir build-core --output-on-failure
    ./tests/e2e_forensics.sh ./build-core/nebula-fx      # case, evidence, scope, review gate, report, tampering, MCP

What differs between Linux and Windows goes through `src/platform.*`, not `#ifdef`s.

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
| `src/tools.cpp`, `src/mcp.cpp` | the MCP server and its tools |
| `src/opencode.*` | opencode 2: models, `nebula opencode-start`, the command line a pane restores |
| `src/forensics/` | the forensic layer: the case store (`case.*`), the method table (`fx.*`) and each area's methods |
| `src/fxmain.cpp` | `nebula-fx`: the forensic command line and MCP server |
| `forensics/` | compiled-in files of the forensic layer: the case kit (role briefs, playbooks, the method, the opencode plugin, agent preamble and `/case/...` commands), the Frida scripts and the mitmproxy addon |
| `tests/opencode/` | the opencode case plugin's tests: unit tests with a fake nebula-fx, and the fake model and scenario of `tests/e2e_opencode.sh` |
| `src/views/` | the report format's checker host and file sandbox |
| `renderer/` | view components: schemas and checks (`src/components`), page renderer (`src/page`), tests |
| `app/core/` | the desktop app's core (Rust): the opencode client (`opencode.rs`), the harness (`harness.rs`), timelines, the Case catalog, playbooks, its MCP server and the UI bridge (`web.rs`) |
| `app/src-tauri/` | the desktop app's window (Tauri 2) |
| `app/src/` | the desktop app's UI (Svelte 5): screens in `screens/`, shared parts in `components/`, state in `lib/app.svelte.ts` |
| `app/tests/` | the fake opencode, the end-to-end tests (`e2e/`) and the desktop app's own test (`desktop/`) |
| `tests/` | the forensic engine's unit and end-to-end tests |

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
- **Agents**: new or changed MCP tools, forensic methods, view components; show the call and its output.
- **Developers**: new commands, files, dependencies, build steps, and anything a packager has to know.

Before/after snippets work well.

### 4. Show it: images for anything visual

**Every change a user can see needs images in the PR description**: a screenshot, and a GIF when it moves or
has several steps (open, dock, hide). Show before and after when you change existing UI.

- Produce them with `just app-shots <folder>`, not from your own session, so no personal data, paths or accounts leak
  into the repository.
- Keep GIFs short (under ~20 s, under ~3 MB) and at a readable size (about 1000 px wide).

### 5. Tests: what ran, what did not

- Add or update tests with the change: the app's (`app/core`, `app/src/lib`, `app/tests/e2e`), the engine's
  (`tests/test_*.cpp`, `tests/e2e_*.sh`) and `renderer/test` cases for view components.
- List what you ran and the result, and say plainly what you could **not** test and why (another distro, a GPU,
  Wayland only). Reviewers can then test exactly that.
- CI runs `just app-test`, the engine's unit tests (Linux and Windows) and end-to-end scripts, and checks that
  `renderer/dist` matches its sources.

### 6. Risks

Call out anything that needs a careful look: compatibility (settings, workspace state, case files), packaging and new
dependencies, security (anything that reads files, runs commands or talks to the network; see
[SECURITY.md](SECURITY.md)), performance.

## Code

- Match the surrounding code: naming, idiom, comment density. Comments explain *why*, not what.
- Keep one source of truth. For example, view components are defined once in `renderer/src/components`, and the
  checker, the page and the MCP tool descriptions all derive from that list.
- No new warnings: our own targets build with the flags of the `nebula_warnings()` function in `CMakeLists.txt`
  (`-Wall -Wextra`; `/W3 /utf-8 /permissive-` with MSVC). A new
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

## Commits

Short imperative subject with the area first (`App: …`, `Forensics: …`), then a body that says why. Rebase or
squash fixups before review so the history reads as a story.

## Security issues

Do not open public issues for vulnerabilities; see [SECURITY.md](SECURITY.md).
