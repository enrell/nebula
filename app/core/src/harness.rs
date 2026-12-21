//! The harness: one workspace open at a time, its opencode server, and nebula's agents in it. The UI calls methods
//! (`Hub::call`) and receives events (`Hub::subscribe`); the agents reach it through the MCP tools (`mcp::Host`).

use crate::catalog::Catalog;
use crate::opencode::{Client, Launch, ModelRef, Server};
use crate::playbooks::{self, Playbook};
use crate::state::{Agent, Live, PlaybookRun, Settings, Step, WorkspaceState, MAX_AGENTS};
use crate::summary;
use crate::timeline::{session_of, Activity, Timeline};
use anyhow::{anyhow, bail, Context, Result};
use parking_lot::Mutex;
use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::Duration;
use tokio::sync::{broadcast, mpsc};

/// The UI's palette has this many agent colors
pub const PALETTE: usize = 8;
/// A summary at most this often per agent while it works
const SUMMARY_EVERY_MS: f64 = 50_000.0;

pub const AGENT_INSTRUCTIONS: &str = "You are one of the agents of nebula, the examiner's workspace; several agents may work in it at once, each on its own goal. Keep the examiner informed without being asked: call nebula_live when you start an attempt (state trying) and when it ends (ok, failed or blocked), one short concrete line each. Record what stays true for the case with nebula_catalog_put: credentials and cookies the tests use, tokens, protections, cryptography, routes in the app's order, requests worth keeping, hypotheses and their state, measurements. Before you start on something, read nebula_catalog and nebula_agents so you do not repeat another agent's work.";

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
}

struct Inner {
    settings: Mutex<Settings>,
    ws: Mutex<Option<Ws>>,
    client: Mutex<Option<Client>>,
    server: tokio::sync::Mutex<Option<Server>>,
    tx: broadcast::Sender<Value>,
    mcp_url: Mutex<String>,
    generation: AtomicU64,
    summaries: Mutex<(HashSet<String>, HashMap<String, f64>)>,
}

#[derive(Clone)]
pub struct Hub(Arc<Inner>);

impl Hub {
    pub fn new(settings: Settings) -> Hub {
        let (tx, _) = broadcast::channel(4096);
        Hub(Arc::new(Inner {
            settings: Mutex::new(settings),
            ws: Mutex::new(None),
            client: Mutex::new(None),
            server: tokio::sync::Mutex::new(None),
            tx,
            mcp_url: Mutex::new(String::new()),
            generation: AtomicU64::new(0),
            summaries: Mutex::new((HashSet::new(), HashMap::new())),
        }))
    }

    pub fn subscribe(&self) -> broadcast::Receiver<Value> {
        self.0.tx.subscribe()
    }

    pub fn set_mcp_url(&self, url: String) {
        *self.0.mcp_url.lock() = url;
    }

    fn emit(&self, ty: &str, mut payload: Value) {
        payload["type"] = json!(ty);
        let _ = self.0.tx.send(payload);
    }

    pub fn toast(&self, level: &str, text: impl Into<String>) {
        self.emit("toast", json!({"level": level, "text": text.into()}));
    }

    fn client(&self) -> Result<Client> {
        self.0.client.lock().clone().ok_or_else(|| anyhow!("no workspace is open"))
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
        v
    }

    fn emit_agent(&self, session: &str) {
        let v = {
            let g = self.0.ws.lock();
            let Some(ws) = g.as_ref() else { return };
            let Some(a) = ws.state.agent(session) else { return };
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
        let settings = self.0.settings.lock().clone();
        let g = self.0.ws.lock();
        let ws = g.as_ref().map(|ws| {
            let agents: Vec<Value> = ws.state.agents.iter().filter(|a| !a.archived).map(|a| Self::agent_view(ws, a)).collect();
            json!({
                "dir": ws.dir,
                "name": ws.dir.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default(),
                "server": {"version": ws.version, "url": ws.url, "status": ws.status},
                "agents": agents,
                "catalog": ws.catalog.entries,
                "seen": ws.state.seen,
                "kinds": crate::catalog::KINDS.iter().map(|(k, h)| json!({"kind": k, "help": h})).collect::<Vec<_>>(),
                "playbooks": ws.playbooks,
                "skills": ws.skills.iter().map(|s| json!({"id": s.get("id"), "name": s.get("name"), "description": s.get("description")})).collect::<Vec<_>>(),
                "models": ws.models.iter().filter(|m| m.get("enabled").and_then(Value::as_bool).unwrap_or(true)).map(|m| json!({
                    "id": m.get("modelID").or_else(|| m.get("id")), "providerID": m.get("providerID"), "name": m.get("name"),
                    "free": m.get("cost").and_then(Value::as_array).is_some_and(|c| c.iter().all(|t| t.get("input").and_then(Value::as_f64) == Some(0.0) && t.get("output").and_then(Value::as_f64) == Some(0.0))),
                    "context": m.pointer("/limit/context"),
                })).collect::<Vec<_>>(),
                "defaultModel": ws.default_model,
            })
        });
        json!({"settings": settings, "workspace": ws, "version": env!("CARGO_PKG_VERSION"), "palette": PALETTE})
    }

    /// One method the UI calls
    pub async fn call(&self, method: &str, p: Value) -> Result<Value> {
        let s = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        match method {
            "app.snapshot" => Ok(self.snapshot()),
            "settings.set" => {
                let next: Settings = serde_json::from_value(p.get("settings").cloned().unwrap_or_default()).context("settings")?;
                next.save()?;
                *self.0.settings.lock() = next;
                Ok(self.snapshot())
            }
            "workspace.open" => {
                self.open(&crate::fs::expand(&s("dir"))).await?;
                Ok(self.snapshot())
            }
            // the folders of this machine, to choose a workspace on it
            "fs.list" => crate::fs::list(&s("dir"), p.get("hidden").and_then(Value::as_bool).unwrap_or(false)),
            "fs.mkdir" => Ok(json!({ "path": crate::fs::mkdir(&s("dir"), &s("name"))? })),
            "workspace.close" => {
                self.close().await;
                Ok(self.snapshot())
            }
            "agent.create" => self.create_agent(&p).await,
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
                let c = self.client()?;
                let _ = c.rename(&session, &title).await;
                if !goal.is_empty() {
                    let _ = c.set_instruction(&session, "nebula-goal", &format!("Your goal in this workspace, set by the examiner: {goal}")).await;
                }
                self.emit_agent(&session);
                Ok(json!(true))
            }
            "agent.archive" => {
                let session = s("session");
                // archived=false brings an archived agent back (the UI's Undo)
                let archive = p.get("archived").and_then(Value::as_bool).unwrap_or(true);
                self.with_ws(|ws| {
                    if !archive && ws.state.open_agents() >= MAX_AGENTS {
                        bail!("{MAX_AGENTS} agents are open: archive one first");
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
                let _ = self.client()?.interrupt(&session).await;
                self.emit("agent.removed", json!({"session": session}));
                Ok(json!(true))
            }
            "agent.timeline" => {
                let session = s("session");
                self.ensure_timeline(&session).await?;
                self.with_ws(|ws| Ok(json!({"items": ws.timelines.get(&session).map(|t| t.items.clone()).unwrap_or_default()})))
            }
            "agent.prompt" => self.prompt(&p).await,
            "agent.interrupt" => {
                self.client()?.interrupt(&s("session")).await?;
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
                self.client()?.reply_permission(&session, &s("request"), &decision).await?;
                Ok(json!(true))
            }
            "agent.summarize" => {
                let session = s("session");
                self.summarize(&session).await?;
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
                crate::mcp::Host::playbook_step(self, &s("session"), step, &s("state"), "by the examiner").map_err(|e| anyhow!(e))?;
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

    pub async fn open(&self, dir: &Path) -> Result<()> {
        let dir = crate::opencode::workspace_dir(dir);
        if !dir.is_dir() {
            bail!("{} is not a folder", dir.display());
        }
        self.close().await;
        let generation = self.0.generation.fetch_add(1, Ordering::SeqCst) + 1;
        self.emit("server", json!({"status": "starting"}));
        let launch = self.0.settings.lock().opencode.clone();
        let mcp = self.0.mcp_url.lock().clone();
        let config = if mcp.is_empty() { json!({}) } else { json!({"mcp": {"servers": {"nebula": {"type": "remote", "url": mcp, "enabled": true}}}}) };
        let server = match Server::start(&launch, &dir, &config).await {
            Ok(s) => s,
            Err(e) => {
                self.emit("server", json!({"status": "failed", "error": format!("{e:#}")}));
                return Err(e);
            }
        };
        let client = server.client.clone();
        if matches!(launch, Launch::Attach { .. }) && !mcp.is_empty() {
            // a server nebula did not start gets nebula's MCP server through the API
            if let Err(e) = client.put("/api/experimental/mcp/nebula", &json!({"type": "remote", "url": mcp, "enabled": true})).await {
                tracing::warn!("cannot add nebula's MCP server to the running opencode: {e:#}");
            }
        }
        let mut state = WorkspaceState::load(&dir);
        let catalog = Catalog::load(&dir);
        let user_playbooks = crate::state::config_dir().join("playbooks");
        let playbooks = playbooks::all(Some(&user_playbooks), &dir);
        // agents whose session is gone (deleted in opencode) are archived
        let mut sessions = HashMap::new();
        for a in state.agents.iter_mut().filter(|a| !a.archived) {
            match client.session(&a.session).await {
                Ok(info) => {
                    sessions.insert(a.session.clone(), info);
                }
                Err(e) if e.to_string().contains("404") => a.archived = true,
                Err(_) => {}
            }
        }
        {
            let mut s = self.0.settings.lock();
            s.remember(&dir);
            let _ = s.save();
        }
        let url = client.base().to_string();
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
            version: server.version.clone(),
            url,
            status: "running".into(),
        });
        *self.0.client.lock() = Some(client.clone());
        *self.0.server.lock().await = Some(server);
        self.refresh_lists().await;
        // opencode loads skills in the background: an empty first list is asked again
        if self.with_ws(|ws| Ok(ws.skills.is_empty())).unwrap_or(false) {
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
        let hub = self.clone();
        tokio::spawn(async move { hub.event_loop(client, generation).await });
        self.emit("workspace", json!({"snapshot": self.snapshot()}));
        Ok(())
    }

    pub async fn close(&self) {
        self.0.generation.fetch_add(1, Ordering::SeqCst);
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
        let c = self.client()?;
        let msgs = c.messages(session).await?;
        let mut t = Timeline::from_messages(&msgs);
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
                let sessions: Vec<String> = self.with_ws(|ws| Ok(ws.timelines.keys().cloned().collect())).unwrap_or_default();
                let _ = self.with_ws(|ws| {
                    ws.timelines.clear();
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
                backoff = Duration::from_millis(400);
            }
            let why = reader.await.ok().and_then(|r| r.err()).map(|e| format!("{e:#}"));
            if self.0.generation.load(Ordering::SeqCst) != generation {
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
                return;
            }
            let changes = ws.timelines.get_mut(&session).map(|t| t.apply(ev)).unwrap_or_default();
            let act = ws.activity.entry(session.clone()).or_insert_with(Activity::idle).apply(ev);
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
        }
        if activity_changed || ty == "session.model.selected" {
            self.emit_agent(&session);
        }
        match ty {
            "session.execution.succeeded" | "session.execution.failed" | "session.execution.interrupted" => self.schedule_summary(&session, 1500),
            "session.step.ended" => self.schedule_summary(&session, 4000),
            _ => {}
        }
    }

    /// The end of a turn: an agent that ends on a question waits for the examiner; one that was stopped says so; what
    /// it said it was trying and never closed is left open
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
            if let Some(agent) = ws.state.agent_mut(session) {
                let mut changed = false;
                for l in agent.live.iter_mut().filter(|l| l.state == "trying") {
                    l.state = "open".into();
                    changed = true;
                }
                if changed {
                    Self::save_state(ws);
                }
            }
            Ok(())
        });
    }

    fn schedule_summary(&self, session: &str, delay_ms: u64) {
        if !self.0.settings.lock().summaries {
            return;
        }
        let delay = {
            let mut g = self.0.summaries.lock();
            if g.0.contains(session) {
                return;
            }
            let last = g.1.get(session).copied().unwrap_or(0.0);
            let wait = (last + SUMMARY_EVERY_MS - now_ms()).max(delay_ms as f64);
            g.0.insert(session.to_string());
            wait as u64
        };
        let hub = self.clone();
        let session = session.to_string();
        tokio::spawn(async move {
            tokio::time::sleep(Duration::from_millis(delay)).await;
            if let Err(e) = hub.summarize(&session).await {
                tracing::debug!("summary of {session}: {e:#}");
            }
            hub.0.summaries.lock().0.remove(&session);
        });
    }

    async fn summarize(&self, session: &str) -> Result<()> {
        self.0.summaries.lock().1.insert(session.to_string(), now_ms());
        let answer = self.client()?.generate(session, summary::PROMPT).await?;
        let Some(summary::Summary { doing, live, title }) = summary::parse(&answer) else { bail!("the model's answer had no summary") };
        let mut renamed = None;
        self.with_ws(|ws| {
            // a summary that arrives after the turn ended can no longer say the agent is trying something
            let working = ws.activity.get(session).is_some_and(|a| a.state == "working");
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent"))?;
            // an agent opened without a name takes the one its model gives the work, once
            if let Some(t) = title.filter(|_| a.auto_name) {
                a.name = t;
                a.auto_name = false;
                renamed = Some(format!("{} · {}", a.letter, a.name));
            }
            a.summary = doing;
            a.summary_at = now_ms();
            // the agent's own live entries stay; nebula's reading of the session replaces its previous one
            a.live.retain(|l| l.source != "summary");
            for mut l in live.into_iter().rev() {
                if !working && l.state == "trying" {
                    l.state = "open".into();
                }
                a.push_live(l);
            }
            Self::save_state(ws);
            Ok(())
        })?;
        if let Some(title) = renamed {
            let _ = self.client()?.rename(session, &title).await;
        }
        self.emit_agent(session);
        Ok(())
    }

    async fn create_agent(&self, p: &Value) -> Result<Value> {
        let name = p.get("name").and_then(Value::as_str).unwrap_or_default().trim().to_string();
        let goal = p.get("goal").and_then(Value::as_str).unwrap_or_default().trim().to_string();
        // no name: "Agent C" until its model names it from the work
        let (dir, letter, color) = self.with_ws(|ws| {
            if ws.state.open_agents() >= MAX_AGENTS {
                bail!("{MAX_AGENTS} agents are open: archive one first");
            }
            Ok((ws.dir.clone(), ws.state.next_letter(), ws.state.next_color(PALETTE)))
        })?;
        let model = match p.get("model").filter(|m| m.is_object()) {
            Some(m) => Some(serde_json::from_value::<ModelRef>(m.clone()).context("model")?),
            None => parse_model(&self.0.settings.lock().default_model),
        };
        let c = self.client()?;
        let info = c.create_session(&dir, model.as_ref(), json!({"nebula": {"letter": letter, "name": name}})).await?;
        let session = info.get("id").and_then(Value::as_str).ok_or_else(|| anyhow!("opencode returned no session id"))?.to_string();
        let auto_name = name.is_empty();
        let name = if auto_name { format!("Agent {letter}") } else { name };
        let _ = c.rename(&session, &format!("{letter} · {name}")).await;
        // nebula's instructions, then the examiner's goal: as session instructions where the server has them, else as context
        let mut how = vec![("nebula", AGENT_INSTRUCTIONS.to_string())];
        if !goal.is_empty() {
            how.push(("nebula-goal", format!("Your goal in this workspace, set by the examiner: {goal}")));
        }
        for (key, text) in &how {
            if c.set_instruction(&session, key, text).await.is_err() {
                let _ = c.synthetic(&session, text, "nebula").await;
            }
        }
        let agent = Agent { session: session.clone(), letter, name, goal, color, auto_name, created: now_ms(), ..Default::default() };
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
                let _ = Box::pin(self.call("agent.skill", json!({"session": session, "skill": id}))).await;
            }
        }
        self.emit_agent(&session);
        if let Some(text) = p.get("prompt").and_then(Value::as_str).filter(|t| !t.trim().is_empty()) {
            self.prompt(&json!({"session": session, "text": text})).await?;
        }
        Ok(json!({"session": session}))
    }

    /// Context from another agent: its goal, what it is doing, its recent attempts and its last answer
    fn context_of(&self, from: &str) -> Result<(String, String)> {
        self.with_ws(|ws| {
            let a = ws.state.agent(from).ok_or_else(|| anyhow!("no agent {from}"))?;
            let last = ws.timelines.get(from).and_then(|t| t.items.iter().rev().find(|i| i.kind == "text").map(|i| i.text.clone())).unwrap_or_default();
            let last: String = if last.chars().count() > 2400 { last.chars().rev().take(2400).collect::<Vec<_>>().into_iter().rev().collect() } else { last };
            let live: Vec<String> = a.live.iter().rev().take(6).map(|l| format!("- [{}] {}", l.state, l.text)).collect();
            let text = format!(
                "Context from agent {} ({}), shared by the examiner.\nIts goal: {}\nWhat it is doing: {}\nIts recent attempts:\n{}\nIts last answer:\n{}",
                a.letter,
                a.name,
                if a.goal.is_empty() { "(none set)" } else { &a.goal },
                if a.summary.is_empty() { "(no summary yet)" } else { &a.summary },
                if live.is_empty() { "(none)".to_string() } else { live.join("\n") },
                if last.is_empty() { "(nothing yet)" } else { &last }
            );
            Ok((text, format!("context from {} · {}", a.letter, a.name)))
        })
    }

    async fn prompt(&self, p: &Value) -> Result<Value> {
        let session = p.get("session").and_then(Value::as_str).unwrap_or_default().to_string();
        let text = p.get("text").and_then(Value::as_str).unwrap_or_default().to_string();
        if text.trim().is_empty() {
            bail!("the message is empty");
        }
        let c = self.client()?;
        // an agent opened without a goal takes its first task as one: the sidebar says what it is there for
        let goal_set = self.with_ws(|ws| {
            let a = ws.state.agent_mut(&session).ok_or_else(|| anyhow!("no agent {session}"))?;
            if !a.goal.is_empty() {
                return Ok(false);
            }
            a.goal = goal_from(&text);
            Self::save_state(ws);
            Ok(true)
        })?;
        if goal_set {
            self.emit_agent(&session);
        }
        let mut added = vec![];
        for from in p.get("share").and_then(Value::as_array).cloned().unwrap_or_default() {
            let from = from.as_str().unwrap_or_default();
            if from == session {
                continue;
            }
            let (ctx, desc) = self.context_of(from)?;
            added.push(c.synthetic(&session, &ctx, &desc).await?);
        }
        if p.get("catalog").and_then(Value::as_bool).unwrap_or(false) {
            let cat = self.with_ws(|ws| Ok(ws.catalog.as_text(None)))?;
            added.push(c.synthetic(&session, &format!("The case catalog, shared by the examiner:\n{cat}"), "the case catalog").await?);
        }
        let skills: Vec<String> = p.get("skills").and_then(Value::as_array).map(|a| a.iter().filter_map(|x| x.as_str().map(str::to_string)).collect()).unwrap_or_default();
        let r = c.prompt(&session, &text, &skills).await?;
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

    async fn start_playbook(&self, session: &str, id: &str) -> Result<Value> {
        let pb = self.with_ws(|ws| ws.playbooks.iter().find(|p| p.id == id).cloned().ok_or_else(|| anyhow!("no playbook {id}")))?;
        let c = self.client()?;
        let text = playbooks::instructions(&pb);
        if c.set_instruction(session, "nebula-playbook", &text).await.is_err() {
            c.synthetic(session, &text, &format!("playbook {}", pb.name)).await?;
        }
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

/// Whether an answer ends by asking the examiner something (its last sentence is a question)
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

impl crate::mcp::Host for Hub {
    fn live(&self, session: &str, text: &str, state: &str) -> Result<String, String> {
        let state = match state {
            s @ ("trying" | "ok" | "failed" | "blocked" | "note") => s,
            _ => "note",
        };
        self.with_ws(|ws| {
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("this session is not one of nebula's agents"))?;
            a.push_live(Live { text: text.to_string(), state: state.into(), time: now_ms(), source: "agent".into() });
            Self::save_state(ws);
            Ok(())
        })
        .map_err(|e| e.to_string())?;
        self.emit_agent(session);
        Ok("on the examiner's live panel".into())
    }

    fn catalog_put(&self, session: &str, kind: &str, key: &str, fields: Map<String, Value>) -> Result<String, String> {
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

    fn catalog_text(&self, kind: Option<&str>) -> String {
        self.with_ws(|ws| Ok(ws.catalog.as_text(kind))).unwrap_or_else(|e| e.to_string())
    }

    fn playbook_step(&self, session: &str, step: usize, state: &str, note: &str) -> Result<String, String> {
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

    fn agents_text(&self, session: &str) -> String {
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
