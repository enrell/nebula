//! An Unreal project with the engine of this machine: found, played by itself, and its images kept. Runs on Windows, when
//! NEBULA_TEST_UNREAL names a folder with a .uproject (its Saved folder's screenshots are replaced).
#![cfg(windows)]

use nebula_core::gates;

#[tokio::test]
async fn it_is_found_and_played() {
    let Some(dir) = std::env::var_os("NEBULA_TEST_UNREAL").filter(|d| !d.is_empty()).map(std::path::PathBuf::from) else { return };
    let found = gates::detect(&dir);
    assert!(!found.missing.iter().any(|m| m.contains("Unreal")), "{found:?}");
    assert!(found.play.contains("UnrealEditor.exe"), "{found:?}");
    let gate = found.gates.iter().find(|g| g.name == "Playtest").expect("a playtest");
    println!("{}", gate.command);
    let shots = tempfile::tempdir().unwrap();
    let (_keep, stop) = tokio::sync::watch::channel(false);
    let (run, full) = gates::capture(gate, &dir, &shots.path().join("a shot"), gates::LIMIT, stop).await;
    let end: String = full.chars().rev().take(1500).collect::<Vec<_>>().into_iter().rev().collect();
    assert_eq!(run.state, "passed", "{end}");
    assert!(full.contains("LogInit"), "what the engine says is read: {end}");
    assert_eq!(run.shots.len(), 6, "{:?}", run.shots);
}
