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
}

/// The most output kept: the end says what broke
pub const KEEP: usize = 200_000;
/// What goes on the card and to the agent
const TAIL: usize = 6_000;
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
            // a line drawn over itself (a progress bar) keeps its last state
            '\r' if it.peek() != Some(&'\n') => {
                let start = out.rfind('\n').map_or(0, |n| n + 1);
                out.truncate(start);
            }
            '\r' => {}
            c => out.push(c),
        }
    }
    out
}

/// Runs a command line in `dir` and waits for its end; `stop` ends it, with everything it started
pub async fn run(gate: &Gate, dir: &Path, limit: Duration, mut stop: tokio::sync::watch::Receiver<bool>) -> (Run, String) {
    let start = Instant::now();
    let mut done = Run { name: gate.name.clone(), command: gate.command.clone(), ..Default::default() };
    let mut cmd = if cfg!(windows) { tokio::process::Command::new("cmd") } else { tokio::process::Command::new("sh") };
    #[cfg(windows)]
    cmd.raw_arg(format!("/D /S /C \"{}\"", gate.command));
    #[cfg(not(windows))]
    cmd.arg("-c").arg(&gate.command);
    cmd.current_dir(dir)
        .envs(crate::env::for_children())
        // programs that would draw or ask know nobody is there
        .env("CI", "1")
        .env("NO_COLOR", "1")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .kill_on_drop(true);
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
}

const NAMES: [&str; 4] = ["Build", "Lint", "Types", "Tests"];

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
    Found { setup: setup.join(" && "), gates: found, copy }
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
}
