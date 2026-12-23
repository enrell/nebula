//! The harness of one open workspace (a `Project`): its opencode server, and nebula's agents in it. The `Hub` holds the
//! open ones and what they share; it is what the UI calls and listens to, and what the agents reach through the MCP
//! tools (`mcp::Host`).

mod asks;
mod engines;
mod hub;
mod modes;
mod providers;
mod rewind;
mod tasks;
pub use providers::Connector;
use modes::{instructions_in, max_agents};
pub use hub::Hub;
use hub::Shared;

use crate::board::Board;
use crate::catalog::Catalog;
use crate::claude;
use crate::engine::{self, Engine};
use crate::opencode::{Client, Launch, ModelRef, Server};
use crate::playbooks::{self, Playbook};
use crate::state::{Agent, PlaybookRun, Settings, Step, WorkspaceState};
use crate::timeline::{self, session_of, Activity, Timeline};
use anyhow::{anyhow, bail, Context, Result};
use parking_lot::Mutex;
use base64::Engine as _;
use serde::Serialize;
use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::Duration;
use tokio::sync::{broadcast, mpsc, watch};

/// The UI's palette has this many agent colors
pub const PALETTE: usize = 8;

/// How long opencode lets a call to nebula's tools take: a request for a key waits for the person
const MCP_TIMEOUT: u64 = 180_000;

fn goal_instructions(goal: &str) -> String {
    format!("Your goal in this workspace, set by the examiner: {goal}")
}

fn side_instructions(letter: &str, name: &str) -> String {
    format!("You are a side chat about the work of agent {letter} ({name}) in this workspace. The examiner asks you about it; each question comes with that agent's current context. Answer from that context and the workspace's files; do not change files, run commands that change anything, or message the agent.")
}

/// The connectors whose every use asks first
fn asks_first(c: &[Connector]) -> Vec<String> {
    c.iter().filter(|c| c.ask).map(|c| c.id.clone()).collect()
}

fn workspace_name(dir: &Path) -> String {
    dir.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default()
}

fn now_ms() -> f64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as f64).unwrap_or(0.0)
}

struct Ws {
    dir: PathBuf,
    state: WorkspaceState,
    catalog: Catalog,
    timelines: HashMap<String, Timeline>,
    activity: HashMap<String, Activity>,
    /// session -> its model ({id, providerID}) and title, from opencode
    sessions: HashMap<String, Value>,
    skills: Vec<Value>,
    models: Vec<Value>,
    default_model: Value,
    playbooks: Vec<Playbook>,
    version: String,
    url: String,
    status: String,
    /// why opencode is not running, when it is not
    error: Option<String>,
    /// the subagents the agents launched (opencode's child sessions), by their own session
    children: HashMap<String, Sub>,
    /// work the agents left running in the background (shell commands, mostly), by job id, with its agent as "root"
    jobs: HashMap<String, Value>,
    /// how full a session's context is, as last told
    contexts: HashMap<String, Value>,
}

/// A subagent: a child session an agent (or another subagent) launched with opencode's subagent tool
#[derive(Clone, Debug, Serialize)]
#[serde(rename_all = "camelCase")]
struct Sub {
    session: String,
    parent: String,
    title: String,
    /// the kind of agent opencode ran it as (General, Explore, ...)
    agent: String,
    description: String,
    /// running | completed | failed | cancelled
    status: String,
    started: f64,
    completed: Option<f64>,
    /// a side chat, not a subagent: not listed with them
    #[serde(skip)]
    side: bool,
    /// Claude Code's name for the task it runs as, to stop it
    #[serde(skip)]
    task: String,
}

impl Sub {
    fn from_session(info: &Value, parent: &str) -> Sub {
        let st = |k: &str| info.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let done = info.pointer("/time/idle").and_then(Value::as_f64).is_some() || info.get("outcome").is_some();
        Sub {
            session: st("id"),
            parent: parent.to_string(),
            title: st("title"),
            agent: st("agent"),
            description: String::new(),
            status: if done { info.get("outcome").and_then(Value::as_str).map(|o| if o == "succeeded" { "completed" } else { o }).unwrap_or("completed").to_string() } else { "running".into() },
            started: info.pointer("/time/created").and_then(Value::as_f64).unwrap_or_else(now_ms),
            completed: info.pointer("/time/idle").and_then(Value::as_f64),
            side: false,
            task: String::new(),
        }
    }
}

/// What a background command shown (or listed) as running really is, from what opencode knows of its shell. `alive` is
/// whether another opencode runs it, for a shell this one does not know.
fn settle(job: &mut Value, shell: Option<&Value>, alive: bool) {
    let status = match shell.and_then(|s| s.get("status")).and_then(Value::as_str) {
        Some("running") => "running",
        Some("exited") => "completed",
        Some("killed") => "cancelled",
        Some(_) => "error",
        None if alive => {
            job["elsewhere"] = json!(true);
            "running"
        }
        // it ended, and nobody can say when or how
        None => "ended",
    };
    job["status"] = json!(status);
    if let Some(t) = shell.and_then(|s| s.pointer("/time/completed")) {
        job["time"]["completed"] = t.clone();
    }
}

impl Ws {
    /// the agent a session belongs to: itself, or the agent whose subagent (at any depth) it is
    fn root_of(&self, session: &str) -> Option<String> {
        let mut at = session.to_string();
        for _ in 0..16 {
            if self.state.agent(&at).is_some() {
                return Some(at);
            }
            at = self.children.get(&at)?.parent.clone();
        }
        None
    }

    fn dir_of(&self, session: &str) -> PathBuf {
        let own = self.root_of(session).and_then(|r| self.state.agent(&r)).map(|a| a.dir.as_str()).unwrap_or_default();
        if own.is_empty() { self.dir.clone() } else { PathBuf::from(own) }
    }

    fn subagents_of(&self, agent: &str) -> Vec<Value> {
        let mut subs: Vec<&Sub> = self.children.values().filter(|s| !s.side && self.root_of(&s.session).as_deref() == Some(agent)).collect();
        subs.sort_by(|a, b| a.started.total_cmp(&b.started));
        subs.iter()
            .map(|s| {
                let mut v = serde_json::to_value(s).unwrap_or_default();
                v["activity"] = serde_json::to_value(self.activity.get(&s.session).cloned().unwrap_or_else(Activity::idle)).unwrap_or_default();
                v
            })
            .collect()
    }
}

struct Inner {
    /// what every open workspace shares: settings, events, the Claude engine
    sh: Arc<Shared>,
    dir: PathBuf,
    ws: Mutex<Option<Ws>>,
    client: Mutex<Option<Client>>,
    server: tokio::sync::Mutex<Option<Server>>,
    generation: AtomicU64,
    /// one of state::MODES: what it is for
    mode: Mutex<String>,
    /// the terminals opened in it, which end with it
    terms: Mutex<Vec<String>>,
    /// the connectors its opencode was given, by id
    connected: Mutex<HashMap<String, Value>>,
    /// opencode said its models changed, and they are about to be read again
    relisting: std::sync::atomic::AtomicBool,
    board: Mutex<Board>,
    /// what nebula runs for each task now, and how to stop it
    steps: Mutex<HashMap<u32, (u64, watch::Sender<bool>)>>,
    /// what the person is running to see it (a task's number, 0 the project itself), and how to end it
    playing: Mutex<HashMap<u32, watch::Sender<bool>>>,
    /// how many times each agent began to work: the end of a turn is told apart from the start of the next
    turns: Mutex<HashMap<String, u64>>,
    /// what the agents' messages made of the files, by folder
    histories: Mutex<HashMap<PathBuf, Arc<crate::history::History>>>,
}

/// Where and as what an agent of the board works
struct Place {
    /// the task's worktree (None: the workspace)
    dir: Option<PathBuf>,
    task: u32,
    role: String,
    /// Claude's permission mode
    mode: String,
    /// opencode's permission rules for its session
    rules: Value,
}

/// One open workspace
#[derive(Clone)]
pub struct Project(Arc<Inner>);

/// The agent a background job belongs to, and whether it runs on another engine than opencode: an Antigravity agent's side
/// chat is opencode's
fn engine_job(j: &Value) -> (String, bool) {
    (j["root"].as_str().unwrap_or_default().to_string(), j["sessionID"].as_str().is_some_and(engine::bridged))
}

impl Project {
    fn new(sh: Arc<Shared>, dir: PathBuf) -> Project {
        Project(Arc::new(Inner {
            sh,
            dir,
            ws: Mutex::new(None),
            client: Mutex::new(None),
            server: tokio::sync::Mutex::new(None),
            generation: AtomicU64::new(0),
            mode: Mutex::new("investigation".into()),
            terms: Mutex::new(vec![]),
            connected: Mutex::new(HashMap::new()),
            relisting: Default::default(),
            board: Mutex::new(Board::default()),
            steps: Mutex::new(HashMap::new()),
            playing: Mutex::new(HashMap::new()),
            turns: Mutex::new(HashMap::new()),
            histories: Mutex::new(HashMap::new()),
        }))
    }

    fn emit(&self, ty: &str, mut payload: Value) {
        payload["type"] = json!(ty);
        // the UI shows one workspace at a time, and only the agents' states of the others
        payload["dir"] = json!(self.0.dir);
        let _ = self.0.sh.tx.send(payload);
    }

    pub fn toast(&self, level: &str, text: impl Into<String>) {
        self.emit("toast", json!({"level": level, "text": text.into()}));
    }

    fn client(&self) -> Result<Client> {
        self.0.client.lock().clone().ok_or_else(|| if self.0.ws.lock().is_some() { anyhow!("opencode is not running in this workspace") } else { anyhow!("no workspace is open") })
    }

    fn with_ws<T>(&self, f: impl FnOnce(&mut Ws) -> Result<T>) -> Result<T> {
        let mut g = self.0.ws.lock();
        let ws = g.as_mut().ok_or_else(|| anyhow!("no workspace is open"))?;
        f(ws)
    }

    fn save_state(ws: &Ws) {
        if let Err(e) = ws.state.save(&ws.dir) {
            tracing::warn!("cannot save the workspace state: {e:#}");
        }
    }

    fn agent_view(ws: &Ws, a: &Agent) -> Value {
        let mut v = serde_json::to_value(a).unwrap_or_default();
        v["activity"] = serde_json::to_value(ws.activity.get(&a.session).cloned().unwrap_or_else(Activity::idle)).unwrap_or_default();
        v["model"] = ws.sessions.get(&a.session).and_then(|s| s.get("model").cloned()).unwrap_or(Value::Null);
        v["engine"] = json!(Engine::of(&a.session).map(Engine::id).unwrap_or("opencode"));
        v["context"] = ws.contexts.get(&a.session).cloned().unwrap_or(Value::Null);
        v["subagents"] = Value::Array(ws.subagents_of(&a.session));
        let mut jobs: Vec<Value> = ws.jobs.values().filter(|j| j["root"] == json!(a.session)).cloned().collect();
        jobs.sort_by(|x, y| x.pointer("/time/started").and_then(Value::as_f64).unwrap_or(0.0).total_cmp(&y.pointer("/time/started").and_then(Value::as_f64).unwrap_or(0.0)));
        v["jobs"] = Value::Array(jobs);
        v
    }

    fn emit_agent(&self, session: &str) {
        let v = {
            let g = self.0.ws.lock();
            let Some(ws) = g.as_ref() else { return };
            // what its last step still sends after it was archived does not bring it back to the window
            let Some(a) = ws.state.agent(session).filter(|a| !a.archived) else { return };
            Self::agent_view(ws, a)
        };
        self.emit("agent", json!({"agent": v}));
    }

    fn emit_catalog(&self) {
        let v = {
            let g = self.0.ws.lock();
            let Some(ws) = g.as_ref() else { return };
            json!({"entries": ws.catalog.entries, "seen": ws.state.seen})
        };
        self.emit("catalog", v);
    }

    fn snapshot(&self) -> Value {
        self.0.sh.snapshot()
    }

    /// Its line in the list of open workspaces: its agents and their states
    fn brief(&self) -> Option<Value> {
        let g = self.0.ws.lock();
        let ws = g.as_ref()?;
        let agents: Vec<Value> = ws.state.agents.iter().filter(|a| !a.archived).map(|a| Self::agent_view(ws, a)).collect();
        Some(json!({"dir": ws.dir, "name": workspace_name(&ws.dir), "mode": ws.state.mode(), "server": {"version": ws.version, "status": ws.status, "error": ws.error}, "agents": agents, "board": self.board_counts()}))
    }

    /// All the UI shows of it
    fn view(&self, others: Vec<Value>) -> Option<Value> {
        let g = self.0.ws.lock();
        g.as_ref().map(|ws| {
            let agents: Vec<Value> = ws.state.agents.iter().filter(|a| !a.archived).map(|a| Self::agent_view(ws, a)).collect();
            json!({
                "dir": ws.dir,
                "name": workspace_name(&ws.dir),
                "mode": ws.state.mode(),
                "game": if ws.state.mode() == "games" && crate::unreal::project(&ws.dir).is_some() { "unreal" } else { "" },
                "server": {"version": ws.version, "url": ws.url, "status": ws.status, "error": ws.error},
                "agents": agents,
                "catalog": ws.catalog.entries,
                "seen": ws.state.seen,
                "kinds": crate::catalog::KINDS.iter().map(|(k, h)| json!({"kind": k, "help": h})).collect::<Vec<_>>(),
                "playbooks": ws.playbooks.iter().filter(|p| p.modes.is_empty() || p.modes.iter().any(|m| m == ws.state.mode())).collect::<Vec<_>>(),
                "skills": ws.skills.iter().map(|s| json!({"id": s.get("id"), "name": s.get("name"), "description": s.get("description")})).collect::<Vec<_>>(),
                "models": ws.models.iter().filter(|m| m.get("enabled").and_then(Value::as_bool).unwrap_or(true)).map(|m| json!({
                    "id": m.get("modelID").or_else(|| m.get("id")), "providerID": m.get("providerID"), "name": m.get("name"),
                    "free": m.get("cost").and_then(Value::as_array).is_some_and(|c| c.iter().all(|t| t.get("input").and_then(Value::as_f64) == Some(0.0) && t.get("output").and_then(Value::as_f64) == Some(0.0))),
                    "context": m.pointer("/limit/context"),
                    "output": m.pointer("/limit/output"),
                    // whether it reads images, and its efforts (opencode's variants: low, high, max…)
                    // null when the model does not say: nebula then lets the image go and opencode decides
                    "image": m.pointer("/capabilities/input").and_then(Value::as_array).map(|i| i.iter().any(|x| x == "image")),
                    "tools": m.pointer("/capabilities/tools"),
                    // dollars per million tokens, at the price of a short prompt
                    "cost": m.pointer("/cost/0").map(|c| json!({"input": c.get("input"), "output": c.get("output"), "cacheRead": c.pointer("/cache/read")})),
                    "variants": m.get("variants").and_then(Value::as_array).map(|v| v.iter().filter_map(|x| x.get("id").cloned()).collect::<Vec<_>>()).unwrap_or_default(),
                })).chain(others).collect::<Vec<_>>(),
                "defaultModel": ws.default_model,
                "board": self.board_view(),
            })
        })
    }

    /// One method the UI calls about this workspace, or about nebula itself
    pub async fn call(&self, method: &str, p: Value) -> Result<Value> {
        let s = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        if let Some(r) = self.engine_call(method, &p).await {
            return r;
        }
        if let Some(r) = self.provider_call(method, &p).await {
            return r;
        }
        match method {
            "app.snapshot" => Ok(self.snapshot()),
            _ if method.starts_with("board.") => self.board_call(method, &p).await,
            "settings.set" => {
                let next: Settings = serde_json::from_value(p.get("settings").cloned().unwrap_or_default()).context("settings")?;
                for (e, mode) in Engine::ALL.map(|e| (e, next.engine(e).mode)) {
                    if !e.takes_mode(&mode) {
                        bail!("unknown mode {mode:?}");
                    }
                }
                for (i, c) in next.connectors.iter().enumerate() {
                    c.check()?;
                    if next.connectors[..i].iter().any(|x| x.id == c.id) {
                        bail!("two connectors are named {}", c.id);
                    }
                }
                next.save()?;
                let was = std::mem::replace(&mut *self.0.sh.settings.lock(), next.clone());
                for e in Engine::ALL {
                    let (was, next) = (was.engine(e), next.engine(e));
                    if was.enabled != next.enabled || was.command != next.command {
                        self.0.sh.stop_engine(e).await;
                        for p in self.0.sh.projects() {
                            tokio::spawn(async move { p.engine_lists(e).await });
                        }
                    } else if was.agents != next.agents {
                        if let Some(b) = self.0.sh.running(e).await {
                            let _ = b.call("limit", json!({"agents": next.agents})).await;
                        }
                    }
                }
                if was.board.parallel != next.board.parallel {
                    self.0.sh.projects().iter().for_each(Project::wake_board);
                }
                if was.connectors != next.connectors {
                    let restart = asks_first(&was.connectors) != asks_first(&next.connectors);
                    for p in self.0.sh.projects() {
                        tokio::spawn(async move { p.connectors_changed(restart).await });
                    }
                }
                Ok(self.snapshot())
            }
            "mcp.status" => self.connector_status().await,
            // the opencode of this workspace started again, after it failed or ended
            "server.restart" => {
                self.revive().await?;
                Ok(self.snapshot())
            }
            // the folders of this machine, to choose a workspace on it
            "fs.list" => crate::fs::list(&s("dir"), p.get("hidden").and_then(Value::as_bool).unwrap_or(false)),
            // the workspace's files (the Files tool): never outside the workspace
            "files.entries" => crate::fs::entries(&self.ws_dir()?, &s("dir")),
            "files.read" => crate::fs::read(&self.ws_dir()?, &s("path")),
            "files.find" => crate::fs::find(&self.ws_dir()?, &s("query"), 50),
            // images, videos, sounds and 3D models of the workspace, or of the worktree of one of the board's agents or tasks
            "media.list" => crate::media::list(&self.ws_dir()?, 600),
            "media.find" => {
                let paths: Vec<String> = p.get("paths").and_then(Value::as_array).map(|l| l.iter().filter_map(Value::as_str).map(str::to_string).collect()).unwrap_or_default();
                crate::media::find(&self.media_root(&p)?, &paths)
            }
            "media.read" => crate::media::read(&self.media_root(&p)?, &s("path"), p.get("at").and_then(Value::as_u64).unwrap_or(0)),
            // terminals in the workspace
            "term.open" => {
                let dir = self.ws_dir()?;
                let hub = self.clone();
                let n = |k: &str, d: u16| p.get(k).and_then(Value::as_u64).map(|v| v as u16).unwrap_or(d);
                let id = self.0.sh.terms.open(&dir, n("cols", 100), n("rows", 30), Arc::new(move |id: &str, data: Option<&[u8]>| match data {
                    Some(b) => hub.emit("term", json!({"id": id, "data": base64::engine::general_purpose::STANDARD.encode(b)})),
                    None => hub.emit("term", json!({"id": id, "exit": true})),
                }))?;
                self.0.terms.lock().push(id.clone());
                Ok(json!({"id": id}))
            }
            "term.write" => {
                self.0.sh.terms.write(&s("id"), s("data").as_bytes())?;
                Ok(json!(true))
            }
            "term.resize" => {
                let n = |k: &str| p.get(k).and_then(Value::as_u64).unwrap_or(0) as u16;
                self.0.sh.terms.resize(&s("id"), n("cols"), n("rows"))?;
                Ok(json!(true))
            }
            "term.close" => {
                self.0.sh.terms.close(&s("id"));
                Ok(json!(true))
            }
            "chat.open" => self.side_chat(&s("session")).await,
            "automations.list" => {
                let now = now_ms();
                let all = crate::automations::load();
                Ok(json!({"automations": all.iter().map(|a| {
                    let mut v = serde_json::to_value(a).unwrap_or_default();
                    v["nextRun"] = json!(a.next_run(now));
                    v
                }).collect::<Vec<_>>()}))
            }
            "automations.put" => {
                let mut a: crate::automations::Automation = serde_json::from_value(p.get("automation").cloned().unwrap_or_default()).context("automation")?;
                if a.id.is_empty() {
                    a.id = format!("auto-{}", random_id());
                    a.created = now_ms();
                    a.by = "examiner".into();
                }
                if a.workspace.is_empty() {
                    a.workspace = self.ws_dir()?.to_string_lossy().to_string();
                }
                a.check()?;
                let mut all = crate::automations::load();
                match all.iter_mut().find(|x| x.id == a.id) {
                    Some(x) => {
                        let runs = std::mem::take(&mut x.runs);
                        *x = a.clone();
                        x.runs = runs;
                    }
                    None => all.push(a.clone()),
                }
                crate::automations::save(&all)?;
                self.emit("automations", json!({}));
                Ok(json!({"id": a.id}))
            }
            "automations.remove" => {
                let id = s("id");
                let mut all = crate::automations::load();
                all.retain(|a| a.id != id);
                crate::automations::save(&all)?;
                self.emit("automations", json!({}));
                Ok(json!(true))
            }
            "automations.run" => {
                let id = s("id");
                let a = crate::automations::load().into_iter().find(|a| a.id == id).ok_or_else(|| anyhow!("no automation {id}"))?;
                self.run_automation(&a).await
            }
            // the agents archived in this workspace, newest first, for Settings > Session history
            "agents.archived" => self.with_ws(|ws| {
                let mut v: Vec<&Agent> = ws.state.agents.iter().filter(|a| a.archived).collect();
                v.sort_by(|a, b| b.created.total_cmp(&a.created));
                Ok(json!({"agents": v.iter().map(|a| json!({"session": a.session, "letter": a.letter, "name": a.name, "goal": a.goal, "summary": a.summary, "created": a.created})).collect::<Vec<_>>()}))
            }),
            "prs.list" => self.pull_requests().await,
            "prs.diff" => {
                let dir = self.ws_dir().unwrap_or_else(|_| crate::fs::home());
                let n = p.get("number").and_then(Value::as_u64).unwrap_or(0).to_string();
                // a pull request of another repository (Code Review): -R owner/name
                let repo = s("repo");
                let out = if s("tool") == "glab" {
                    crate::cli::run("glab", &["mr", "diff", &n], Some(&dir), 30).await?
                } else if !repo.is_empty() {
                    crate::cli::run("gh", &["pr", "diff", &n, "-R", &repo], None, 30).await?
                } else {
                    crate::cli::run("gh", &["pr", "diff", &n], Some(&dir), 30).await?
                };
                if !out.ok {
                    bail!("{}", out.stderr.trim());
                }
                Ok(json!({"text": out.stdout}))
            }
            "review.requested" => self.review_requested().await,
            "connectors.status" => Ok(self.connectors(&s("only")).await),
            "fs.mkdir" => Ok(json!({ "path": crate::fs::mkdir(&s("dir"), &s("name"))? })),
            "agent.create" => self.create_agent(&p).await,
            // a background job stopped: the command it runs is interrupted
            "job.cancel" => self.stop_job(&s("id")).await,
            // what a background shell command printed: from `cursor` on, or its last `tail` bytes
            "job.output" => {
                let dir = self.ws_dir()?;
                let shell = s("shell");
                let (root, engine) = self.with_ws(|ws| Ok(ws.jobs.values().find(|j| j["shellID"] == json!(shell)).map(engine_job).unwrap_or_default()))?;
                if engine {
                    return self.engine_output(&root, &shell, &p).await;
                }
                let c = self.client()?;
                let cursor = match p.get("cursor").and_then(Value::as_u64) {
                    Some(at) => at,
                    None => {
                        let size = c.shell_output(&dir, &shell, 0, 1).await?.get("size").and_then(Value::as_u64).unwrap_or(0);
                        size.saturating_sub(p.get("tail").and_then(Value::as_u64).unwrap_or(65_536))
                    }
                };
                c.shell_output(&dir, &shell, cursor, 262_144).await
            }
            // opencode's commands for the workspace, for the composer's / menu
            "commands.list" => {
                let dir = self.ws_dir()?;
                let list = self.client()?.commands(&dir).await?;
                Ok(json!(list.iter().map(|c| json!({"name": c.get("name"), "description": c.get("description")})).collect::<Vec<_>>()))
            }
            // how full an agent's context is, and what fills it
            "agent.context" => {
                let session = s("session");
                let c = self.client()?.context(&session).await?;
                self.with_ws(|ws| {
                    ws.contexts.insert(session, c.clone());
                    Ok(())
                })?;
                Ok(c)
            }
            // the conversation so far replaced by a summary of it
            "agent.compact" => {
                self.client()?.compact(&s("session")).await?;
                Ok(json!(true))
            }
            "engine.refresh" => {
                self.engine_lists(Engine::by_provider(&s("engine")).ok_or_else(|| anyhow!("which engine?"))?).await;
                Ok(self.snapshot())
            }
            // opencode's sessions that are not agents here yet, to resume one: this folder's, or all of them
            "sessions.browse" => {
                let flag = |k: &str| p.get(k).and_then(Value::as_bool).unwrap_or(false);
                self.browse_sessions(flag("all"), &s("query"), flag("archived"), p.get("limit").and_then(Value::as_u64).unwrap_or(100) as usize).await
            }
            // a session archived in opencode (out of its lists), or brought back
            "sessions.archive" => {
                self.client()?.archive(&s("session"), p.get("archived").and_then(Value::as_bool).unwrap_or(true)).await?;
                Ok(json!(true))
            }
            // an opencode session made an agent of this workspace (moved here first when it is in another folder)
            "agent.adopt" => self.adopt_session(&s("session")).await,
            "agent.update" => {
                let session = s("session");
                self.with_ws(|ws| {
                    let a = ws.state.agent_mut(&session).ok_or_else(|| anyhow!("no agent {session}"))?;
                    if let Some(n) = p.get("name").and_then(Value::as_str).filter(|n| !n.trim().is_empty()) {
                        a.name = n.trim().to_string();
                    }
                    if let Some(g) = p.get("goal").and_then(Value::as_str) {
                        a.goal = g.trim().to_string();
                    }
                    Self::save_state(ws);
                    Ok(())
                })?;
                let (goal, title) = self.with_ws(|ws| Ok(ws.state.agent(&session).map(|a| (a.goal.clone(), format!("{} · {}", a.letter, a.name))).unwrap_or_default()))?;
                let _ = self.rename(&session, &title).await;
                if !goal.is_empty() {
                    let _ = self.instruct(&session, "nebula-goal", &goal_instructions(&goal), "nebula").await;
                }
                self.emit_agent(&session);
                Ok(json!(true))
            }
            "agent.archive" => {
                let session = s("session");
                // archived=false brings an archived agent back (the UI's Undo)
                let archive = p.get("archived").and_then(Value::as_bool).unwrap_or(true);
                self.with_ws(|ws| {
                    let most = max_agents(ws.state.mode());
                    let counted = ws.state.agent(&session).is_some_and(|a| a.task == 0);
                    if !archive && counted && ws.state.open_agents() >= most {
                        bail!("{most} agents are open: archive one first");
                    }
                    let a = ws.state.agent_mut(&session).ok_or_else(|| anyhow!("no agent {session}"))?;
                    a.archived = archive;
                    Self::save_state(ws);
                    Ok(())
                })?;
                if !archive {
                    let _ = self.ensure_timeline(&session).await;
                    self.emit_agent(&session);
                    return Ok(json!(true));
                }
                if engine::bridged(&session) {
                    let _ = self.engine_interrupt(&session).await;
                    self.engine_close(&session).await;
                } else {
                    let _ = self.client()?.interrupt(&session).await;
                }
                self.emit("agent.removed", json!({"session": session}));
                Ok(json!(true))
            }
            "agent.timeline" => {
                let session = s("session");
                self.ensure_timeline(&session).await?;
                self.with_ws(|ws| Ok(json!({"items": ws.timelines.get(&session).map(|t| t.items.clone()).unwrap_or_default()})))
            }
            "agent.prompt" => self.prompt(&p).await,
            "agent.rewind" => self.rewind(&p).await,
            "agent.unrewind" => self.unrewind(&s("session")).await,
            "agent.interrupt" => {
                self.client()?.interrupt(&s("session")).await?;
                Ok(json!(true))
            }
            // what it is waiting for (a command, a subagent) goes on in the background, and so does the agent
            "agent.background" => {
                self.client()?.background(&s("session")).await?;
                Ok(json!(true))
            }
            "agent.model" => {
                let session = s("session");
                let m: ModelRef = serde_json::from_value(p.get("model").cloned().unwrap_or_default()).context("model")?;
                self.client()?.set_model(&session, &m).await?;
                self.with_ws(|ws| {
                    ws.sessions.entry(session.clone()).or_insert_with(|| json!({}))["model"] = serde_json::to_value(&m)?;
                    Ok(())
                })?;
                self.emit_agent(&session);
                Ok(json!(true))
            }
            "agent.skill" => {
                let (session, skill) = (s("session"), s("skill"));
                self.client()?.activate_skill(&session, &skill).await?;
                self.with_ws(|ws| {
                    if let Some(a) = ws.state.agent_mut(&session) {
                        if !a.skills.contains(&skill) {
                            a.skills.push(skill.clone());
                        }
                    }
                    Self::save_state(ws);
                    Ok(())
                })?;
                self.emit_agent(&session);
                Ok(json!(true))
            }
            "agent.permission" => {
                let session = s("session");
                let decision = match s("decision").as_str() {
                    d @ ("once" | "always" | "reject") => d.to_string(),
                    other => bail!("unknown decision {other:?}"),
                };
                // a question with options (a form of opencode's)
                if s("request").starts_with("frm_") {
                    let answers = p.get("answers").filter(|_| decision != "reject");
                    self.client()?.answer_form(&session, &s("request"), answers).await?;
                    return Ok(json!(true));
                }
                self.client()?.reply_permission(&session, &s("request"), &decision).await?;
                Ok(json!(true))
            }
            "agent.diff" => {
                let session = s("session");
                let files = self.client()?.diff(&session).await?;
                let reviewed = self.with_ws(|ws| Ok(ws.state.reviewed.get(&session).cloned().unwrap_or_default()))?;
                let out: Vec<Value> = files
                    .into_iter()
                    .map(|mut f| {
                        let hash = patch_hash(f.get("patch").and_then(Value::as_str).unwrap_or_default());
                        let file = f.get("file").and_then(Value::as_str).unwrap_or_default().to_string();
                        f["hash"] = json!(hash);
                        f["reviewed"] = json!(reviewed.get(&file) == Some(&hash));
                        f
                    })
                    .collect();
                Ok(json!({"files": out}))
            }
            "review.mark" => {
                let (session, file, hash) = (s("session"), s("file"), s("hash"));
                let on = p.get("reviewed").and_then(Value::as_bool).unwrap_or(true);
                self.with_ws(|ws| {
                    let r = ws.state.reviewed.entry(session.clone()).or_default();
                    if on {
                        r.insert(file, hash);
                    } else {
                        r.remove(&file);
                    }
                    Self::save_state(ws);
                    Ok(())
                })?;
                self.emit("review", json!({"session": session}));
                Ok(json!(true))
            }
            "playbook.start" => self.start_playbook(&s("session"), &s("id")).await,
            "playbook.step" => {
                let step = p.get("step").and_then(Value::as_u64).unwrap_or(0) as usize;
                self.playbook_step(&s("session"), step, &s("state"), "by the examiner").map_err(|e| anyhow!(e))?;
                Ok(json!(true))
            }
            "playbook.clear" => {
                let session = s("session");
                self.with_ws(|ws| {
                    if let Some(a) = ws.state.agent_mut(&session) {
                        a.playbook = None;
                    }
                    Self::save_state(ws);
                    Ok(())
                })?;
                self.emit_agent(&session);
                Ok(json!(true))
            }
            "catalog.put" => {
                let fields = p.get("fields").and_then(Value::as_object).cloned().unwrap_or_default();
                let e = self.with_ws(|ws| {
                    let e = ws.catalog.put(&s("kind"), &s("key"), fields, "examiner")?;
                    ws.state.seen.insert(format!("{}/{}", e.kind, e.key), e.revision);
                    ws.catalog.save(&ws.dir)?;
                    Self::save_state(ws);
                    Ok(e)
                })?;
                self.emit_catalog();
                Ok(serde_json::to_value(e)?)
            }
            "catalog.remove" => {
                let removed = self.with_ws(|ws| {
                    let r = ws.catalog.remove(&s("kind"), &s("key"));
                    ws.catalog.save(&ws.dir)?;
                    Ok(r)
                })?;
                self.emit_catalog();
                Ok(json!(removed))
            }
            "catalog.seen" => {
                self.with_ws(|ws| {
                    for e in &ws.catalog.entries {
                        ws.state.seen.insert(format!("{}/{}", e.kind, e.key), e.revision);
                    }
                    Self::save_state(ws);
                    Ok(())
                })?;
                self.emit_catalog();
                Ok(json!(true))
            }
            "skills.refresh" => {
                self.refresh_lists().await;
                Ok(self.snapshot())
            }
            _ => bail!("unknown method {method}"),
        }
    }

    async fn refresh_lists(&self) {
        let Ok(c) = self.client() else { return };
        let Ok(dir) = self.with_ws(|ws| Ok(ws.dir.clone())) else { return };
        let skills = c.skills(&dir).await.unwrap_or_default();
        let models = c.models(&dir).await.unwrap_or_default();
        let default_model = c.default_model(&dir).await.unwrap_or(Value::Null);
        let _ = self.with_ws(|ws| {
            ws.skills = skills;
            ws.models = models;
            ws.default_model = default_model;
            Ok(())
        });
    }

    async fn connectors_changed(&self, restart: bool) {
        // what asks first is in the configuration opencode starts with
        if restart && self.client().is_ok() && matches!(*self.0.sh.settings.lock(), Settings { opencode: Launch::Spawn { .. }, .. }) {
            let busy = self.with_ws(|ws| Ok(ws.activity.iter().any(|(s, a)| !engine::bridged(s) && a.state != "idle") || ws.jobs.values().any(|j| j["status"] == "running"))).unwrap_or(false);
            if busy {
                self.toast("warn", format!("{}: opencode has agents at work, so its connectors ask first only once it starts again", workspace_name(&self.0.dir)));
            } else if let Err(e) = self.revive().await {
                self.toast("error", format!("opencode did not start again: {e:#}"));
            }
        }
        self.sync_connectors().await;
        self.sync_engine_connectors().await;
        self.emit("connectors", json!({}));
    }

    /// Starts (or attaches to) the opencode of this workspace
    async fn start_server(&self) -> Result<Server> {
        let launch = self.0.sh.settings.lock().opencode.clone();
        let mcp = self.mcp_url();
        let ask = asks_first(&self.0.sh.settings.lock().connectors);
        let mut config = if mcp.is_empty() { json!({}) } else { json!({"mcp": {"servers": {"nebula": {"type": "remote", "url": mcp, "timeout": {"execution": MCP_TIMEOUT}}}}}) };
        if !ask.is_empty() {
            config["permissions"] = json!(ask.iter().map(|id| json!({"action": format!("{id}_*"), "resource": "*", "effect": "ask"})).collect::<Vec<_>>());
        }
        let server = Server::start(&launch, &self.0.dir, &config).await?;
        if matches!(launch, Launch::Attach { .. }) && !mcp.is_empty() {
            // a server nebula did not start gets nebula's MCP server through the API
            if let Err(e) = server.client.put(&format!("/api/experimental/mcp/nebula?{}", crate::opencode::at(&self.0.dir)), &json!({"config": config["mcp"]["servers"]["nebula"]})).await {
                tracing::warn!("cannot add nebula's MCP server to the running opencode: {e:#}");
            }
        }
        Ok(server)
    }

    /// `from`: the mode the person is in, for a folder that never had one
    async fn open(&self, from: &str) -> Result<()> {
        let dir = self.0.dir.clone();
        let mut state = WorkspaceState::load(&dir);
        let catalog = Catalog::load(&dir);
        *self.0.board.lock() = Board::load(&dir, &modes::data_dir().join("worktrees"));
        self.settle_mode(&mut state, !catalog.entries.is_empty(), from);
        let generation = self.0.generation.fetch_add(1, Ordering::SeqCst) + 1;
        self.emit("server", json!({"status": "starting"}));
        let (server, error) = match self.start_server().await {
            Ok(s) => (Some(s), None),
            Err(e) => {
                let why = format!("{e:#}");
                self.emit("server", json!({"status": "failed", "error": why}));
                // Claude's agents and Antigravity's need no opencode: the workspace opens for them
                if self.other_engine().is_none() {
                    return Err(e);
                }
                (None, Some(why))
            }
        };
        let client = server.as_ref().map(|s| s.client.clone());
        let user_playbooks = crate::state::config_dir().join("playbooks");
        let playbooks = playbooks::all(Some(&user_playbooks), &dir);
        // agents whose session is gone (deleted in opencode) are archived
        let mut sessions = HashMap::new();
        for a in state.agents.iter_mut().filter(|a| !a.archived) {
            if engine::bridged(&a.session) {
                sessions.insert(a.session.clone(), json!({"model": a.model}));
                continue;
            }
            let Some(c) = &client else { continue };
            match c.session(&a.session).await {
                Ok(info) => {
                    sessions.insert(a.session.clone(), info);
                }
                Err(e) if e.to_string().contains("404") => a.archived = true,
                Err(_) => {}
            }
        }
        // the subagents the agents launched before: opencode's child sessions in this folder, at any depth
        let mut children: HashMap<String, Sub> = HashMap::new();
        let all = match &client {
            Some(c) => c.sessions(&dir).await.unwrap_or_default(),
            None => vec![],
        };
        {
            let parents: HashMap<String, String> = all
                .iter()
                .filter_map(|s| Some((s.get("id")?.as_str()?.to_string(), s.get("parentID")?.as_str()?.to_string())))
                .collect();
            let agents: std::collections::HashSet<String> = state.agents.iter().filter(|a| !a.archived).map(|a| a.session.clone()).collect();
            for s in &all {
                let (Some(id), Some(parent)) = (s.get("id").and_then(Value::as_str), s.get("parentID").and_then(Value::as_str)) else { continue };
                let mut at = parent.to_string();
                let mut ours = false;
                for _ in 0..16 {
                    if agents.contains(&at) {
                        ours = true;
                        break;
                    }
                    match parents.get(&at) {
                        Some(p) => at = p.clone(),
                        None => break,
                    }
                }
                if ours {
                    children.insert(id.to_string(), Sub::from_session(s, parent));
                }
            }
        }
        for a in state.agents.iter().filter(|a| !a.archived) {
            if let Some(side) = &a.side {
                let mut sub = Sub::from_session(&json!({"id": side, "title": "Side chat", "agent": "side"}), &a.session);
                sub.side = true;
                children.insert(side.clone(), sub);
            }
        }
        {
            let mut s = self.0.sh.settings.lock();
            s.remember(&dir, &self.mode());
            let _ = s.save();
        }
        *self.0.ws.lock() = Some(Ws {
            dir: dir.clone(),
            state,
            catalog,
            timelines: HashMap::new(),
            activity: HashMap::new(),
            sessions,
            skills: vec![],
            models: vec![],
            default_model: Value::Null,
            playbooks,
            version: server.as_ref().map(|s| s.version.clone()).unwrap_or_default(),
            url: client.as_ref().map(|c| c.base().to_string()).unwrap_or_default(),
            status: if server.is_some() { "running" } else { "failed" }.into(),
            error,
            children,
            jobs: HashMap::new(),
            contexts: HashMap::new(),
        });
        *self.0.client.lock() = client.clone();
        *self.0.server.lock().await = server;
        {
            let hub = self.clone();
            tokio::spawn(async move { hub.sync_connectors().await });
        }
        self.files_watched();
        self.refresh_lists().await;
        // what the agents left running before, when the opencode is one that went on without nebula
        self.sync_background().await;
        // opencode loads skills in the background: an empty first list is asked again
        if client.is_some() && self.with_ws(|ws| Ok(ws.skills.is_empty())).unwrap_or(false) {
            let hub = self.clone();
            tokio::spawn(async move {
                for wait in [300, 1000, 3000] {
                    tokio::time::sleep(Duration::from_millis(wait)).await;
                    if hub.0.generation.load(Ordering::SeqCst) != generation {
                        return;
                    }
                    hub.refresh_lists().await;
                    if !hub.with_ws(|ws| Ok(ws.skills.is_empty())).unwrap_or(true) {
                        hub.emit("lists", json!({"snapshot": hub.snapshot()}));
                        return;
                    }
                }
            });
        }
        let open: Vec<String> = self.with_ws(|ws| Ok(ws.state.agents.iter().filter(|a| !a.archived).map(|a| a.session.clone()).collect()))?;
        for s in &open {
            let _ = self.ensure_timeline(s).await;
        }
        if let Some(client) = client {
            let hub = self.clone();
            tokio::spawn(async move { hub.event_loop(client, generation).await });
        }
        let hub = self.clone();
        for e in Engine::ALL {
            let hub = hub.clone();
            tokio::spawn(async move { hub.engine_lists(e).await });
        }
        Ok(())
    }

    /// The opencode of this workspace started again, after it ended or never started. The other engines' agents are not
    /// touched.
    async fn revive(&self) -> Result<()> {
        let dir = self.ws_dir()?;
        let generation = self.0.generation.fetch_add(1, Ordering::SeqCst) + 1;
        *self.0.client.lock() = None;
        if let Some(mut s) = self.0.server.lock().await.take() {
            s.stop().await;
        }
        self.set_status("starting", None);
        let server = match self.start_server().await {
            Ok(s) => s,
            Err(e) => {
                self.set_status("failed", Some(format!("{e:#}")));
                return Err(e);
            }
        };
        let client = server.client.clone();
        // what opencode was doing ended with it: its agents and their conversations are read again
        let agents: Vec<String> = self.with_ws(|ws| {
            ws.version = server.version.clone();
            ws.url = client.base().to_string();
            ws.timelines.retain(|s, _| engine::bridged(s));
            ws.activity.retain(|s, _| engine::bridged(s));
            Ok(ws.state.agents.iter().filter(|a| !a.archived && !engine::bridged(&a.session)).map(|a| a.session.clone()).collect())
        })?;
        *self.0.client.lock() = Some(client.clone());
        *self.0.server.lock().await = Some(server);
        self.0.connected.lock().clear();
        self.sync_connectors().await;
        self.refresh_lists().await;
        for s in &agents {
            if let Ok(info) = client.session(s).await {
                self.with_ws(|ws| {
                    ws.sessions.insert(s.clone(), info);
                    Ok(())
                })?;
            }
            let _ = self.ensure_timeline(s).await;
        }
        self.sync_background().await;
        let hub = self.clone();
        tokio::spawn(async move { hub.event_loop(client, generation).await });
        self.set_status("running", None);
        self.emit("lists", json!({"snapshot": self.snapshot()}));
        for s in agents {
            self.emit("timeline.reset", json!({"session": s}));
        }
        self.task_recover(true).await;
        tracing::debug!("opencode runs again in {}", dir.display());
        Ok(())
    }

    async fn close(&self) {
        self.0.generation.fetch_add(1, Ordering::SeqCst);
        self.stop_steps();
        for t in std::mem::take(&mut *self.0.terms.lock()) {
            self.0.sh.terms.close(&t);
        }
        // what runs its Claude and Antigravity agents; their conversations stay with those programs
        let on_others: Vec<String> = self
            .with_ws(|ws| Ok(ws.state.agents.iter().flat_map(|a| [Some(a.session.clone()), a.side.clone()]).flatten().filter(|s| engine::bridged(s)).collect()))
            .unwrap_or_default();
        for s in on_others {
            self.engine_close(&s).await;
        }
        if let Some(ws) = self.0.ws.lock().take() {
            Self::save_state(&ws);
        }
        *self.0.client.lock() = None;
        if let Some(mut s) = self.0.server.lock().await.take() {
            s.stop().await;
        }
    }

    async fn ensure_timeline(&self, session: &str) -> Result<()> {
        if self.with_ws(|ws| Ok(ws.timelines.contains_key(session)))? {
            return Ok(());
        }
        if engine::bridged(session) {
            return self.engine_timeline(session).await;
        }
        let c = self.client()?;
        // asked first: a session that stops meanwhile stored how its calls ended
        let working = c.active().await.map_or(true, |a| a.contains(session));
        let mut msgs = c.messages(session).await?;
        // it went back to before one of them, and no message was sent since: they are there until then
        let revert = c.session(session).await.ok().and_then(|i| i.pointer("/revert/messageID").and_then(Value::as_str).map(str::to_string));
        if let Some(at) = revert.and_then(|id| msgs.iter().position(|m| m["id"] == json!(id))) {
            msgs.truncate(at);
        }
        let mut t = Timeline::from_messages(&msgs);
        t.settle_stored(&msgs, working);
        // what is still waiting in the session's inbox shows too, marked as queued
        for item in c.inbox(session).await.unwrap_or_default() {
            t.apply(&json!({"type": "session.inbox.enqueued", "data": {"sessionID": session, "item": item}}));
        }
        self.with_ws(|ws| {
            ws.timelines.entry(session.to_string()).or_insert(t);
            ws.activity.entry(session.to_string()).or_insert_with(Activity::idle);
            Ok(())
        })
    }

    async fn event_loop(&self, client: Client, generation: u64) {
        let mut backoff = Duration::from_millis(400);
        let mut first = true;
        loop {
            if self.0.generation.load(Ordering::SeqCst) != generation {
                return;
            }
            if !first {
                // events were missed while the stream was down: the timelines start again from the stored messages
                let sessions: Vec<String> = self.with_ws(|ws| Ok(ws.timelines.keys().filter(|s| !engine::bridged(s)).cloned().collect())).unwrap_or_default();
                let _ = self.with_ws(|ws| {
                    ws.timelines.retain(|s, _| engine::bridged(s));
                    Ok(())
                });
                for s in sessions {
                    let _ = self.ensure_timeline(&s).await;
                    self.emit("timeline.reset", json!({"session": s}));
                }
            }
            first = false;
            let (tx, mut rx) = mpsc::channel::<Value>(4096);
            let c = client.clone();
            let reader = tokio::spawn(async move { c.events(tx).await });
            self.set_status("running", None);
            while let Some(ev) = rx.recv().await {
                if self.0.generation.load(Ordering::SeqCst) != generation {
                    reader.abort();
                    return;
                }
                self.on_event(&ev);
                // what ended while nobody listened sent its event to nobody
                if ev.get("type").and_then(Value::as_str) == Some("server.connected") {
                    let hub = self.clone();
                    tokio::spawn(async move {
                        hub.sync_background().await;
                        hub.task_recover(false).await;
                    });
                }
                backoff = Duration::from_millis(400);
            }
            let why = reader.await.ok().and_then(|r| r.err()).map(|e| format!("{e:#}"));
            if self.0.generation.load(Ordering::SeqCst) != generation {
                return;
            }
            // the opencode nebula started has ended: it starts again, unless it ends as soon as it starts
            let ended = {
                let mut g = self.0.server.lock().await;
                g.as_mut().and_then(|s| s.ended().map(|why| (why, s.uptime())))
            };
            if let Some((why, up)) = ended {
                if self.0.generation.load(Ordering::SeqCst) != generation {
                    return;
                }
                if up < Duration::from_secs(20) {
                    self.set_status("failed", Some(format!("opencode ended: {why}")));
                    return;
                }
                tracing::warn!("opencode ended ({why}); starting it again");
                self.toast("warn", format!("opencode ended ({why}). Starting it again."));
                self.set_status("reconnecting", Some(format!("opencode ended: {why}")));
                self.0.sh.restart.lock().push(self.clone());
                self.0.sh.restart_wake.notify_one();
                return;
            }
            self.set_status("reconnecting", why);
            tokio::time::sleep(backoff).await;
            backoff = (backoff * 2).min(Duration::from_secs(8));
        }
    }

    fn set_status(&self, status: &str, error: Option<String>) {
        let changed = self
            .with_ws(|ws| {
                let c = ws.status != status;
                ws.status = status.into();
                ws.error = error.clone();
                Ok(c)
            })
            .unwrap_or(false);
        if changed {
            self.emit("server", json!({"status": status, "error": error}));
        }
    }

    /// One event from the opencode server
    pub fn on_event(&self, ev: &Value) {
        let ty = ev.get("type").and_then(Value::as_str).unwrap_or_default();
        // a provider connected here or in another program: its models are read again, once for a burst of events
        if matches!(ty, "model.updated" | "provider.updated" | "integration.updated") && !self.0.relisting.swap(true, Ordering::SeqCst) {
            let hub = self.clone();
            tokio::spawn(async move {
                tokio::time::sleep(Duration::from_millis(700)).await;
                hub.0.relisting.store(false, Ordering::SeqCst);
                hub.relist().await;
            });
            return;
        }
        // subagents: a child session of an agent (or of one of its subagents) is followed like the agent itself
        if ty == "session.created" || ty == "experimental.job.updated" {
            if let Some(root) = self.track_subagent(ty, ev) {
                self.emit_agent(&root);
            }
            if ty == "experimental.job.updated" {
                return;
            }
        }
        let Some(session) = session_of(ev) else {
            if matches!(ty, "skill.updated" | "model.updated" | "provider.updated" | "config.updated") {
                let hub = self.clone();
                tokio::spawn(async move {
                    hub.refresh_lists().await;
                    hub.emit("lists", json!({"snapshot": hub.snapshot()}));
                });
            }
            return;
        };
        let (changes, activity_changed) = {
            let mut g = self.0.ws.lock();
            let Some(ws) = g.as_mut() else { return };
            if ws.state.agent(&session).is_none() {
                // a subagent: its timeline and state, shown under its agent
                if ws.children.contains_key(&session) {
                    ws.timelines.entry(session.clone()).or_default();
                    let changes = ws.timelines.get_mut(&session).map(|t| t.apply(ev)).unwrap_or_default();
                    let act = ws.activity.entry(session.clone()).or_insert_with(Activity::idle).apply(ev);
                    let root = ws.root_of(&session);
                    drop(g);
                    if !changes.is_empty() {
                        self.emit("timeline", json!({"session": session, "changes": changes}));
                    }
                    if let Some(root) = root.filter(|_| act) {
                        self.emit_agent(&root);
                    }
                }
                return;
            }
            let mut changes = ws.timelines.get_mut(&session).map(|t| t.apply(ev)).unwrap_or_default();
            if ty == "session.execution.started" && engine::bridged(&session) {
                changes.extend(ws.timelines.get_mut(&session).map(|t| t.deliver_all()).unwrap_or_default());
            }
            let mut act = ws.activity.entry(session.clone()).or_insert_with(Activity::idle).apply(ev);
            if ty == "session.tool.called" {
                let now = ws.timelines.get(&session).and_then(|t| t.items.iter().rev().find(|i| i.kind == "tool")).and_then(|i| i.title.clone().or_else(|| i.name.clone()));
                act |= ws.activity.get_mut(&session).is_some_and(|a| std::mem::replace(&mut a.doing, now.clone()) != now);
            }
            if ty == "session.model.selected" {
                if let Some(m) = ev.pointer("/data/model") {
                    ws.sessions.entry(session.clone()).or_insert_with(|| json!({}))["model"] = m.clone();
                }
            }
            (changes, act)
        };
        if !changes.is_empty() {
            self.emit("timeline", json!({"session": session, "changes": changes}));
        }
        if matches!(ty, "session.execution.succeeded" | "session.execution.interrupted" | "session.execution.failed") {
            self.end_turn(&session, ty);
            self.files_after(&session);
            self.task_turn(&session, ty);
        } else if ty == "session.execution.started" {
            self.files_again(&session);
        }
        if activity_changed || ty == "session.model.selected" {
            self.emit_agent(&session);
        }
        if matches!(ty, "session.execution.succeeded" | "session.execution.failed" | "session.execution.interrupted") {
            self.answered(&session);
        }
    }

    /// A subagent started (a child session) or changed state (opencode's job); the agent it belongs to
    fn track_subagent(&self, ty: &str, ev: &Value) -> Option<String> {
        let mut g = self.0.ws.lock();
        let ws = g.as_mut()?;
        if ty == "session.created" {
            let d = ev.get("data")?;
            let parent = d.get("parentID").and_then(Value::as_str)?;
            let id = d.get("sessionID").and_then(Value::as_str)?;
            ws.root_of(parent)?;
            let mut sub = Sub::from_session(&json!({"id": id, "title": d.get("title"), "agent": d.get("agent")}), parent);
            sub.status = "running".into();
            sub.started = now_ms();
            ws.children.entry(id.to_string()).or_insert(sub);
            ws.timelines.entry(id.to_string()).or_default();
            if let Some(m) = d.get("model") {
                ws.sessions.insert(id.to_string(), json!({"model": m}));
            }
            return ws.root_of(id);
        }
        let info = ev.pointer("/data/info")?;
        if info.get("kind").and_then(Value::as_str) != Some("subagent") {
            return Self::track_job(ws, info);
        }
        let parent = info.get("sessionID").and_then(Value::as_str)?;
        let id = info.get("childSessionID").or_else(|| info.get("id")).and_then(Value::as_str)?;
        ws.root_of(parent)?;
        let st = |k: &str| info.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let sub = ws.children.entry(id.to_string()).or_insert_with(|| Sub::from_session(&json!({"id": id}), parent));
        sub.parent = parent.to_string();
        if engine::bridged(id) {
            sub.task = info.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
        }
        for (field, key) in [(&mut sub.title, "title"), (&mut sub.agent, "agent"), (&mut sub.description, "description"), (&mut sub.status, "status")] {
            let v = st(key);
            if !v.is_empty() {
                *field = v;
            }
        }
        if let Some(t) = info.pointer("/time/started").and_then(Value::as_f64) {
            sub.started = t;
        }
        sub.completed = info.pointer("/time/completed").and_then(Value::as_f64);
        ws.timelines.entry(id.to_string()).or_default();
        ws.root_of(id)
    }

    /// A background job (a shell command, an image…) of one of the agents or of their subagents: kept under its agent
    fn track_job(ws: &mut Ws, info: &Value) -> Option<String> {
        let id = info.get("id").and_then(Value::as_str)?;
        let owner = info.get("sessionID").and_then(Value::as_str)?;
        let root = ws.root_of(owner)?;
        let mut j = info.clone();
        j["root"] = json!(root);
        ws.jobs.insert(id.to_string(), j);
        // finished ones are kept for a while, the newest twenty per agent
        let mut done: Vec<(f64, String)> = ws
            .jobs
            .iter()
            .filter(|(_, j)| j["root"] == json!(root) && j["status"] != "running")
            .map(|(k, j)| (j.pointer("/time/started").and_then(Value::as_f64).unwrap_or(0.0), k.clone()))
            .collect();
        done.sort_by(|a, b| b.0.total_cmp(&a.0));
        for (_, k) in done.into_iter().skip(20) {
            ws.jobs.remove(&k);
        }
        Some(root)
    }

    /// Puts the background work nebula shows as running in step with opencode. Its end is told once, by an event, and is
    /// missed when the connection is down at that moment; and opencode keeps on disk as "running", for ever, the
    /// commands of an opencode that died. So what is shown as running is what is, not what was last heard.
    pub async fn sync_background(&self) {
        let Ok(c) = self.client() else { return };
        let generation = self.0.generation.load(Ordering::SeqCst);
        // what was running before asking: anything newer is not in the answers yet, and is left alone
        let Ok((dir, shown, subs)) = self.with_ws(|ws| {
            let shown: HashMap<String, Value> = ws.jobs.iter().filter(|(_, j)| j["status"] == "running" && !engine_job(j).1).map(|(k, j)| (k.clone(), j.clone())).collect();
            let subs: Vec<String> = ws.children.values().filter(|s| !s.side && s.status == "running" && !engine::bridged(&s.session)).map(|s| s.session.clone()).collect();
            Ok((ws.dir.clone(), shown, subs))
        }) else {
            return;
        };
        let mut found: Vec<Value> = vec![];
        if let Ok(list) = c.jobs().await {
            let listed: HashSet<&str> = list.iter().filter_map(|j| j.get("id").and_then(Value::as_str)).collect();
            let gone = shown.iter().filter(|(id, _)| !listed.contains(id.as_str())).map(|(_, j)| j);
            for j in list.iter().chain(gone) {
                let st = |k: &str| j.get(k).and_then(Value::as_str).unwrap_or_default();
                let owner = st("sessionID").to_string();
                if st("kind") == "subagent" || !self.with_ws(|ws| Ok(ws.root_of(&owner).is_some())).unwrap_or(false) {
                    continue;
                }
                let known = shown.contains_key(st("id"));
                let is_listed = listed.contains(st("id"));
                let mut j = j.clone();
                if st("kind") == "shell" {
                    let Ok(shell) = c.shell(&dir, st("shellID")).await else { continue };
                    settle(&mut j, shell.as_ref(), is_listed && crate::orphan::find(&owner, st("command")).is_some());
                } else if !is_listed {
                    settle(&mut j, None, false);
                }
                // one that ended before nebula showed it is of no interest: opencode never forgets those
                if known || j["status"] == "running" {
                    found.push(j);
                }
            }
        }
        let mut ended: Vec<(String, Sub)> = vec![];
        if !subs.is_empty() {
            if let Ok(active) = c.active().await {
                for id in subs.iter().filter(|s| !active.contains(*s)) {
                    if let Ok(info) = c.session(id).await {
                        ended.push((id.clone(), Sub::from_session(&info, "")));
                    }
                }
            }
        }
        if self.0.generation.load(Ordering::SeqCst) != generation {
            return;
        }
        let mut changed: HashSet<String> = HashSet::new();
        let _ = self.with_ws(|ws| {
            for j in &found {
                let id = j["id"].as_str().unwrap_or_default();
                let now = ws.jobs.get(id);
                // an event that came meanwhile knows better
                if now.is_some_and(|n| n["status"] != "running") || (now.is_none() && shown.contains_key(id)) {
                    continue;
                }
                if now.is_none_or(|n| n["status"] != j["status"] || n["elsewhere"] != j["elsewhere"]) {
                    changed.extend(Self::track_job(ws, j));
                }
            }
            for (id, info) in ended {
                let Some(sub) = ws.children.get_mut(&id).filter(|s| s.status == "running") else { continue };
                // it has no outcome when its opencode died with it
                sub.status = if info.status == "running" { "cancelled".into() } else { info.status };
                sub.completed = info.completed.or(Some(sub.started));
                changed.extend(ws.root_of(&id));
            }
            Ok(())
        });
        for root in changed {
            self.emit_agent(&root);
        }
    }

    /// Whether it has something running in the background
    fn has_background(&self) -> bool {
        self.with_ws(|ws| Ok(ws.jobs.values().any(|j| j["status"] == "running") || ws.children.values().any(|s| !s.side && s.status == "running"))).unwrap_or(false)
    }

    /// Stops a background job, and answers how it ended: `{status}`, "ended" when there was nothing left to stop.
    /// opencode answers a cancel the same whether it stopped something or not, so the job is looked at afterwards.
    async fn stop_job(&self, id: &str) -> Result<Value> {
        let (root, engine) = self.with_ws(|ws| Ok(ws.jobs.get(id).map(engine_job).unwrap_or_default()))?;
        if engine {
            return self.engine_stop_job(&root, id).await;
        }
        let c = self.client()?;
        let status = || self.with_ws(|ws| Ok(ws.jobs.get(id).cloned())).ok().flatten();
        // the state first: a job that already ended is not reported as stopped
        self.sync_background().await;
        let job = status().ok_or_else(|| anyhow!("no background job {id}"))?;
        if job["status"] == "running" {
            if job["elsewhere"] == true {
                let st = |k: &str| job[k].as_str().unwrap_or_default().to_string();
                if !crate::orphan::stop(&st("sessionID"), &st("command")).await {
                    bail!("the command did not stop");
                }
                let mut j = job.clone();
                j["status"] = json!("cancelled");
                j["time"]["completed"] = json!(now_ms());
                let root = self.with_ws(|ws| Ok(Self::track_job(ws, &j)))?;
                if let Some(root) = root {
                    self.emit_agent(&root);
                }
            } else {
                c.cancel_job(id).await?;
                for _ in 0..10 {
                    if status().is_none_or(|j| j["status"] != "running") {
                        break;
                    }
                    tokio::time::sleep(Duration::from_millis(200)).await;
                    self.sync_background().await;
                }
            }
        }
        match status() {
            Some(j) if j["status"] == "running" => bail!("opencode did not stop it"),
            Some(j) => Ok(json!({"status": j["status"]})),
            None => Ok(json!({"status": "ended"})),
        }
    }

    /// One run: an agent opened in the automation's workspace with its task, recorded in its runs
    async fn run_automation(&self, a: &crate::automations::Automation) -> Result<Value> {
        if !self.is_at(Path::new(&a.workspace)) {
            bail!("{} runs in {}: open that workspace first", a.name, a.workspace);
        }
        let made = self.create_agent(&json!({"name": a.name, "goal": format!("Automation: {}", a.name), "prompt": a.prompt})).await;
        let (agent, error) = match &made {
            Ok(v) => (v.get("session").and_then(Value::as_str).and_then(|s| self.with_ws(|ws| Ok(ws.state.agent(s).map(|x| x.letter.clone()))).ok().flatten()).unwrap_or_default(), String::new()),
            Err(e) => (String::new(), format!("{e:#}")),
        };
        let mut all = crate::automations::load();
        if let Some(x) = all.iter_mut().find(|x| x.id == a.id) {
            x.runs.push(crate::automations::Run { time: now_ms(), agent: agent.clone(), error: error.clone() });
            let keep = x.runs.len().saturating_sub(20);
            x.runs.drain(..keep);
        }
        crate::automations::save(&all)?;
        self.emit("automations", json!({}));
        if !error.is_empty() {
            self.toast("error", format!("Automation {} could not run: {error}", a.name));
            bail!("{error}");
        }
        self.toast("info", format!("Automation {} started agent {agent}", a.name));
        made
    }

    /// Whether it is the workspace of a folder, however that folder is written
    fn is_at(&self, dir: &Path) -> bool {
        self.0.dir == dir || crate::fs::real(dir).is_ok_and(|d| crate::fs::real(&self.0.dir).is_ok_and(|x| x == d))
    }

    fn ws_dir(&self) -> Result<PathBuf> {
        self.with_ws(|ws| Ok(ws.dir.clone()))
    }

    /// The folder an agent works in: the workspace, or the worktree of its task
    fn dir_of(&self, session: &str) -> Result<PathBuf> {
        self.with_ws(|ws| Ok(ws.dir_of(session)))
    }

    /// Where a file the window shows is: an agent's folder, a task's worktree, else the workspace
    fn media_root(&self, p: &Value) -> Result<PathBuf> {
        match p.get("task").and_then(Value::as_u64) {
            Some(n) => self.task_root(n as u32),
            None => self.dir_of(p.get("session").and_then(Value::as_str).unwrap_or_default()),
        }
    }

    /// A folder of this workspace's opencode that is not the workspace itself gets the same servers
    async fn equip(&self, dir: &Path) -> Result<()> {
        let c = self.client()?;
        let q = crate::opencode::at(dir);
        let mut servers: Vec<(String, Value)> = self.0.connected.lock().iter().map(|(k, v)| (k.clone(), v.clone())).collect();
        // with the tools of the mode it is in now, which may not be the one its opencode was started in
        servers.push(("nebula".into(), json!({"type": "remote", "url": self.mcp_url(), "timeout": {"execution": MCP_TIMEOUT}})));
        for (id, config) in servers {
            c.put(&format!("/api/experimental/mcp/{id}?{q}"), &json!({"config": config})).await.with_context(|| format!("connecting {id}"))?;
        }
        Ok(())
    }

    /// The agent's side chat: an opencode session with the agent's context, for questions that leave the agent alone.
    /// Made once per agent, kept with it.
    async fn side_chat(&self, agent: &str) -> Result<Value> {
        let (dir, existing, letter, name) = self.with_ws(|ws| {
            let a = ws.state.agent(agent).ok_or_else(|| anyhow!("no agent {agent}"))?;
            Ok((ws.dir.clone(), a.side.clone(), a.letter.clone(), a.name.clone()))
        })?;
        // Antigravity's own would write files: its agents' side chats run on opencode, or on Claude without one
        let on_claude = match Engine::of(agent) {
            Some(e) if e.can_only_read() => true,
            Some(_) => existing.as_deref().is_some_and(engine::bridged) || (self.client().is_err() && self.0.sh.settings.lock().claude.enabled),
            None => false,
        };
        if on_claude {
            let side = existing.unwrap_or_else(|| Engine::Claude.new_session());
            self.with_ws(|ws| {
                if let Some(a) = ws.state.agent_mut(agent) {
                    a.side = Some(side.clone());
                }
                Self::save_state(ws);
                Ok(())
            })?;
            self.register_side(agent, &side);
            return Ok(json!({"session": side}));
        }
        let c = self.client()?;
        if let Some(side) = existing {
            if c.session(&side).await.is_ok() {
                self.register_side(agent, &side);
                return Ok(json!({"session": side}));
            }
        }
        let model = self.with_ws(|ws| Ok(ws.sessions.get(agent).and_then(|s| s.get("model")).cloned()))?;
        let model = model.and_then(|m| serde_json::from_value::<ModelRef>(m).ok()).filter(|m| Engine::by_provider(&m.provider_id).is_none());
        let info = c.create_session(&dir, model.as_ref(), json!({"nebula": {"side": agent}}), Value::Null).await?;
        let side = info.get("id").and_then(Value::as_str).ok_or_else(|| anyhow!("opencode returned no session id"))?.to_string();
        let _ = c.rename(&side, &format!("{letter} · side chat")).await;
        let how = side_instructions(&letter, &name);
        if c.set_instruction(&side, "nebula-side", &how).await.is_err() {
            let _ = c.synthetic(&side, &how, "nebula").await;
        }
        self.with_ws(|ws| {
            if let Some(a) = ws.state.agent_mut(agent) {
                a.side = Some(side.clone());
            }
            Self::save_state(ws);
            Ok(())
        })?;
        self.register_side(agent, &side);
        Ok(json!({"session": side}))
    }

    fn register_side(&self, agent: &str, side: &str) {
        let _ = self.with_ws(|ws| {
            ws.children.entry(side.to_string()).or_insert_with(|| Sub {
                session: side.to_string(),
                parent: agent.to_string(),
                title: "Side chat".into(),
                agent: "side".into(),
                description: String::new(),
                status: "completed".into(),
                started: now_ms(),
                completed: None,
                side: true,
                task: String::new(),
            });
            ws.activity.entry(side.to_string()).or_insert_with(Activity::idle);
            Ok(())
        });
    }

    /// The repository's open pull requests (gh) or merge requests (glab)
    async fn pull_requests(&self) -> Result<Value> {
        let dir = self.ws_dir()?;
        let gh = crate::cli::run("gh", &["pr", "list", "--json", "number,title,author,headRefName,isDraft,updatedAt,url,reviewDecision,state", "--limit", "50"], Some(&dir), 20).await;
        if let Ok(o) = &gh {
            if o.ok {
                let items: Value = serde_json::from_str(&o.stdout).unwrap_or(json!([]));
                return Ok(json!({"tool": "gh", "items": items}));
            }
        }
        let glab = crate::cli::run("glab", &["mr", "list", "--output", "json"], Some(&dir), 20).await;
        if let Ok(o) = &glab {
            if o.ok {
                let raw: Value = serde_json::from_str(&o.stdout).unwrap_or(json!([]));
                let items: Vec<Value> = raw
                    .as_array()
                    .cloned()
                    .unwrap_or_default()
                    .into_iter()
                    .map(|m| {
                        json!({
                            "number": m.get("iid"), "title": m.get("title"), "author": {"login": m.pointer("/author/username")},
                            "headRefName": m.get("source_branch"), "isDraft": m.get("draft"), "updatedAt": m.get("updated_at"),
                            "url": m.get("web_url"), "state": m.get("state"), "reviewDecision": Value::Null,
                        })
                    })
                    .collect();
                return Ok(json!({"tool": "glab", "items": items}));
            }
        }
        let why = |r: &Result<crate::cli::Output>| match r {
            Ok(o) => o.stderr.trim().lines().last().unwrap_or("failed").to_string(),
            Err(e) => e.to_string(),
        };
        Ok(json!({"tool": Value::Null, "items": [], "error": format!("gh: {} · glab: {}", why(&gh), why(&glab))}))
    }

    /// Pull requests that wait for the examiner's review, across their repositories (gh)
    async fn review_requested(&self) -> Result<Value> {
        let out = crate::cli::run("gh", &["search", "prs", "--review-requested=@me", "--state=open", "--json", "number,title,repository,author,url,updatedAt,isDraft", "--limit", "50"], None, 25).await;
        match out {
            Ok(o) if o.ok => Ok(json!({"tool": "gh", "items": serde_json::from_str::<Value>(&o.stdout).unwrap_or(json!([]))})),
            Ok(o) => Ok(json!({"tool": "gh", "items": [], "error": o.stderr.trim()})),
            Err(e) => Ok(json!({"tool": Value::Null, "items": [], "error": e.to_string()})),
        }
    }

    /// Which tools nebula can use here: opencode, gh and glab (and whether they are signed in), ssh; `only` one of them,
    /// or all when it is empty
    async fn connectors(&self, only: &str) -> Value {
        let status = |r: Result<crate::cli::Output>| match r {
            Err(e) if e.is::<crate::cli::Late>() => json!({"installed": true, "ok": false, "late": true, "detail": e.to_string()}),
            Ok(o) => json!({"installed": true, "ok": o.ok, "detail": format!("{}{}", o.stdout, o.stderr).trim().lines().take(4).collect::<Vec<_>>().join("\n")}),
            Err(e) => json!({"installed": false, "ok": false, "detail": e.to_string()}),
        };
        let ask = |id: &'static str, args: &'static [&'static str], secs: u64| async move {
            if only.is_empty() || only == id {
                status(crate::cli::run(id, args, None, secs).await)
            } else {
                Value::Null
            }
        };
        // glab asks each of its servers, one after the other
        let (gh, glab, ssh) = tokio::join!(ask("gh", &["auth", "status"], 15), ask("glab", &["auth", "status"], 30), ask("ssh", &["-V"], 5));
        // the one chosen in Settings: another command, or a server that runs already
        let launch = self.0.sh.settings.lock().opencode.clone();
        let (there, ok, detail) = if only.is_empty() || only == "opencode" { launch.found().await } else { Default::default() };
        let engine = |e: Engine| {
            let v = self.0.sh.slot(e).state.lock().view();
            json!({"installed": v["status"] != "failed", "ok": v["status"] == "ready", "detail": v["error"].as_str().or(v["plan"].as_str()).unwrap_or_default()})
        };
        let mut all = json!({
            "gh": gh,
            "glab": glab,
            "ssh": ssh,
            "claude": engine(Engine::Claude),
            "antigravity": engine(Engine::Antigravity),
            "opencode": {"installed": there, "ok": ok, "late": there && !ok, "detail": detail},
        });
        if let (false, Some(all)) = (only.is_empty(), all.as_object_mut()) {
            all.retain(|id, _| id == only);
        }
        all
    }

    /// The end of a turn: an agent that ends on a question waits for the examiner; one that was stopped says so
    fn end_turn(&self, session: &str, ty: &str) {
        let _ = self.with_ws(|ws| {
            let asked = ty == "session.execution.succeeded"
                && ws.timelines.get(session).and_then(|t| t.items.iter().rev().find(|i| matches!(i.kind.as_str(), "text" | "tool" | "user"))).is_some_and(|i| i.kind == "text" && ends_with_question(&i.text));
            if let Some(a) = ws.activity.get_mut(session) {
                if asked {
                    a.state = "waiting".into();
                    a.question = true;
                } else if ty == "session.execution.interrupted" {
                    a.state = "stopped".into();
                }
            }
            Ok(())
        });
    }

    /// An engine that is here and turned on, for when there is no opencode
    fn other_engine(&self) -> Option<Engine> {
        let s = self.0.sh.settings.lock();
        Engine::ALL.into_iter().find(|e| {
            let c = s.engine(*e);
            c.enabled && claude::find_program(&c.command).is_some()
        })
    }

    async fn create_agent(&self, p: &Value) -> Result<Value> {
        self.create_agent_at(p, None).await
    }

    async fn create_agent_at(&self, p: &Value, place: Option<Place>) -> Result<Value> {
        let name = p.get("name").and_then(Value::as_str).unwrap_or_default().trim().to_string();
        let goal = p.get("goal").and_then(Value::as_str).unwrap_or_default().trim().to_string();
        // no name: "Agent C" until its model names it from the work
        let (dir, letter, color) = self.with_ws(|ws| {
            // a task's agents are counted by the board
            if let Some(at) = &place {
                return Ok((at.dir.clone().unwrap_or_else(|| ws.dir.clone()), at.task.to_string(), at.task as usize % PALETTE));
            }
            let most = max_agents(ws.state.mode());
            if ws.state.open_agents() >= most {
                bail!("{most} agents are open: archive one first");
            }
            Ok((ws.dir.clone(), ws.state.next_letter(), ws.state.next_color(PALETTE)))
        })?;
        let (default_model, default_variant) = self.default_model();
        let model = match p.get("model").filter(|m| m.is_object()) {
            Some(m) => Some(serde_json::from_value::<ModelRef>(m.clone()).context("model")?),
            // the default effort was chosen among this model's own, on either engine
            None => parse_model(&default_model).map(|m| ModelRef { variant: (!default_variant.is_empty()).then(|| default_variant.clone()), ..m }),
        };
        // the default effort, when the examiner chose one (opencode's variant of the model): with opencode's default
        // model, that model named
        let model = model.or_else(|| {
            if default_variant.is_empty() {
                return None;
            }
            let d = self.with_ws(|ws| Ok(ws.default_model.clone())).ok()?;
            let id = d.get("modelID").or_else(|| d.get("id")).and_then(Value::as_str)?;
            Some(ModelRef { id: id.into(), provider_id: d.get("providerID").and_then(Value::as_str)?.into(), variant: None })
        });
        let model = match model {
            // an effort is one of the model's own: Claude and Antigravity agents take theirs only when the examiner names it
            Some(mut m) if m.variant.is_none() && Engine::by_provider(&m.provider_id).is_none() => {
                m.variant = (!default_variant.is_empty()).then(|| default_variant.clone());
                Some(m)
            }
            m => m,
        };
        // without an opencode here, an agent nobody chose a model for runs on the engine there is
        let on = match &model {
            Some(m) => Engine::by_provider(&m.provider_id),
            None if self.client().is_err() => self.other_engine(),
            None => None,
        };
        if let (Some(e), Some("plan" | "review")) = (on.filter(|e| !e.can_only_read()), place.as_ref().map(|at| at.role.as_str())) {
            bail!("{} writes files without asking, so it neither plans nor reviews", e.label());
        }
        let mode = p.get("mode").and_then(Value::as_str).filter(|m| on.is_some_and(|e| e.takes_mode(m))).map(str::to_string).unwrap_or_else(|| on.map(|e| self.0.sh.settings.lock().engine(e).mode).unwrap_or_default());
        let mode = place.as_ref().map(|at| at.mode.clone()).unwrap_or(mode);
        if let Some(e) = on {
            // refused here, not at its first message: the program missing or turned off
            self.0.sh.bridge(e).await?;
        }
        let info = if let Some(e) = on {
            json!({"id": e.new_session(), "model": model})
        } else {
            if place.as_ref().is_some_and(|at| at.dir.is_some()) {
                self.equip(&dir).await?;
            }
            let rules = place.as_ref().map(|at| at.rules.clone()).unwrap_or(Value::Null);
            self.client()?.create_session(&dir, model.as_ref(), json!({"nebula": {"letter": letter, "name": name}}), rules).await?
        };
        let session = info.get("id").and_then(Value::as_str).ok_or_else(|| anyhow!("opencode returned no session id"))?.to_string();
        let auto_name = name.is_empty();
        let name = if auto_name { format!("Agent {letter}") } else { name };
        // nebula's instructions, then the examiner's goal: as session instructions where the server has them, else as context
        // (another engine's agent is told all of it when its session opens)
        let on_board = place.as_ref().is_some_and(|at| at.task > 0);
        let mut how = vec![("nebula", instructions_in(&self.mode(), &self.0.dir, on_board))];
        if !goal.is_empty() {
            how.push(("nebula-goal", goal_instructions(&goal)));
        }
        let role = place.as_ref().map(|at| at.role.clone()).unwrap_or_else(|| modes::template(p.get("template").and_then(Value::as_str).unwrap_or_default()).to_string());
        if !role.is_empty() {
            how.push(("nebula-role", Self::role_instructions(&role).to_string()));
        }
        if on.is_none() {
            let _ = self.rename(&session, &format!("{letter} · {name}")).await;
            for (key, text) in &how {
                let _ = self.instruct(&session, key, text, "nebula").await;
            }
        }
        let (model, mode) = if on.is_some() { (model, mode) } else { (None, String::new()) };
        let mut agent = Agent { session: session.clone(), letter, name, goal, color, auto_name, model, mode, created: now_ms(), ..Default::default() };
        agent.role = role;
        agent.told = patch_hash(&instructions_in(&self.mode(), &self.0.dir, on_board));
        if let Some(at) = place {
            agent.task = at.task;
            agent.dir = at.dir.map(|d| d.to_string_lossy().to_string()).unwrap_or_default();
        }
        self.with_ws(|ws| {
            ws.state.agents.push(agent);
            ws.sessions.insert(session.clone(), info);
            ws.timelines.insert(session.clone(), Timeline::default());
            ws.activity.insert(session.clone(), Activity::idle());
            Self::save_state(ws);
            Ok(())
        })?;
        for skill in p.get("skills").and_then(Value::as_array).cloned().unwrap_or_default() {
            if let Some(id) = skill.as_str() {
                let _ = self.method("agent.skill", json!({"session": session, "skill": id})).await;
            }
        }
        self.emit_agent(&session);
        if let Some(text) = p.get("prompt").and_then(Value::as_str).filter(|t| !t.trim().is_empty()) {
            self.prompt(&json!({"session": session, "text": text})).await?;
        }
        Ok(json!({"session": session}))
    }

    /// A session's title, where its engine lists it
    async fn rename(&self, session: &str, title: &str) -> Result<()> {
        if engine::bridged(session) {
            return self.engine_rename(session, title).await;
        }
        self.client()?.rename(session, title).await
    }

    /// Something the agent knows from now on: an instruction of its session, or context where the server has none
    async fn instruct(&self, session: &str, key: &str, text: &str, what: &str) -> Result<()> {
        if engine::bridged(session) {
            return self.engine_instruct(session, key, text).await;
        }
        let c = self.client()?;
        if c.set_instruction(session, key, text).await.is_err() {
            c.synthetic(session, text, what).await?;
        }
        Ok(())
    }

    async fn browse_sessions(&self, all: bool, query: &str, archived: bool, limit: usize) -> Result<Value> {
        // every engine's sessions, newest first; one that cannot answer does not hide the others'
        let on: Vec<Engine> = {
            let s = self.0.sh.settings.lock();
            Engine::ALL.into_iter().filter(|e| s.engine(*e).enabled).collect()
        };
        let lists = futures_util::future::join_all(on.into_iter().map(|e| self.engine_sessions(e, all, query, archived, limit.clamp(1, 500)))).await;
        let others: Vec<Value> = lists.into_iter().flat_map(Result::unwrap_or_default).collect();
        let dir = self.ws_dir()?;
        let list = match self.client() {
            Ok(c) => c.root_sessions((!all).then_some(dir.as_path()), query, archived, limit.clamp(1, 500)).await?,
            Err(e) if others.is_empty() => return Err(e),
            Err(_) => vec![],
        };
        let (agents, sides): (HashMap<String, (String, bool)>, std::collections::HashSet<String>) = self.with_ws(|ws| {
            Ok((
                ws.state.agents.iter().map(|a| (a.session.clone(), (a.letter.clone(), a.archived))).collect(),
                ws.state.agents.iter().filter_map(|a| a.side.clone()).collect(),
            ))
        })?;
        let here = crate::fs::written(&dir);
        let mut out: Vec<Value> = list
            .iter()
            .filter_map(|s| {
                let id = s.get("id")?.as_str()?;
                if sides.contains(id) {
                    return None;
                }
                let directory = s.pointer("/location/directory").or_else(|| s.get("directory")).and_then(Value::as_str).unwrap_or_default();
                let agent = agents.get(id);
                Some(json!({
                    "id": id,
                    "title": s.get("title").and_then(Value::as_str).unwrap_or_default(),
                    "directory": directory,
                    "here": directory.is_empty() || here.iter().any(|h| h == directory),
                    "updated": s.pointer("/time/updated").or_else(|| s.pointer("/time/created")).cloned().unwrap_or(Value::Null),
                    "created": s.pointer("/time/created").cloned().unwrap_or(Value::Null),
                    "agent": agent.map(|a| a.0.clone()),
                    "archived": agent.map(|a| a.1).unwrap_or(false),
                }))
            })
            .collect();
        out.extend(others);
        out.sort_by(|a, b| b["updated"].as_f64().unwrap_or(0.0).total_cmp(&a["updated"].as_f64().unwrap_or(0.0)));
        out.truncate(limit);
        Ok(json!(out))
    }

    async fn adopt_session(&self, session: &str) -> Result<Value> {
        if session.is_empty() {
            bail!("which session?");
        }
        // already an agent here: an archived one comes back
        let known = self.with_ws(|ws| Ok(ws.state.agent(session).map(|a| a.archived)))?;
        if let Some(archived) = known {
            if archived {
                Box::pin(self.call("agent.archive", json!({"session": session, "archived": false}))).await?;
            }
            return Ok(json!({"session": session}));
        }
        let (dir, letter, color) = self.with_ws(|ws| {
            let most = max_agents(ws.state.mode());
            if ws.state.open_agents() >= most {
                bail!("{most} agents are open: archive one first");
            }
            Ok((ws.dir.clone(), ws.state.next_letter(), ws.state.next_color(PALETTE)))
        })?;
        let c = self.client()?;
        let mut info = c.session(session).await?;
        if info.get("parentID").and_then(Value::as_str).is_some_and(|p| !p.is_empty()) {
            bail!("that is a subagent's session: resume the agent that launched it");
        }
        let there = info.pointer("/location/directory").and_then(Value::as_str).map(PathBuf::from);
        if there.as_deref().is_some_and(|t| crate::opencode::workspace_dir(t) != dir) {
            c.move_session(session, &dir).await.context("moving the session to this folder")?;
            info = c.session(session).await.unwrap_or(info);
        }
        let title = info.get("title").and_then(Value::as_str).unwrap_or_default().trim().to_string();
        // a title nebula gave it before ("C · Login") loses its old letter
        let name = match title.split_once(" · ") {
            Some((l, rest)) if l.len() == 1 && l.chars().all(|c| c.is_ascii_uppercase()) => rest.trim().to_string(),
            _ => title.clone(),
        };
        let auto_name = name.is_empty();
        let name = if auto_name { format!("Agent {letter}") } else { name.chars().take(60).collect() };
        let _ = c.rename(session, &format!("{letter} · {name}")).await;
        let how = instructions_in(&self.mode(), &self.0.dir, false);
        if c.set_instruction(session, "nebula", &how).await.is_err() {
            let _ = c.synthetic(session, &how, "nebula").await;
        }
        let agent = Agent { session: session.to_string(), letter, name, color, auto_name, created: now_ms(), ..Default::default() };
        self.with_ws(|ws| {
            ws.state.agents.push(agent);
            ws.sessions.insert(session.to_string(), info);
            Self::save_state(ws);
            Ok(())
        })?;
        self.ensure_timeline(session).await?;
        self.emit_agent(session);
        // what it has running in the background already, in the opencode it was used from
        self.sync_background().await;
        Ok(json!({"session": session}))
    }
    /// An agent that may leave for another folder: idle, with nothing left running
    fn leaving(&self, session: &str) -> Result<Agent> {
        self.with_ws(|ws| {
            let a = ws.state.agent(session).ok_or_else(|| anyhow!("no agent {session}"))?.clone();
            if ws.jobs.values().any(|j| j["root"] == json!(session) && j["status"] == "running") {
                bail!("{} has work running in the background: stop it first, or wait", a.name);
            }
            if ws.activity.get(session).is_some_and(|x| x.state == "working") {
                bail!("{} is working: move it when it stops, or stop it first", a.name);
            }
            Ok(a)
        })
    }

    /// Takes in an agent of another workspace, with its session: its subagents and side chat stay where they were
    async fn receive(&self, agent: Agent) -> Result<()> {
        let session = agent.session.clone();
        let (letter, color) = self.with_ws(|ws| {
            let most = max_agents(ws.state.mode());
            if ws.state.open_agents() >= most {
                bail!("{most} agents are open in {}: archive one first", workspace_name(&ws.dir));
            }
            Ok((ws.state.next_letter(), ws.state.next_color(PALETTE)))
        })?;
        let c = self.client()?;
        c.move_session(&session, &self.0.dir).await.context("moving the session")?;
        let info = c.session(&session).await.unwrap_or_else(|_| json!({"id": session}));
        let title = format!("{letter} · {}", agent.name);
        self.with_ws(|ws| {
            ws.state.agents.retain(|a| a.session != session);
            ws.state.agents.push(Agent { letter, color, side: None, archived: false, rewound: None, ..agent });
            ws.sessions.insert(session.clone(), info);
            Self::save_state(ws);
            Ok(())
        })?;
        let _ = c.rename(&session, &title).await;
        let _ = self.ensure_timeline(&session).await;
        Ok(())
    }

    /// Lets go of an agent another workspace took in
    fn forget(&self, session: &str) {
        let _ = self.with_ws(|ws| {
            ws.state.agents.retain(|a| a.session != session);
            ws.timelines.remove(session);
            Self::save_state(ws);
            Ok(())
        });
        self.emit("agent.removed", json!({"session": session}));
    }

    /// Context from another agent: its goal, what it did last and its last answer
    fn context_of(&self, from: &str) -> Result<(String, String)> {
        self.with_ws(|ws| {
            let a = ws.state.agent(from).ok_or_else(|| anyhow!("no agent {from}"))?;
            let last = ws.timelines.get(from).and_then(|t| t.items.iter().rev().find(|i| i.kind == "text").map(|i| i.text.clone())).unwrap_or_default();
            let last: String = if last.chars().count() > 2400 { last.chars().rev().take(2400).collect::<Vec<_>>().into_iter().rev().collect() } else { last };
            let did = ws.timelines.get(from).map(|t| t.items.iter().rev().filter(|i| matches!(i.kind.as_str(), "tool" | "shell")).take(8).collect::<Vec<_>>()).unwrap_or_default();
            let did: Vec<String> = did.into_iter().rev().map(|i| format!("- {}{}", i.title.as_deref().or(i.name.as_deref()).unwrap_or("shell"), if i.status.as_deref() == Some("error") { " (failed)" } else { "" })).collect();
            let text = format!(
                "Context from agent {} ({}), shared by the examiner.\nIts goal: {}\nWhat it did last:\n{}\nIts last answer:\n{}",
                a.letter,
                a.name,
                if a.goal.is_empty() { "(none set)" } else { &a.goal },
                if did.is_empty() { "(nothing yet)".to_string() } else { did.join("\n") },
                if last.is_empty() { "(nothing yet)" } else { &last }
            );
            Ok((text, format!("context from {} · {}", a.letter, a.name)))
        })
    }

    /// Sends a message, with the folder as it was before it kept to go back to
    async fn prompt(&self, p: &Value) -> Result<Value> {
        let st = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default().trim();
        let (session, command) = (st("session"), st("command").trim_start_matches('/'));
        let text = if command.is_empty() { st("text").to_string() } else { format!("/{command} {}", st("text")) };
        let before = self.files_before(session, &text).await;
        let r = self.send(p).await;
        let id = r.as_ref().ok().map(|r| r["id"].as_str().unwrap_or_default().to_string());
        self.files_named(session, before, id).await;
        r
    }

    async fn send(&self, p: &Value) -> Result<Value> {
        let session = p.get("session").and_then(Value::as_str).unwrap_or_default().to_string();
        let text = p.get("text").and_then(Value::as_str).unwrap_or_default().to_string();
        // one of opencode's commands: `text` is what follows its name
        let command = p.get("command").and_then(Value::as_str).map(|c| c.trim().trim_start_matches('/').to_string()).filter(|c| !c.is_empty());
        let files = self.files_of(p)?;
        if text.trim().is_empty() && command.is_none() && files.is_empty() {
            bail!("the message is empty");
        }
        self.may_prompt(&session)?;
        let bridged = engine::bridged(&session);
        let said = match &command {
            Some(name) => format!("/{name} {text}").trim().to_string(),
            None if text.trim().is_empty() => files.iter().filter_map(|f| f.get("name").and_then(Value::as_str)).collect::<Vec<_>>().join(", "),
            None => text.clone(),
        };
        // an agent opened without a goal takes its first task as one: the sidebar says what it is there for
        let goal_set = self.with_ws(|ws| {
            // a subagent takes messages too, with no goal of its own
            if ws.state.agent(&session).is_none() && ws.children.contains_key(&session) {
                return Ok(false);
            }
            let a = ws.state.agent_mut(&session).ok_or_else(|| anyhow!("no agent {session}"))?;
            if !a.goal.is_empty() {
                return Ok(false);
            }
            a.goal = goal_from(&said);
            // named after it at once; its session's title follows once it answers
            if a.auto_name && !a.goal.is_empty() {
                a.name = engines::short_name(&a.goal);
            }
            Self::save_state(ws);
            Ok(true)
        })?;
        if goal_set {
            self.emit_agent(&session);
        }
        // it went back before: from here on that is how the conversation is
        let rewound = self.with_ws(|ws| {
            let was = ws.state.agent_mut(&session).and_then(|a| a.rewound.take());
            if was.is_some() {
                Self::save_state(ws);
            }
            Ok(was.is_some())
        })?;
        if rewound {
            if !bridged {
                self.client()?.revert_commit(&session).await?;
            }
            self.emit_agent(&session);
        }
        // the goal and the name are what the person wrote; the comments on its images go to the agent after it
        let notes = comments_of(p);
        let (text, said) = (timeline::with_comments(&text, &notes), timeline::with_comments(&said, &notes));
        let mut added = vec![];
        for from in p.get("share").and_then(Value::as_array).cloned().unwrap_or_default() {
            let from = from.as_str().unwrap_or_default();
            if from == session {
                continue;
            }
            let (ctx, desc) = self.context_of(from)?;
            if bridged {
                self.engine_note(&session, &ctx, &desc).await?;
                continue;
            }
            let c = self.client()?;
            added.push(c.synthetic(&session, &ctx, &desc).await?);
        }
        if p.get("catalog").and_then(Value::as_bool).unwrap_or(false) {
            let cat = self.with_ws(|ws| Ok(ws.catalog.as_text(None)))?;
            let cat = format!("The case catalog, shared by the examiner:\n{cat}");
            if bridged {
                self.engine_note(&session, &cat, "the case catalog").await?;
            } else {
                added.push(self.client()?.synthetic(&session, &cat, "the case catalog").await?);
            }
        }
        let skills: Vec<String> = p.get("skills").and_then(Value::as_array).map(|a| a.iter().filter_map(|x| x.as_str().map(str::to_string)).collect()).unwrap_or_default();
        if bridged {
            let text = match &command {
                Some(_) => said.clone(),
                None if skills.is_empty() => text,
                None => format!("Use these skills for this: {}.\n\n{text}", skills.join(", ")),
            };
            return self.engine_send(&session, &text, &files, &said).await;
        }
        let on_board = self.with_ws(|ws| Ok(ws.state.agent(&session).is_some_and(|a| a.task > 0)))?;
        let how = instructions_in(&self.mode(), &self.0.dir, on_board);
        let told = patch_hash(&how);
        if self.with_ws(|ws| Ok(ws.state.agent(&session).is_some_and(|a| a.told != told)))? {
            self.instruct(&session, "nebula", &how, "nebula").await?;
            self.with_ws(|ws| {
                if let Some(a) = ws.state.agent_mut(&session) {
                    a.told = told;
                }
                Self::save_state(ws);
                Ok(())
            })?;
        }
        let c = self.client()?;
        if let Some(name) = &command {
            // the conversation shows the message the command expands to, when the server stores it
            c.command(&session, name, &text, &files).await?;
            return Ok(json!({"command": name}));
        }
        let r = c.prompt(&session, &text, &skills, &files).await?;
        // shown at once, before the server's event for it arrives
        let mut items = vec![];
        for (i, x) in added.iter().chain(std::iter::once(&r)).enumerate() {
            let id = x.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
            if id.is_empty() {
                continue;
            }
            let ev = json!({"type": "session.inbox.enqueued", "data": {"sessionID": session, "inboxID": id, "item": {
                "id": id, "type": if i < added.len() { "synthetic" } else { "user" }, "time": x.get("time"),
                "payload": x.get("payload").cloned().unwrap_or_else(|| json!({"text": if i < added.len() { "" } else { text.as_str() }}))
            }}});
            items.push(ev);
        }
        for ev in items {
            self.on_event(&ev);
        }
        Ok(json!({"id": r.get("id")}))
    }

    /// The files a message carries, as opencode takes them: one of the workspace's by its path (a `file:` URL, never
    /// outside the workspace), or an image or file from the examiner's machine as a `data:` URL
    fn files_of(&self, p: &Value) -> Result<Vec<Value>> {
        let list = p.get("files").and_then(Value::as_array).cloned().unwrap_or_default();
        if list.is_empty() {
            return Ok(vec![]);
        }
        let dir = self.dir_of(p.get("session").and_then(Value::as_str).unwrap_or_default())?;
        let mut out = vec![];
        for f in &list {
            let name = f.get("name").and_then(Value::as_str).unwrap_or_default().to_string();
            let uri = if let Some(data) = f.get("data").and_then(Value::as_str) {
                if !data.starts_with("data:") {
                    bail!("{name}: not a data: URL");
                }
                // opencode takes up to 20 MB; base64 makes it a third larger
                if data.len() > 27_000_000 {
                    bail!("{name} is larger than 20 MB");
                }
                data.to_string()
            } else {
                let path = f.get("path").and_then(Value::as_str).unwrap_or_default();
                let abs = crate::fs::inside(&dir, path)?;
                reqwest::Url::from_file_path(&abs).map_err(|_| anyhow!("{} cannot be sent", abs.display()))?.to_string()
            };
            let mut a = json!({ "uri": uri, "name": if name.is_empty() { "file".to_string() } else { name } });
            if let Some(m) = f.get("mention").filter(|m| m.is_object()) {
                a["mention"] = m.clone();
            }
            out.push(a);
        }
        Ok(out)
    }

    async fn start_playbook(&self, session: &str, id: &str) -> Result<Value> {
        let pb = self.with_ws(|ws| ws.playbooks.iter().find(|p| p.id == id).cloned().ok_or_else(|| anyhow!("no playbook {id}")))?;
        self.instruct(session, "nebula-playbook", &playbooks::instructions(&pb), &format!("playbook {}", pb.name)).await?;
        self.with_ws(|ws| {
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent {session}"))?;
            a.playbook = Some(PlaybookRun { id: pb.id.clone(), name: pb.name.clone(), steps: pb.steps.iter().map(|t| Step { text: t.clone(), state: "todo".into(), note: String::new() }).collect(), started: now_ms() });
            Self::save_state(ws);
            Ok(())
        })?;
        self.emit_agent(session);
        self.prompt(&json!({"session": session, "text": format!("Start the playbook \"{}\" now, from step 1.", pb.name)})).await
    }
}

/// The first task as a goal: its first sentence or line, at most 160 characters
pub fn goal_from(text: &str) -> String {
    let line = text.trim().lines().map(str::trim).find(|l| !l.is_empty()).unwrap_or_default();
    let end = line.char_indices().find(|(i, c)| matches!(c, '.' | '?' | '!') && line[i + 1..].starts_with(' ')).map(|(i, _)| i + 1).unwrap_or(line.len());
    let first = line[..end].trim();
    if first.chars().count() <= 160 {
        first.to_string()
    } else {
        first.chars().take(159).collect::<String>() + "…"
    }
}

/// Whether an answer ends by asking the examiner something: its last line is a question, a question followed only by
/// the options to choose from, or a closing line that hands the decision over ("let me know", "should I ...").
pub fn ends_with_question(text: &str) -> bool {
    fn clean(l: &str) -> &str {
        l.trim().trim_end_matches(['*', '_', '`', ')', '"', '\'', ' ', '.', ':'])
    }
    fn is_question(l: &str) -> bool {
        let t = l.trim().trim_end_matches(['*', '_', '`', ')', '"', '\'', ' ']);
        t.ends_with('?') || t.ends_with('？')
    }
    fn is_option(l: &str) -> bool {
        let t = l.trim_start();
        let t = t.trim_start_matches(['*', '_']);
        t.starts_with("- ") || t.starts_with("* ") || t.starts_with("• ") || {
            let head: String = t.chars().take_while(|c| c.is_ascii_alphanumeric()).collect();
            !head.is_empty() && head.len() <= 2 && t[head.len()..].starts_with(['.', ')', ':'])
        }
    }
    const HAND_OVER: &[&str] = &["let me know", "should i ", "do you want", "would you like", "want me to", "your call", "tell me which", "which one do you", "waiting for your", "please confirm"];
    // lines outside code blocks: a question inside code is not one to the examiner
    let mut fenced = false;
    let lines: Vec<&str> = text
        .lines()
        .filter(|l| {
            if l.trim_start().starts_with("```") {
                fenced = !fenced;
                return false;
            }
            !fenced && !clean(l).is_empty()
        })
        .collect();
    let Some(last) = lines.last() else { return false };
    if is_question(last) {
        return true;
    }
    // a question, then only its options
    let tail: Vec<&&str> = lines.iter().rev().take_while(|l| is_option(l)).collect();
    if !tail.is_empty() && tail.len() <= 6 && lines.len() > tail.len() && is_question(lines[lines.len() - tail.len() - 1]) {
        return true;
    }
    let close = last.to_lowercase();
    HAND_OVER.iter().any(|h| close.contains(h))
}

fn parse_model(s: &str) -> Option<ModelRef> {
    let (provider, id) = s.split_once('/')?;
    (!provider.is_empty() && !id.is_empty()).then(|| ModelRef { id: id.into(), provider_id: provider.into(), variant: None })
}

pub fn patch_hash(patch: &str) -> String {
    let h = Sha256::digest(patch.as_bytes());
    h.iter().take(8).map(|b| format!("{b:02x}")).collect()
}

/// The comments on a message's images: the image's number among them, its name, and what was written
fn comments_of(p: &Value) -> Vec<(usize, String, String)> {
    let files = p.get("files").and_then(Value::as_array).into_iter().flatten();
    let images = files.filter(|f| f["data"].as_str().is_some_and(|d| d.starts_with("data:image/")));
    images
        .enumerate()
        .filter_map(|(i, f)| {
            let note: String = f["comment"].as_str()?.trim().chars().take(4000).collect();
            (!note.is_empty()).then(|| (i + 1, f["name"].as_str().unwrap_or_default().to_string(), note))
        })
        .collect()
}

/// What the agents' tools do in it (`mcp::Host`, through the hub)
impl Project {
    pub(super) fn catalog_put(&self, session: &str, kind: &str, key: &str, fields: Map<String, Value>) -> Result<String, String> {
        let e = self
            .with_ws(|ws| {
                let by = ws.state.agent(session).map(|a| a.letter.clone()).unwrap_or_else(|| "agent".into());
                let e = ws.catalog.put(kind, key, fields, &by)?;
                ws.catalog.save(&ws.dir)?;
                Ok(e)
            })
            .map_err(|e| e.to_string())?;
        self.emit_catalog();
        Ok(format!("recorded {}/{} (revision {})", e.kind, e.key, e.revision))
    }

    pub(super) fn catalog_text(&self, _session: &str, kind: Option<&str>) -> String {
        self.with_ws(|ws| Ok(ws.catalog.as_text(kind))).unwrap_or_else(|e| e.to_string())
    }

    pub(super) fn playbook_step(&self, session: &str, step: usize, state: &str, note: &str) -> Result<String, String> {
        let state = match state {
            s @ ("now" | "done" | "blocked") => s,
            other => return Err(format!("unknown state {other:?}: now, done or blocked")),
        };
        self.with_ws(|ws| {
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("this session is not one of nebula's agents"))?;
            let run = a.playbook.as_mut().ok_or_else(|| anyhow!("the examiner has not started a playbook with you"))?;
            let n = run.steps.len();
            let s = run.steps.get_mut(step.wrapping_sub(1)).ok_or_else(|| anyhow!("the playbook has steps 1 to {n}"))?;
            s.state = state.into();
            s.note = note.trim().to_string();
            if state == "now" {
                // one step at a time
                for (i, o) in run.steps.iter_mut().enumerate() {
                    if i + 1 != step && o.state == "now" {
                        o.state = "todo".into();
                    }
                }
            }
            Self::save_state(ws);
            Ok(())
        })
        .map_err(|e| e.to_string())?;
        self.emit_agent(session);
        Ok(format!("step {step} is {state}"))
    }

    pub(super) fn automation_put(&self, session: &str, name: &str, prompt: &str, schedule: &Value) -> Result<String, String> {
        let (dir, by) = self
            .with_ws(|ws| Ok((ws.dir.to_string_lossy().to_string(), ws.state.agent(session).map(|a| a.letter.clone()).unwrap_or_default())))
            .map_err(|e| e.to_string())?;
        let schedule: crate::automations::Schedule = serde_json::from_value(schedule.clone()).map_err(|e| format!("schedule: {e}"))?;
        let a = crate::automations::Automation {
            id: format!("auto-{}", random_id()),
            name: name.trim().to_string(),
            prompt: prompt.trim().to_string(),
            schedule,
            workspace: dir,
            enabled: true,
            created: now_ms(),
            by,
            runs: vec![],
        };
        a.check().map_err(|e| e.to_string())?;
        let mut all = crate::automations::load();
        all.push(a.clone());
        crate::automations::save(&all).map_err(|e| e.to_string())?;
        self.emit("automations", json!({}));
        let next = a.next_run(now_ms()).map(|t| format!(", first run at {} (ms since the epoch)", t as i64)).unwrap_or_default();
        Ok(format!("automation \"{}\" set up{next}; the examiner sees it on the Automations page, where they can change or stop it", a.name))
    }

    pub(super) fn agents_text(&self, session: &str) -> String {
        self.with_ws(|ws| {
            let others: Vec<String> = ws
                .state
                .agents
                .iter()
                .filter(|a| !a.archived && a.session != session)
                .map(|a| {
                    let st = ws.activity.get(&a.session).map(|x| x.state.clone()).unwrap_or_else(|| "idle".into());
                    format!("- {} · {} ({st}). Goal: {}. Now: {}", a.letter, a.name, if a.goal.is_empty() { "-" } else { &a.goal }, if a.summary.is_empty() { "-" } else { &a.summary })
                })
                .collect();
            Ok(if others.is_empty() { "You are the only agent in this workspace.".to_string() } else { others.join("\n") })
        })
        .unwrap_or_else(|e| e.to_string())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn model_refs() {
        assert_eq!(parse_model("opencode/deepseek-v4.1-flash-free").unwrap().provider_id, "opencode");
        assert_eq!(parse_model("openrouter/qwen/qwen3").unwrap().id, "qwen/qwen3");
        assert!(parse_model("").is_none());
        assert!(parse_model("noslash").is_none());
    }

    #[test]
    fn questions() {
        assert!(ends_with_question("Should B find it, or should I?"));
        assert!(ends_with_question("Which one do you prefer?**\n"));
        assert!(!ends_with_question("Done. Is it? It is."));
        assert!(!ends_with_question(""));
        assert_eq!(goal_from("  The scraper refresh fails with 401. Find out why.\nMore."), "The scraper refresh fails with 401.");
        assert_eq!(goal_from("descubra por que o login falha"), "descubra por que o login falha");
        assert_eq!(goal_from(&"x".repeat(300)).chars().count(), 160);
        assert!(ends_with_question("Two ways forward. Which do you prefer?\n\n1. Hook the native call\n2. Read it from the APK"));
        assert!(ends_with_question("I found the key.\n- **A**: patch it\n- **B**: replay it\n\nWhich one?\n"));
        assert!(ends_with_question("The header is missing. Let me know if I should reproduce it here."));
        assert!(!ends_with_question("Steps I ran:\n- capture\n- compare"));
        assert!(!ends_with_question("Fixed it.\n```\nwhy?\n```"), "a question inside code is not one to the examiner");
    }

    #[test]
    fn hashes() {
        assert_eq!(patch_hash("a").len(), 16);
        assert_ne!(patch_hash("a"), patch_hash("b"));
    }
}

/// A short random id (an automation's)
fn random_id() -> String {
    use rand::Rng;
    let mut r = rand::rng();
    (0..10).map(|_| char::from(b"abcdefghijkmnpqrstuvwxyz23456789"[r.random_range(0..32)])).collect()
}
