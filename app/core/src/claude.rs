//! The Claude engine's process: the bridge in app/claude, which drives the Claude Code installed on this machine
//! through Anthropic's Agent SDK. nebula-core carries the bridge inside itself, writes it to its own folder and runs it
//! with this machine's Node or Bun. Requests and answers are JSON lines on its stdin and stdout; its events have the
//! shape of opencode's (see app/claude/src/translate.ts), so timelines and activities are the same for both engines.
//!
//! nebula never signs in to Claude and never reads its credentials: Claude Code does, as the person already set it up.

use anyhow::{anyhow, bail, Context, Result};
use parking_lot::Mutex;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};
use std::path::PathBuf;
use std::process::Stdio;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::process::{Child, ChildStdin, Command};
use tokio::sync::{mpsc, oneshot};

/// The provider nebula lists Claude Code's models under
pub const PROVIDER: &str = "claude";
/// How the sessions of Claude agents begin: this, then Claude Code's own session id
const PREFIX: &str = "cc_";
const BRIDGE: &str = include_str!(concat!(env!("OUT_DIR"), "/claude-bridge.mjs"));

/// How Claude agents may work: `bypassPermissions` is not among them
pub const MODES: &[&str] = &["default", "acceptEdits", "plan", "auto"];

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase", default)]
pub struct ClaudeSettings {
    pub enabled: bool,
    /// the program to run: "claude", found on PATH and where its installers put it, or a full path
    pub command: String,
    /// how many Claude agents work at the same time; the others wait their turn
    pub agents: usize,
    /// what a new agent may do without asking, one of MODES
    pub mode: String,
}

impl Default for ClaudeSettings {
    fn default() -> Self {
        ClaudeSettings { enabled: true, command: "claude".into(), agents: 2, mode: "default".into() }
    }
}

/// Whether a session (an agent's, its side chat's, a subagent's) is Claude Code's
pub fn is(session: &str) -> bool {
    session.starts_with(PREFIX)
}

/// The session as Claude Code knows it, and the tool call that launched the subagent when it is one's
pub fn parts(session: &str) -> (&str, Option<&str>) {
    let s = session.strip_prefix(PREFIX).unwrap_or(session);
    match s.split_once('.') {
        Some((id, tool)) => (id, Some(tool)),
        None => (s, None),
    }
}

pub fn session_from(uuid: &str) -> String {
    format!("{PREFIX}{uuid}")
}

pub fn new_session() -> String {
    use rand::RngCore;
    let mut b = [0u8; 16];
    rand::rng().fill_bytes(&mut b);
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    let h: String = b.iter().map(|x| format!("{x:02x}")).collect();
    session_from(&format!("{}-{}-{}-{}-{}", &h[..8], &h[8..12], &h[12..16], &h[16..20], &h[20..]))
}

/// A program on PATH, else in the places installers use, which a desktop launch or an SSH command often lacks
pub(crate) fn find_program(name: &str) -> Option<PathBuf> {
    let given = PathBuf::from(name);
    if given.components().count() > 1 {
        return given.is_file().then_some(given);
    }
    let file = if cfg!(windows) { format!("{name}.exe") } else { name.to_string() };
    let mut dirs: Vec<PathBuf> = std::env::var_os("PATH").map(|p| std::env::split_paths(&p).collect()).unwrap_or_default();
    if let Some(home) = std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(PathBuf::from) {
        dirs.extend([".local/bin", ".claude/local", ".bun/bin", ".local/share/mise/shims", ".volta/bin", ".asdf/shims"].iter().map(|d| home.join(d)));
    }
    if cfg!(windows) {
        dirs.extend(std::env::var_os("ProgramFiles").map(|p| PathBuf::from(p).join("nodejs")));
        dirs.extend(std::env::var_os("APPDATA").map(|p| PathBuf::from(p).join("npm")));
        dirs.extend(std::env::var_os("LOCALAPPDATA").map(|p| PathBuf::from(p).join(r"Microsoft\WinGet\Links")));
    } else {
        dirs.extend(["/usr/local/bin", "/opt/homebrew/bin", "/usr/bin"].map(PathBuf::from));
    }
    dirs.iter().map(|d| d.join(&file)).find(|p| p.is_file()).or_else(|| if cfg!(windows) && name == "claude" { from_npm(&dirs) } else { None })
}

/// Claude Code installed with npm on Windows: what npm puts on PATH is a script (claude.cmd), which only a shell can
/// run, and the program is in the package beside it
#[cfg_attr(not(windows), allow(dead_code))]
fn from_npm(dirs: &[PathBuf]) -> Option<PathBuf> {
    dirs.iter().filter(|d| d.join("claude.cmd").is_file()).map(|d| d.join("node_modules/@anthropic-ai/claude-code/bin/claude.exe")).find(|p| p.is_file())
}

type Answer = Result<Value, String>;

pub struct Bridge {
    stdin: tokio::sync::Mutex<ChildStdin>,
    pending: Arc<Mutex<HashMap<u64, oneshot::Sender<Answer>>>>,
    seq: AtomicU64,
    alive: Arc<AtomicBool>,
    /// the sessions it was told about
    pub opened: Mutex<HashSet<String>>,
    _child: Mutex<Child>,
}

impl Bridge {
    /// Starts it. Its events go to `events`; when it ends, the last one is `claude.ended`, with what it said.
    pub fn start(settings: &ClaudeSettings, events: mpsc::UnboundedSender<Value>) -> Result<Bridge> {
        if BRIDGE.is_empty() {
            bail!("this build of nebula has no Claude engine (app/claude was not bundled before building)");
        }
        let claude = find_program(&settings.command).ok_or_else(|| anyhow!("Claude Code is not installed on this machine ({} was not found)", settings.command))?;
        let runtime = find_program("node").or_else(|| find_program("bun")).ok_or_else(|| anyhow!("Claude agents need Node.js 18 or newer, or Bun, on this machine"))?;
        let dir = crate::state::config_dir().join("engines");
        let script = dir.join(format!("claude-{}.mjs", crate::harness::patch_hash(BRIDGE)));
        // written every time: what runs is what this build carries, whatever was there
        crate::catalog::write_atomic(&script, BRIDGE.as_bytes()).context("writing nebula's Claude engine")?;
        let mut cmd = Command::new(runtime);
        cmd.arg(&script)
            .envs(crate::env::for_children())
            .env("NEBULA_CLAUDE", claude)
            .env("NEBULA_VERSION", env!("CARGO_PKG_VERSION"))
            .env("NEBULA_CLAUDE_AGENTS", settings.agents.max(1).to_string())
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .kill_on_drop(true);
        crate::childguard::prepare(&mut cmd);
        let mut child = cmd.spawn().context("cannot start nebula's Claude engine")?;
        crate::childguard::adopt(&child);
        let stdin = child.stdin.take().ok_or_else(|| anyhow!("no stdin"))?;
        let stdout = child.stdout.take().ok_or_else(|| anyhow!("no stdout"))?;
        let stderr = child.stderr.take().ok_or_else(|| anyhow!("no stderr"))?;
        let said = Arc::new(Mutex::new(String::new()));
        {
            let said = said.clone();
            tokio::spawn(async move {
                let mut lines = BufReader::new(stderr).lines();
                while let Ok(Some(line)) = lines.next_line().await {
                    tracing::debug!(target: "claude", "{line}");
                    *said.lock() = line;
                }
            });
        }
        let pending: Arc<Mutex<HashMap<u64, oneshot::Sender<Answer>>>> = Default::default();
        let alive = Arc::new(AtomicBool::new(true));
        {
            let (pending, alive) = (pending.clone(), alive.clone());
            tokio::spawn(async move {
                let mut lines = BufReader::new(stdout).lines();
                while let Ok(Some(line)) = lines.next_line().await {
                    let Ok(mut m) = serde_json::from_str::<Value>(&line) else { continue };
                    if let Some(ev) = m.get_mut("event").map(Value::take) {
                        let _ = events.send(ev);
                    } else if let Some(tx) = m.get("id").and_then(Value::as_u64).and_then(|id| pending.lock().remove(&id)) {
                        let _ = tx.send(match m.get("error").and_then(Value::as_str) {
                            Some(e) => Err(e.to_string()),
                            None => Ok(m["result"].take()),
                        });
                    }
                }
                alive.store(false, Ordering::SeqCst);
                pending.lock().clear();
                let _ = events.send(json!({"type": "claude.ended", "data": {"error": *said.lock()}}));
            });
        }
        Ok(Bridge { stdin: tokio::sync::Mutex::new(stdin), pending, seq: AtomicU64::new(0), alive, opened: Default::default(), _child: Mutex::new(child) })
    }

    pub fn alive(&self) -> bool {
        self.alive.load(Ordering::SeqCst)
    }

    pub async fn call(&self, method: &str, params: Value) -> Result<Value> {
        let id = self.seq.fetch_add(1, Ordering::SeqCst);
        let (tx, rx) = oneshot::channel();
        self.pending.lock().insert(id, tx);
        let line = json!({"id": id, "method": method, "params": params}).to_string() + "\n";
        let sent = {
            let mut w = self.stdin.lock().await;
            w.write_all(line.as_bytes()).await
        };
        if sent.is_err() || !self.alive() {
            self.pending.lock().remove(&id);
            bail!("nebula's Claude engine has ended");
        }
        rx.await.map_err(|_| anyhow!("nebula's Claude engine ended"))?.map_err(|e| anyhow!(e))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn installed_with_npm() {
        let d = tempfile::tempdir().unwrap();
        let (other, npm) = (d.path().join("other"), d.path().join("npm"));
        let bin = npm.join("node_modules/@anthropic-ai/claude-code/bin");
        std::fs::create_dir_all(&other).unwrap();
        std::fs::create_dir_all(&bin).unwrap();
        std::fs::write(bin.join("claude.exe"), "").unwrap();
        // the package without its command on PATH is not an install
        assert_eq!(from_npm(&[other.clone(), npm.clone()]), None);
        std::fs::write(npm.join("claude.cmd"), "").unwrap();
        assert_eq!(from_npm(&[other, npm]), Some(bin.join("claude.exe")));
    }

    #[test]
    fn sessions() {
        let s = new_session();
        assert!(is(&s) && !is("ses_1"));
        let (id, sub) = parts(&s);
        assert_eq!((id.len(), id.as_bytes()[14], sub), (36, b'4', None));
        assert_eq!(parts("cc_abc.toolu_1"), ("abc", Some("toolu_1")));
        assert_ne!(new_session(), s);
    }

    #[test]
    fn settings_default_to_asking() {
        let s: ClaudeSettings = serde_json::from_str("{}").unwrap();
        assert_eq!((s.agents, s.mode.as_str(), s.enabled), (2, "default", true));
        assert!(!MODES.contains(&"bypassPermissions"));
    }
}
