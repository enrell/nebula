# nebula - task runner. Run `just` to list recipes.

set shell := ["bash", "-euo", "pipefail", "-c"]

default:
    @just --list --unsorted

# --- The desktop app (app/: Tauri 2, a Rust core around opencode, Svelte UI). Needs bun and Rust; the window needs
# WebKitGTK 4.1 on Linux (webkit2gtk-4.1) and WebView2 on Windows.

# The bridge to Claude Code (app/claude), which nebula-core carries inside itself: every recipe that builds it runs this
claude-bridge:
    cd app/claude && bun install --frozen-lockfile --ignore-scripts && bun run build

# The UI in your browser against a throw-away core: `just app-dev ~/cases/lume` (opencode from PATH, its own state)
app-dev WORKSPACE="": claude-bridge
    cd app && bun install --frozen-lockfile && bun run build && cargo build -p nebula-core
    cd app && NEBULA_CONFIG_DIR=$(mktemp -d) ./target/debug/nebula-core serve --ui dist {{ if WORKSPACE != "" { "--workspace " + WORKSPACE } else { "" } }}

# The desktop window, with the UI reloading from Vite
app-window: claude-bridge
    cd app && bun install --frozen-lockfile && bunx tauri dev

# The desktop app's release build and bundles (app/target/release/bundle)
app-build: claude-bridge
    cd app && bun install --frozen-lockfile && bunx tauri build

# The app's checks: the Claude bridge, core and UI unit tests, type check, then the core with every engine and the
# whole UI end to end (fake opencode, fake Claude Code, fake Antigravity)
app-test: claude-bridge
    cd app && bun install --frozen-lockfile && cargo test -p nebula-core && bun run test && bun run check
    cd app/claude && bun run check && bun test
    cd app && bun run build && cargo build -p nebula-core && bun test tests/claude.test.ts tests/board.test.ts tests/antigravity.test.ts tests/rewind.test.ts --timeout 20000 && bunx playwright test app

# The Linux desktop app itself (WebKitGTK) end to end, on a headless sway: nothing opens on your screen
app-desktop-test: claude-bridge
    cd app && bun run build && cargo build --release -p nebula-app --features tauri/custom-protocol && bun tests/desktop/webkit.ts

# The Windows app cross-compiled in a container with cargo-xwin (IMAGE: an image with Rust, cargo-xwin and clang, such
# as a local winbuild image): app/target/xwin/x86_64-pc-windows-msvc/release/nebula.exe
app-windows IMAGE="winbuild:local": claude-bridge
    cd app && bun run build && mkdir -p target/xwin-registry
    docker run --rm -v "{{justfile_directory()}}/app":/work/app -v "{{justfile_directory()}}/app/target/xwin-registry":/home/builder/.cargo/registry -w /work/app -e CARGO_TARGET_DIR=/work/app/target/xwin {{IMAGE}} cargo xwin build --release --target x86_64-pc-windows-msvc -p nebula-app --features tauri/custom-protocol

# nebula-core on a Linux machine you reach over SSH, in its ~/.local/bin, so the desktop app (on Windows, say) can open
# workspaces there: just app-remote-install vostro
app-remote-install HOST: claude-bridge
    cd app && cargo build --release -p nebula-core
    ssh {{HOST}} 'mkdir -p ~/.local/bin'
    scp app/target/release/nebula-core {{HOST}}:.local/bin/nebula-core.new
    ssh {{HOST}} 'mv ~/.local/bin/nebula-core.new ~/.local/bin/nebula-core && ~/.local/bin/nebula-core --version'

# The harness against a real opencode with a real model (spends that model's tokens):
# just app-model-test ~/.bun/bin/opencode opencode/deepseek-v4.1-flash-free
app-model-test OPENCODE MODEL:
    cd app && NEBULA_TEST_OPENCODE={{OPENCODE}} cargo test -p nebula-core --test opencode_live -- --nocapture
    cd app && NEBULA_TEST_OPENCODE={{OPENCODE}} NEBULA_TEST_MODEL={{MODEL}} cargo test -p nebula-core --test model_live -- --nocapture

# The core against this machine's Claude Code, with your sign-in: a few short turns with Haiku (spends a little of your plan)
app-claude-test: claude-bridge
    cd app && cargo build -p nebula-core && env -i HOME="$HOME" PATH="$PATH" bun tests/claude.live.ts

# The core against this machine's Antigravity CLI, with your sign-in: a few short turns with its smallest model (spends a
# little of your plan, and leaves a conversation in its history)
app-antigravity-test: claude-bridge
    cd app && cargo build -p nebula-core && env -i HOME="$HOME" PATH="$PATH" bun tests/antigravity.live.ts

# A whole task of the board with real agents: a free opencode model plans and implements, Claude reviews (spends a little
# of your plan): just app-board-test ~/.opencode/bin/opencode
app-board-test OPENCODE: claude-bridge
    cd app && cargo build -p nebula-core && env -i HOME="$HOME" PATH="$PATH" NEBULA_TEST_OPENCODE={{OPENCODE}} LIVE_REVIEWER="${LIVE_REVIEWER:-claude/haiku}" bun tests/board.live.ts

# The core's own speed: event reduction, catalog writes and loads
app-bench:
    cd app && cargo test --release -p nebula-core --test bench -- --ignored --nocapture

# Screenshots of every screen (light theme included) into DIR
app-shots DIR="/tmp/nebula-shots": claude-bridge
    cd app && bun run build && cargo build -p nebula-core && SHOTS={{DIR}} bunx playwright test shots

# --- nebula-fx (src/, C++): the forensic engine the app runs. Needs CMake and Qt >= 6.5 (Core, Network, Qml).

# Build nebula-fx and its unit tests (build-core/)
fx-build:
    cmake -S . -B build-core -DCMAKE_BUILD_TYPE=Debug
    cmake --build build-core -j

# Unit tests of the forensic layer and the view checker
fx-test: fx-build
    ctest --test-dir build-core --output-on-failure

# The forensic layer end to end through nebula-fx: case, evidence, scope, review gate, report, tampering, MCP
e2e-forensics: fx-build
    ./tests/e2e_forensics.sh ./build-core/nebula-fx

# The opencode case kit inside the real opencode 2: plugin, per-role tools, approvals, custody, blocks (fake model on
# 127.0.0.1, throw-away HOME, private network namespace where possible; skipped without opencode 2 or python3)
e2e-opencode: fx-build
    ./tests/e2e_opencode.sh ./build-core/nebula-fx

# Which investigation tools are installed, with versions and how to get the missing ones (installs nothing)
fx-doctor: fx-build
    ./build-core/nebula-fx toolkit.doctor versions=true

# The report format: rebuild the checker and page bundles (renderer/dist, committed) and run their tests; needs node
renderer:
    cd renderer && npm ci && npm test

# Format C++ sources
fmt:
    clang-format -i src/*.cpp src/*.h src/*/*.cpp src/*/*.h tests/*.cpp

# Remove the C++ build directory
clean:
    rm -rf build-core
