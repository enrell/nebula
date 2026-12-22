//! Puts the bridge to Claude Code (app/claude, bundled by `bun run build` there) inside nebula-core, so one file is all
//! another machine needs. Without the bundle nebula-core still builds, and says so when a Claude agent is asked for.

use std::path::PathBuf;

fn main() {
    let bundle = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap()).join("../claude/dist/bridge.mjs");
    println!("cargo:rerun-if-changed={}", bundle.display());
    let out = PathBuf::from(std::env::var("OUT_DIR").unwrap()).join("claude-bridge.mjs");
    std::fs::write(out, std::fs::read(&bundle).unwrap_or_default()).unwrap();
}
