# nebula - task runner. Run `just` to list recipes.

set shell := ["bash", "-euo", "pipefail", "-c"]

build_dir := "build"
dev_dir   := "build-dev"
prefix    := env_var_or_default("PREFIX", "/usr/local")

# dev instances use their own socket and state so they never touch your real session
# NEBULA_QML_DIR makes the dev instance load qml/ from disk and hot-reload it on save (no rebuild for UI changes)
dev_env := "NEBULA_SOCKET=${XDG_RUNTIME_DIR:-/tmp}/nebula-dev.sock NEBULA_STATE_DIR=/tmp/nebula-dev-state NEBULA_QML_DIR=" + justfile_directory() + "/qml QT_FORCE_STDERR_LOGGING=1"

default:
    @just --list --unsorted

# Configure + build (release)
build:
    cmake -S . -B {{build_dir}} -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build {{build_dir}}

# Build (release) and run the real app
run *ARGS: build
    ./{{build_dir}}/nebula {{ARGS}}

# Debug build + run as an isolated dev instance (separate socket/state)
dev *ARGS:
    cmake -S . -B {{dev_dir}} -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    cmake --build {{dev_dir}}
    {{dev_env}} ./{{dev_dir}}/nebula {{ARGS}}

# Rebuild and restart the dev instance only when C++ changes (needs watchexec). QML edits hot-reload by themselves.
watch:
    watchexec --restart --watch src --watch CMakeLists.txt --exts cpp,h,txt -- just dev

# Run unit tests
test:
    cmake -S . -B {{dev_dir}} -G Ninja -DCMAKE_BUILD_TYPE=Debug
    cmake --build {{dev_dir}}
    ctest --test-dir {{dev_dir}} --output-on-failure

# End-to-end check of the automation API against a throw-away instance (headless-capable via QT_QPA_PLATFORM=offscreen)
e2e: build
    ./tests/e2e.sh ./{{build_dir}}/nebula

# The forensic layer alone, without the window (no WebEngine needed): nebula-fx, the MCP server and their tests
fx-build:
    cmake -S . -B build-core -DCMAKE_BUILD_TYPE=Debug -DNEBULA_CORE_ONLY=ON
    cmake --build build-core -j

# Unit tests of the forensic layer (and the view checker), from the core-only build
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

# Views: rebuild the renderer bundles (renderer/dist, committed) and run the checker tests; needs node
renderer:
    cd renderer && npm ci && npm test

# Views end to end: checker report, drawing, updates, live reload, persistence
e2e-views: build
    ./tests/e2e_views.sh ./{{build_dir}}/nebula

# Session persistence: shells survive the GUI, layout survives the host
e2e-persist: build
    ./tests/e2e_persist.sh ./{{build_dir}}/nebula

# Profiles, launcher, LLM plumbing, hooks/MCP installers and the MCP bridge (fake provider, throw-away HOME)
e2e-agents: build
    ./tests/e2e_agents.sh ./{{build_dir}}/nebula

# Headless screenshot of a throw-away instance (never touches your desktop): just shot /tmp/nebula.png
shot OUT="/tmp/nebula.png": build
    #!/usr/bin/env bash
    set -euo pipefail
    unset WAYLAND_DISPLAY DISPLAY
    export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_QPA_PLATFORMTHEME= GDK_BACKEND= NEBULA_SOCKET=${XDG_RUNTIME_DIR:-/tmp}/nebula-shot.sock NEBULA_STATE_DIR=$(mktemp -d)
    B=./{{build_dir}}/nebula
    $B & PID=$!
    trap '$B ctl action.run action=kill-session >/dev/null 2>&1 || true; kill $PID 2>/dev/null || true; rm -rf "$NEBULA_STATE_DIR"' EXIT
    for _ in $(seq 50); do $B ctl ping >/dev/null 2>&1 && break; sleep 0.1; done
    sleep 1
    $B ctl window.screenshot path={{OUT}}

# Regenerate the README screenshots (headless, throw-away HOME, fake agents)
screenshots: build
    ./tests/screenshots.sh ./{{build_dir}}/nebula

# README/PR media with real WebGL: docs/media/hero.gif and view images (needs Xvfb, Mesa, ffmpeg)
media: build
    ./tests/media.sh ./{{build_dir}}/nebula

# Build an Arch package from this checkout (packaging/arch/PKGBUILD)
pkg:
    cd packaging/arch && makepkg -f

# Build every release artifact locally in docker, like the release workflow (x86_64 only): dist/
release-local VERSION="0.0.0-local":
    mkdir -p dist
    docker run --rm -v "{{justfile_directory()}}":/src:ro -v "{{justfile_directory()}}/dist":/out ubuntu:22.04 /src/packaging/release/bundle.sh {{VERSION}} /out
    docker run --rm -v "{{justfile_directory()}}":/src:ro -v "{{justfile_directory()}}/dist":/out debian:trixie /src/packaging/release/native.sh deb /out
    docker run --rm -v "{{justfile_directory()}}":/src:ro -v "{{justfile_directory()}}/dist":/out fedora:42 /src/packaging/release/native.sh rpm /out
    docker run --rm -v "{{justfile_directory()}}":/src:ro -v "{{justfile_directory()}}/dist":/out archlinux:latest /src/packaging/release/native.sh arch /out

# Lint QML files
lint:
    qmllint -I {{dev_dir}} qml/*.qml || true

# Format C++ sources
fmt:
    clang-format -i src/*.cpp src/*.h tests/*.cpp

# Talk to a running instance: just ctl pane.list / just ctl pane.send_text text=ls enter=true
ctl *ARGS:
    ./{{build_dir}}/nebula ctl {{ARGS}}

# Same, against the dev instance
dctl *ARGS:
    {{dev_env}} ./{{dev_dir}}/nebula ctl {{ARGS}}

# Stream agent events from the running instance
events:
    ./{{build_dir}}/nebula ctl --watch

# Install binary + desktop entry (PREFIX=/usr/local by default)
install: build
    cmake --install {{build_dir}} --prefix {{prefix}}

uninstall:
    rm -f {{prefix}}/bin/nebula {{prefix}}/bin/nebula-fx {{prefix}}/share/applications/nebula.desktop {{prefix}}/share/icons/hicolor/scalable/apps/nebula.svg {{prefix}}/share/mime/packages/nebula-neb.xml
    rm -rf {{prefix}}/share/licenses/nebula

# Build this checkout and install it on your desktop: nebula and nebula-fx on PATH, the app launcher entry and the
# .neb file type. On Arch it builds a pacman package in build-pkg/ (pacman offers the missing build deps) and installs
# it, so pacman owns every file; elsewhere it installs into PREFIX. Asks for sudo only to install. Arguments go to
# makepkg: `just system-install --nocheck` skips the tests.
[doc("Build this checkout and install it on your desktop (Arch: as a pacman package); arguments go to makepkg")]
system-install *ARGS:
    #!/usr/bin/env bash
    set -euo pipefail
    root={{quote(justfile_directory())}}
    if command -v makepkg >/dev/null && command -v pacman >/dev/null; then
      out="$root/build-pkg"
      mkdir -p "$out"
      # makepkg writes the version into the PKGBUILD it builds, so it builds a copy
      cp "$root/packaging/arch/PKGBUILD" "$out/PKGBUILD"
      cd "$out"
      NEBULA_SRC="$root" BUILDDIR="$out" PKGDEST="$out" makepkg --syncdeps --install --force {{ARGS}}
    else
      just -f "$root/Justfile" build
      sudo cmake --install "$root/{{build_dir}}" --prefix {{quote(prefix)}}
      if command -v update-mime-database >/dev/null; then sudo update-mime-database {{quote(prefix / "share/mime")}}; fi
    fi
    # install.sh's copy in ~/.local comes first on PATH and in the app launcher
    lib="$HOME/.local/lib/nebula" link="$HOME/.local/bin/nebula"
    if [ "$(readlink "$link" 2>/dev/null)" = "$lib/bin/nebula" ]; then
      if [ -e "$lib" ]; then
        echo "nebula: the copy install.sh put in $lib still runs instead of this one; remove it with: sh $root/install.sh --uninstall"
      else
        # its files are gone: drop the link and launcher entry left pointing at them
        NEBULA_PREFIX="$HOME/.local" sh "$root/install.sh" --uninstall >/dev/null
        echo "nebula: removed the broken launcher entry and link left by install.sh in ~/.local"
      fi
    fi
    echo "nebula: installed; open it from the app launcher or run nebula ($(command -v nebula || echo "not on your PATH"))"

# Remove what system-install installed
system-uninstall:
    #!/usr/bin/env bash
    set -euo pipefail
    if command -v pacman >/dev/null && pacman -Q nebula >/dev/null 2>&1; then sudo pacman -R nebula
    else sudo {{quote(just_executable())}} -f {{quote(justfile())}} prefix={{quote(prefix)}} uninstall; fi

# Remove build directories
clean:
    rm -rf {{build_dir}} {{dev_dir}} build-pkg

# --- The desktop app (app/: Tauri 2, a Rust core around opencode, Svelte UI). Needs bun and Rust; the window needs
# WebKitGTK 4.1 on Linux (webkit2gtk-4.1) and WebView2 on Windows.

# The UI in your browser against a throw-away core: `just app-dev ~/cases/lume` (opencode from PATH, its own state)
app-dev WORKSPACE="":
    cd app && bun install --frozen-lockfile && bun run build && cargo build -p nebula-core
    cd app && NEBULA_CONFIG_DIR=$(mktemp -d) ./target/debug/nebula-core serve --ui dist {{ if WORKSPACE != "" { "--workspace " + WORKSPACE } else { "" } }}

# The desktop window, with the UI reloading from Vite
app-window:
    cd app && bun install --frozen-lockfile && bunx tauri dev

# The desktop app's release build and bundles (app/target/release/bundle)
app-build:
    cd app && bun install --frozen-lockfile && bunx tauri build

# The app's checks: core unit tests, UI unit tests, type check, then the whole UI end to end (fake opencode)
app-test:
    cd app && bun install --frozen-lockfile && cargo test -p nebula-core && bun run test && bun run check
    cd app && bun run build && cargo build -p nebula-core && bunx playwright test app

# The Linux desktop app itself (WebKitGTK) end to end, on a headless sway: nothing opens on your screen
app-desktop-test:
    cd app && bun run build && cargo build --release -p nebula-app --features tauri/custom-protocol && bun tests/desktop/webkit.ts

# The Windows app cross-compiled in a container with cargo-xwin (IMAGE: an image with Rust, cargo-xwin and clang, such
# as a local winbuild image): app/target/xwin/x86_64-pc-windows-msvc/release/nebula.exe
app-windows IMAGE="winbuild:local":
    cd app && bun run build && mkdir -p target/xwin-registry
    docker run --rm -v "{{justfile_directory()}}/app":/work/app -v "{{justfile_directory()}}/app/target/xwin-registry":/home/builder/.cargo/registry -w /work/app -e CARGO_TARGET_DIR=/work/app/target/xwin {{IMAGE}} cargo xwin build --release --target x86_64-pc-windows-msvc -p nebula-app --features tauri/custom-protocol

# nebula-core on a Linux machine you reach over SSH, in its ~/.local/bin, so the desktop app (on Windows, say) can open
# workspaces there: just app-remote-install vostro
app-remote-install HOST:
    cd app && cargo build --release -p nebula-core
    ssh {{HOST}} 'mkdir -p ~/.local/bin'
    scp app/target/release/nebula-core {{HOST}}:.local/bin/nebula-core.new
    ssh {{HOST}} 'mv ~/.local/bin/nebula-core.new ~/.local/bin/nebula-core && ~/.local/bin/nebula-core --version'

# The harness against a real opencode with a real model (spends that model's tokens):
# just app-model-test ~/.bun/bin/opencode opencode/deepseek-v4.1-flash-free
app-model-test OPENCODE MODEL:
    cd app && NEBULA_TEST_OPENCODE={{OPENCODE}} cargo test -p nebula-core --test opencode_live -- --nocapture
    cd app && NEBULA_TEST_OPENCODE={{OPENCODE}} NEBULA_TEST_MODEL={{MODEL}} cargo test -p nebula-core --test model_live -- --nocapture

# The core's own speed: event reduction, catalog writes and loads
app-bench:
    cd app && cargo test --release -p nebula-core --test bench -- --ignored --nocapture

# Screenshots of every screen (light theme included) into DIR
app-shots DIR="/tmp/nebula-shots":
    cd app && bun run build && cargo build -p nebula-core && SHOTS={{DIR}} bunx playwright test shots
