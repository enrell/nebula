//! The checks a task passes before anyone reviews it: the project's own build, lint, types and tests, run by nebula in
//! the task's worktree and not by the agent that wrote the change. nebula suggests them from what the project has; the
//! person decides which run.

use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::path::Path;
use std::process::Stdio;
use std::time::{Duration, Instant};
use tokio::io::{AsyncRead, AsyncReadExt};

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct Gate {
    pub name: String,
    /// a line for the system's shell
    pub command: String,
}

/// How one ended
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Run {
    pub name: String,
    pub command: String,
    /// waiting | running | passed | failed | stopped
    pub state: String,
    pub ms: f64,
    /// the end of what it printed
    pub output: String,
    /// the images and sound it left in its {shots} folder, by their path in the project
    pub shots: Vec<String>,
}

/// The most output kept: the end says what broke
pub const KEEP: usize = 200_000;
/// What goes on the card and to the agent
const TAIL: usize = 6_000;
/// In a check's command, the folder for what it captures: nebula shows it to the person and to the reviewer
pub const SHOTS: &str = "{shots}";
/// Images kept of a check, evenly spread when it left more (a video written frame by frame)
const SHOWN: usize = 6;
/// Lines that say a game is broken though it ends well: Godot's, then Unreal's
const BROKEN: &[&str] = &["SCRIPT ERROR:", "Parse Error:", "Failed to load script", "LogBlueprint: Error:", "LogScript: Error:", "Accessed None", "LogLinker: Error:"];
/// A check that takes longer than this is stuck
pub const LIMIT: Duration = Duration::from_secs(30 * 60);

pub fn tail(text: &str, max: usize) -> String {
    if text.len() <= max {
        return text.to_string();
    }
    let mut at = text.len() - max;
    while !text.is_char_boundary(at) {
        at += 1;
    }
    // from the start of a line
    let at = text[at..].find('\n').map_or(at, |n| at + n + 1);
    format!("…\n{}", &text[at..])
}

/// Colors and cursor moves out: what is left reads as text
pub fn plain(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut it = text.chars().peekable();
    while let Some(c) = it.next() {
        match c {
            '\u{1b}' => match it.next() {
                Some('[') => {
                    for c in it.by_ref() {
                        if ('@'..='~').contains(&c) {
                            break;
                        }
                    }
                }
                Some(']') => {
                    while let Some(c) = it.next() {
                        if c == '\u{7}' {
                            break;
                        }
                        if c == '\u{1b}' {
                            it.next();
                            break;
                        }
                    }
                }
                _ => {}
            },
            // a line drawn over itself (a progress bar) keeps its last state; one that ends in two of these (Unreal's, on
            // Windows) is only a line that ends
            '\r' if !matches!(it.peek(), Some('\n' | '\r') | None) => {
                let start = out.rfind('\n').map_or(0, |n| n + 1);
                out.truncate(start);
            }
            '\r' => {}
            c => out.push(c),
        }
    }
    out
}

/// A check that captures what it shows, in `shots`, emptied before: it passes when something was captured and nothing
/// it printed says that it is broken
pub async fn capture(gate: &Gate, dir: &Path, shots: &Path, limit: Duration, stop: tokio::sync::watch::Receiver<bool>) -> (Run, String) {
    let _ = std::fs::remove_dir_all(shots);
    if let Err(e) = std::fs::create_dir_all(shots) {
        let output = format!("{} cannot be made: {e}", shots.display());
        return (Run { name: gate.name.clone(), command: gate.command.clone(), state: "failed".into(), output: output.clone(), ..Default::default() }, output);
    }
    let var = if cfg!(windows) { "%NEBULA_SHOTS%" } else { "$NEBULA_SHOTS" };
    let real = Gate { name: gate.name.clone(), command: gate.command.replace(SHOTS, var) };
    let (mut run, mut full) = run_with(&real, dir, limit, stop, &[("NEBULA_SHOTS", shots.as_os_str())], true).await;
    run.command = gate.command.clone();
    let mut images = vec![];
    let mut sounds = vec![];
    for p in crate::fs::walk(shots) {
        match crate::media::kind(&p).map(|k| k.0) {
            Some("image") => images.push(p),
            Some("audio") => sounds.push(p),
            _ => {}
        }
    }
    images.sort();
    let n = images.len();
    let keep: Vec<usize> = if n <= SHOWN { (0..n).collect() } else { (0..SHOWN).map(|i| i * (n - 1) / (SHOWN - 1)).collect() };
    for (i, p) in images.iter().enumerate() {
        if keep.contains(&i) {
            run.shots.push(p.to_string_lossy().to_string());
        } else {
            let _ = std::fs::remove_file(p);
        }
    }
    let said = full.lines().find(|l| BROKEN.iter().any(|b| l.contains(b))).map(str::trim);
    let why = match said {
        Some(l) => format!("\n(it ran, with errors: {l})"),
        None if n == 0 => "\n(it left no image)".to_string(),
        None => String::new(),
    };
    if run.state == "passed" && !why.is_empty() {
        run.state = "failed".into();
        full.push_str(&why);
        run.output = tail(full.trim(), TAIL);
    }
    run.shots.extend(sounds.iter().take(1).map(|p| p.to_string_lossy().to_string()));
    (run, full)
}

/// Runs a command line in `dir` and waits for its end; `stop` ends it, with everything it started
pub async fn run(gate: &Gate, dir: &Path, limit: Duration, stop: tokio::sync::watch::Receiver<bool>) -> (Run, String) {
    run_with(gate, dir, limit, stop, &[], true).await
}

/// `alone`: nobody is there to see or answer it
pub async fn run_with(gate: &Gate, dir: &Path, limit: Duration, mut stop: tokio::sync::watch::Receiver<bool>, env: &[(&str, &std::ffi::OsStr)], alone: bool) -> (Run, String) {
    let start = Instant::now();
    let mut done = Run { name: gate.name.clone(), command: gate.command.clone(), ..Default::default() };
    let mut cmd = if cfg!(windows) { tokio::process::Command::new("cmd") } else { tokio::process::Command::new("sh") };
    #[cfg(windows)]
    cmd.raw_arg(format!("/D /S /C \"{}\"", gate.command));
    #[cfg(not(windows))]
    cmd.arg("-c").arg(&gate.command);
    cmd.current_dir(dir)
        .envs(crate::env::for_children())
        .envs(env.iter().copied())
        .env("NO_COLOR", "1")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .kill_on_drop(true);
    if alone {
        // programs that would draw or ask know nobody is there
        cmd.env("CI", "1");
    }
    crate::childguard::prepare(&mut cmd);
    #[cfg(unix)]
    cmd.process_group(0);
    let mut child = match cmd.spawn() {
        Ok(c) => c,
        Err(e) => {
            done.state = "failed".into();
            done.output = format!("it could not start: {e}");
            return (done.clone(), done.output);
        }
    };
    crate::childguard::adopt(&child);
    let pid = child.id();
    let text = std::sync::Arc::new(parking_lot::Mutex::new(Vec::<u8>::new()));
    let readers = [reader(child.stdout.take(), text.clone()), reader(child.stderr.take(), text.clone())];
    let (state, note) = tokio::select! {
        r = child.wait() => match r {
            Ok(s) if s.success() => ("passed", String::new()),
            Ok(s) => ("failed", s.code().map(|c| format!("\n(it ended with code {c})")).unwrap_or_else(|| format!("\n({s})"))),
            Err(e) => ("failed", format!("\n({e})")),
        },
        _ = async { while !*stop.borrow() { if stop.changed().await.is_err() { std::future::pending::<()>().await; } } } => ("stopped", String::new()),
        _ = tokio::time::sleep(limit) => ("failed", format!("\n(stopped after {} minutes)", limit.as_secs() / 60)),
    };
    // what it left running holds the output open, and would go on in the worktree
    kill_group(pid);
    for r in readers {
        let abort = r.abort_handle();
        if tokio::time::timeout(Duration::from_secs(2), r).await.is_err() {
            abort.abort();
        }
    }
    let full = plain(&String::from_utf8_lossy(&text.lock())) + &note;
    done.state = state.into();
    done.ms = start.elapsed().as_millis() as f64;
    done.output = tail(full.trim(), TAIL);
    (done, full)
}

fn reader(from: Option<impl AsyncRead + Unpin + Send + 'static>, to: std::sync::Arc<parking_lot::Mutex<Vec<u8>>>) -> tokio::task::JoinHandle<()> {
    tokio::spawn(async move {
        let Some(mut from) = from else { return };
        let mut buf = [0u8; 16 * 1024];
        while let Ok(n) = from.read(&mut buf).await {
            if n == 0 {
                return;
            }
            let mut t = to.lock();
            t.extend_from_slice(&buf[..n]);
            if t.len() > KEEP * 2 {
                let cut = t.len() - KEEP;
                t.drain(..cut);
            }
        }
    })
}

#[cfg_attr(not(any(unix, windows)), allow(unused_variables))]
fn kill_group(pid: Option<u32>) {
    let Some(pid) = pid else { return };
    #[cfg(target_os = "linux")]
    // SAFETY: a signal to the group this process was started as the leader of
    unsafe {
        libc::kill(-(pid as i32), libc::SIGKILL);
    }
    #[cfg(all(unix, not(target_os = "linux")))]
    let _ = std::process::Command::new("kill").args(["-9", &format!("-{pid}")]).stderr(Stdio::null()).status();
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        let _ = std::process::Command::new("taskkill").args(["/T", "/F", "/PID", &pid.to_string()]).creation_flags(0x0800_0000).stdout(Stdio::null()).stderr(Stdio::null()).status();
    }
}

/// What a project seems to need: what prepares a fresh copy of it, its checks, and the files git leaves out that it
/// does not work without
#[derive(Debug, Clone, Serialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct Found {
    pub setup: String,
    pub gates: Vec<Gate>,
    pub copy: Vec<String>,
    /// the command that opens it for the person to try (a game)
    pub play: String,
    /// programs its commands need that are not on this machine
    pub missing: Vec<String>,
}

const NAMES: [&str; 5] = ["Build", "Lint", "Types", "Tests", "Playtest"];

pub fn detect(dir: &Path) -> Found {
    let read = |f: &str| std::fs::read_to_string(dir.join(f)).unwrap_or_default();
    let has = |f: &str| dir.join(f).exists();
    let mut setup: Vec<String> = vec![];
    // name -> command, a later finder never replacing an earlier one
    let mut found: Vec<Gate> = vec![];
    let mut add = |name: &str, command: String| {
        if !found.iter().any(|g| g.name == name) {
            found.push(Gate { name: name.into(), command });
        }
    };

    // recipes the project's people wrote for this come first
    for (file, tool) in [("justfile", "just"), ("Justfile", "just"), (".justfile", "just"), ("Makefile", "make")] {
        let text = read(file);
        let targets: Vec<&str> = text
            .lines()
            .filter(|l| !l.starts_with([' ', '\t', '#', '.', '@', '[']) && !l.contains(":="))
            // a recipe that takes no arguments
            .filter_map(|l| l.split_once(':').map(|(n, _)| n.trim()).filter(|n| !n.is_empty() && !n.contains(char::is_whitespace)))
            .collect();
        for (name, words) in [("Build", ["build", ""]), ("Lint", ["lint", "clippy"]), ("Types", ["typecheck", "types"]), ("Tests", ["test", "tests"])] {
            if let Some(t) = words.iter().find(|w| targets.contains(w)) {
                add(name, format!("{tool} {t}"));
            }
        }
    }
    if has("package.json") {
        let v: Value = serde_json::from_str(&read("package.json")).unwrap_or_default();
        let (pm, install) = if has("bun.lock") || has("bun.lockb") {
            ("bun", "bun install --frozen-lockfile")
        } else if has("pnpm-lock.yaml") {
            ("pnpm", "pnpm install --frozen-lockfile")
        } else if has("yarn.lock") {
            ("yarn", "yarn install --frozen-lockfile")
        } else if has("package-lock.json") {
            ("npm", "npm ci")
        } else {
            ("npm", "npm install")
        };
        let any = ["dependencies", "devDependencies"].iter().any(|k| v[k].as_object().is_some_and(|o| !o.is_empty()));
        if any {
            setup.push(install.into());
        }
        let script = |names: &[&str]| names.iter().find(|n| v["scripts"][**n].as_str().is_some_and(|s| !s.contains("no test specified"))).map(|n| format!("{pm} run {n}"));
        for (name, names) in [("Build", &["build"][..]), ("Lint", &["lint"]), ("Types", &["typecheck", "type-check", "check", "types", "tsc"]), ("Tests", &["test"])] {
            if let Some(c) = script(names) {
                add(name, c);
            }
        }
    }
    if has("Cargo.toml") {
        add("Build", "cargo build".into());
        add("Lint", "cargo clippy --all-targets".into());
        add("Tests", "cargo test".into());
    }
    if has("go.mod") {
        add("Build", "go build ./...".into());
        add("Lint", "go vet ./...".into());
        add("Tests", "go test ./...".into());
    }
    let mut play = String::new();
    let mut missing = vec![];
    if has("project.godot") {
        let godot = ["godot", "godot4"].into_iter().find(|n| crate::claude::find_program(n).is_some());
        if godot.is_none() {
            missing.push("Godot".to_string());
        }
        let godot = godot.unwrap_or("godot");
        // a fresh copy has none of what the editor imports
        setup.push(format!("{godot} --headless --path . --import"));
        if has("addons/gut/gut_cmdln.gd") {
            add("Tests", format!("{godot} --headless --path . -s addons/gut/gut_cmdln.gd -gexit"));
        }
        // ten seconds of it, drawn frame by frame
        add("Playtest", format!("{godot} --path . --fixed-fps 10 --quit-after 100 --write-movie \"{SHOTS}/frame.png\""));
        play = format!("{godot} --path .");
    }
    if let Some(project) = crate::unreal::project(dir) {
        match crate::unreal::engine(&project) {
            Some(root) => {
                let c = crate::unreal::commands(&root, &project);
                if let Some(build) = c.build {
                    add("Build", build);
                    if !crate::unreal::has_compiler() {
                        missing.push("Visual Studio with its C++ tools".to_string());
                    }
                }
                add("Playtest", c.playtest);
                play = c.play;
            }
            None => missing.push(crate::unreal::named(&project)),
        }
    }
    if has("pyproject.toml") || has("requirements.txt") || has("setup.py") {
        let text = read("pyproject.toml") + &read("requirements.txt") + &read("requirements-dev.txt") + &read("setup.cfg");
        let run = if has("uv.lock") {
            setup.push("uv sync".into());
            "uv run "
        } else {
            ""
        };
        if text.contains("ruff") {
            add("Lint", format!("{run}ruff check ."));
        }
        if text.contains("mypy") {
            add("Types", format!("{run}mypy ."));
        } else if text.contains("pyright") {
            add("Types", format!("{run}pyright"));
        }
        if text.contains("pytest") {
            add("Tests", format!("{run}pytest"));
        }
    }
    found.sort_by_key(|g| NAMES.iter().position(|n| *n == g.name));
    let mut copy: Vec<String> = std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .filter(|e| e.path().is_file())
        .map(|e| e.file_name().to_string_lossy().to_string())
        .filter(|n| (n == ".env" || n.starts_with(".env.")) && !n.ends_with(".example") && !n.ends_with(".sample") && !n.ends_with(".template"))
        .collect();
    copy.sort();
    Found { setup: setup.join(" && "), gates: found, copy, play, missing }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn never() -> tokio::sync::watch::Receiver<bool> {
        let (tx, rx) = tokio::sync::watch::channel(false);
        std::mem::forget(tx);
        rx
    }

    fn gate(c: &str) -> Gate {
        Gate { name: "Tests".into(), command: c.into() }
    }

    #[test]
    fn suggestions() {
        let d = tempfile::tempdir().unwrap();
        let w = |f: &str, t: &str| std::fs::write(d.path().join(f), t).unwrap();
        assert_eq!(detect(d.path()), Found::default());
        w("package.json", r#"{"scripts": {"build": "vite build", "check": "svelte-check", "test": "echo \"Error: no test specified\" && exit 1"}, "devDependencies": {"vite": "1"}}"#);
        w("bun.lock", "");
        w(".env", "A=1");
        w(".env.example", "A=");
        let f = detect(d.path());
        assert_eq!(f.setup, "bun install --frozen-lockfile");
        assert_eq!(f.gates.iter().map(|g| (g.name.as_str(), g.command.as_str())).collect::<Vec<_>>(), [("Build", "bun run build"), ("Types", "bun run check")]);
        assert_eq!(f.copy, [".env"]);
        w("Cargo.toml", "");
        w("Justfile", "set shell := [\"sh\"]\n\n# all\ntest: build\n    cargo test\n\nbuild *ARGS:\n    x\n");
        let f = detect(d.path());
        assert_eq!(f.gates.iter().map(|g| g.command.as_str()).collect::<Vec<_>>(), ["bun run build", "cargo clippy --all-targets", "bun run check", "just test"]);
    }

    #[tokio::test]
    async fn works_in_the_workspace() {
        let d = tempfile::tempdir().unwrap();
        // as a workspace is opened: cmd starts elsewhere, without a word, when given Windows' own form of a path
        let ws = crate::opencode::workspace_dir(d.path());
        assert!(!ws.to_string_lossy().starts_with(r"\\?\"), "{}", ws.display());
        let (r, out) = run(&gate("echo here> made.txt"), &ws, Duration::from_secs(20), never()).await;
        assert!(r.state == "passed" && d.path().join("made.txt").is_file(), "{out}");
    }

    #[test]
    fn output_as_text() {
        assert_eq!(plain("\u{1b}[31mred\u{1b}[0m\r\n10%\r90%\rdone\n\u{1b}]0;title\u{7}x"), "red\ndone\nx");
        let long = "ação\n".repeat(3000);
        let t = tail(&long, 100);
        assert!(t.starts_with("…\nação") && t.len() < 110, "{t}");
    }

    #[tokio::test]
    async fn runs_and_stops() {
        let d = tempfile::tempdir().unwrap();
        let (r, _) = run(&gate("echo hi"), d.path(), LIMIT, never()).await;
        assert_eq!((r.state.as_str(), r.output.as_str()), ("passed", "hi"));
        let (r, _) = run(&gate("echo bad && exit 3"), d.path(), LIMIT, never()).await;
        assert_eq!(r.state, "failed");
        assert!(r.output.contains("bad") && r.output.contains("code 3"), "{}", r.output);
        if cfg!(unix) {
            // the sleep it leaves behind does not hold the check
            let at = Instant::now();
            let (r, _) = run(&gate("sleep 60 & echo ok"), d.path(), LIMIT, never()).await;
            assert_eq!(r.state, "passed");
            let (r, _) = run(&gate("sleep 60"), d.path(), Duration::from_millis(200), never()).await;
            assert!(r.state == "failed" && r.output.contains("stopped after"));
            let (tx, rx) = tokio::sync::watch::channel(false);
            tokio::spawn(async move {
                tokio::time::sleep(Duration::from_millis(100)).await;
                let _ = tx.send(true);
            });
            let (r, _) = run(&gate("sleep 60 | cat"), d.path(), LIMIT, rx).await;
            assert_eq!(r.state, "stopped");
            assert!(at.elapsed() < Duration::from_secs(10));
        }
    }

    #[cfg(unix)]
    #[tokio::test]
    async fn captures() {
        let d = tempfile::tempdir().unwrap();
        let shots = d.path().join("the shots");
        std::fs::create_dir_all(&shots).unwrap();
        std::fs::write(shots.join("old.png"), b"x").unwrap();
        let go = |c: &'static str| {
            let (dir, shots) = (d.path().to_path_buf(), shots.clone());
            async move { capture(&gate(c), &dir, &shots, LIMIT, never()).await.0 }
        };
        let r = go("for i in $(seq 10 40); do echo x > \"{shots}/f$i.png\"; done; echo x > \"{shots}/f.wav\"").await;
        assert_eq!(r.state, "passed", "{}", r.output);
        assert!(r.command.contains(SHOTS), "it is shown as it was written");
        let names: Vec<String> = r.shots.iter().map(|p| Path::new(p).file_name().unwrap().to_string_lossy().to_string()).collect();
        assert_eq!(names, ["f10.png", "f16.png", "f22.png", "f28.png", "f34.png", "f40.png", "f.wav"]);
        assert_eq!(std::fs::read_dir(&shots).unwrap().count(), 7, "the rest is gone, and what an earlier run left");
        // a game that ends well and still said it is broken, and one that drew nothing
        let r = go("echo x > \"{shots}/a.png\"; echo 'SCRIPT ERROR: Invalid call'").await;
        assert!(r.state == "failed" && r.output.contains("with errors: SCRIPT ERROR"), "{}", r.output);
        let r = go("true").await;
        assert!(r.state == "failed" && r.output.contains("no image"), "{}", r.output);
    }

    #[test]
    fn lines_that_end_twice() {
        assert_eq!(plain("LogScript: Warning: Accessed None\r\r\nnext\r\n10%\r20%\r\n"), "LogScript: Warning: Accessed None\nnext\n20%\n");
    }

    #[test]
    fn an_unreal_project_without_its_engine() {
        let d = tempfile::tempdir().unwrap();
        std::fs::write(d.path().join("Game.uproject"), "{\"EngineAssociation\": \"0.1\"}").unwrap();
        let f = detect(d.path());
        assert!(f.gates.is_empty() && f.play.is_empty());
        assert_eq!(f.missing, ["Unreal Engine 0.1"]);
    }

    #[test]
    fn a_godot_project() {
        let d = tempfile::tempdir().unwrap();
        std::fs::write(d.path().join("project.godot"), "").unwrap();
        let f = detect(d.path());
        assert_eq!(f.gates.len(), 1);
        assert!(f.gates[0].name == "Playtest" && f.gates[0].command.contains("--write-movie \"{shots}/frame.png\""));
        assert!(f.setup.ends_with("--headless --path . --import") && f.play.ends_with("--path ."));
    }
}
