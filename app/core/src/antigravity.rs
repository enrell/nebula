//! The Antigravity engine: drives the Antigravity CLI installed on this machine (`agy acp`) through the Agent Client
//! Protocol, the interface Google gives other apps' windows for running its agent as it is. Messages are JSON-RPC, one a
//! line, on its stdin and stdout (https://antigravity.google/docs/cli/acp). It answers the same methods as the Claude
//! bridge (app/claude/src/bridge.ts) and tells what happens in the same events (see translate.rs), so the rest of nebula
//! does not know which of them an agent runs on.
//!
//! nebula never signs in to Antigravity, never reads its credentials and never uses them elsewhere, which its terms
//! forbid: the program does its own sign-in, as the person already set it up. No agent is started with its permission
//! checks skipped.

mod permission;
mod translate;

use crate::engine::{parts, EngineSettings};
use anyhow::{anyhow, bail, Context, Result};
use base64::Engine as _;
use parking_lot::Mutex;
use permission::{answer_form, form_questions, refusal, Refusal};
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use std::collections::{HashMap, HashSet, VecDeque};
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Weak};
use std::time::Duration;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::process::{Child, Command};
use tokio::sync::{mpsc, oneshot};
use translate::{stored, Translator};

/// The provider nebula lists its models under
pub const PROVIDER: &str = "antigravity";
/// The error it answers with when nobody signed in
const SIGNED_OUT: i64 = -32000;
/// …and when it has no such conversation
const UNKNOWN: i64 = -32002;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase", default)]
pub struct AntigravitySettings {
    pub enabled: bool,
    /// the program to run: "agy", found on PATH and where its installers put it, or a full path
    pub command: String,
    /// how many Antigravity agents work at the same time; the others wait their turn
    pub agents: usize,
    /// what a new agent may do without asking, one of engine::MODES
    pub mode: String,
}

impl Default for AntigravitySettings {
    fn default() -> Self {
        AntigravitySettings { enabled: true, command: "agy".into(), agents: 2, mode: "default".into() }
    }
}

/// An error the program answered with; code 0 when it is gone
#[derive(Debug, Clone)]
struct Failure {
    code: i64,
    message: String,
}

impl Failure {
    /// What a person can do about it
    fn say(self) -> anyhow::Error {
        match self.code {
            SIGNED_OUT => anyhow!("Antigravity is signed out on this machine: run `agy` in a terminal and sign in"),
            _ => anyhow!(self.message),
        }
    }
}

type Reply = Result<Value, Failure>;

/// One run of the program
struct Server {
    out: Mutex<Option<mpsc::UnboundedSender<String>>>,
    pending: Mutex<HashMap<u64, oneshot::Sender<Reply>>>,
    seq: AtomicU64,
    alive: AtomicBool,
    said: Mutex<String>,
    child: Mutex<Child>,
}

impl Server {
    fn write(&self, mut m: Value) {
        m["jsonrpc"] = json!("2.0");
        if let Some(out) = &*self.out.lock() {
            let _ = out.send(m.to_string() + "\n");
        }
    }

    /// Sent now, in the order of the calls; the answer comes later
    fn request(&self, method: &str, params: Value) -> oneshot::Receiver<Reply> {
        let id = self.seq.fetch_add(1, Ordering::SeqCst);
        let (tx, rx) = oneshot::channel();
        self.pending.lock().insert(id, tx);
        self.write(json!({"id": id, "method": method, "params": params}));
        if !self.alive.load(Ordering::SeqCst) {
            self.pending.lock().remove(&id);
        }
        rx
    }

    async fn wait(&self, rx: oneshot::Receiver<Reply>) -> Reply {
        rx.await.unwrap_or_else(|_| {
            let said = self.said.lock().clone();
            Err(Failure { code: 0, message: if said.is_empty() { "Antigravity ended".into() } else { format!("Antigravity ended: {said}") } })
        })
    }

    async fn call(&self, method: &str, params: Value) -> Reply {
        let rx = self.request(method, params);
        self.wait(rx).await
    }

    /// It ends by itself when nobody writes to it any more, closing what it runs; a moment later it is made to
    fn end(self: &Arc<Self>) {
        self.out.lock().take();
        self.pending.lock().clear();
        let me = self.clone();
        match tokio::runtime::Handle::try_current() {
            Ok(rt) => drop(rt.spawn(async move {
                tokio::time::sleep(Duration::from_secs(2)).await;
                let _ = me.child.lock().start_kill();
            })),
            Err(_) => drop(self.child.lock().start_kill()),
        }
    }
}

/// What the harness told about a session
#[derive(Default, Clone)]
struct Setup {
    dir: String,
    model: String,
    effort: String,
    mode: String,
    mcp: String,
    connectors: Value,
    role: String,
}

impl Setup {
    /// The servers this session gets. In `auto` Antigravity itself decides what to ask about, so the connectors whose
    /// every use must ask (they spend money) are left out of it.
    fn servers(&self) -> Vec<Value> {
        let ask: Vec<&str> = self.asks();
        let mut out = vec![];
        if !self.mcp.is_empty() {
            out.push(json!({"type": "http", "name": "nebula", "url": self.mcp, "headers": []}));
        }
        for (id, c) in self.connectors["on"].as_object().into_iter().flatten() {
            if self.mode == "auto" && ask.contains(&id.as_str()) {
                continue;
            }
            out.push(if c["type"] == "http" {
                json!({"type": "http", "name": id, "url": c["url"], "headers": []})
            } else {
                let env: Vec<Value> = c["env"].as_object().into_iter().flatten().map(|(k, v)| json!({"name": k, "value": v})).collect();
                json!({"name": id, "command": c["command"], "args": c["args"], "env": env})
            });
        }
        out
    }

    fn asks(&self) -> Vec<&str> {
        self.connectors["ask"].as_array().into_iter().flatten().filter_map(Value::as_str).collect()
    }

    fn names(&self) -> Vec<String> {
        self.servers().iter().filter_map(|s| s["name"].as_str().map(str::to_string)).collect()
    }
}

/// What a session waits for the person to answer
struct Ask {
    /// the request's id, as the program numbers it
    id: Value,
    server: Arc<Server>,
    kind: AskKind,
}

enum AskKind {
    Permission { options: Value, always: String, what: String },
    Form { schema: Value },
}

impl Ask {
    fn cancel(&self) {
        let result = match self.kind {
            AskKind::Permission { .. } => json!({"outcome": {"outcome": "cancelled"}}),
            AskKind::Form { .. } => json!({"action": "cancel"}),
        };
        self.server.write(json!({"id": self.id, "result": result}));
    }
}

fn choose(options: &Value, kind: &str) -> Value {
    let id = options.as_array().into_iter().flatten().find(|o| o["kind"] == kind).map(|o| o["optionId"].clone());
    json!({"outcome": match id {
        Some(id) => json!({"outcome": "selected", "optionId": id}),
        None => json!({"outcome": "cancelled"}),
    }})
}

struct Session {
    setup: Setup,
    /// the conversation as nebula numbers it
    key: String,
    /// what was said before it began, for its first message to tell
    past: Option<String>,
    /// the conversation as Antigravity numbers it, once it has one
    sid: Option<String>,
    /// the server has it open, with this setup
    loaded: bool,
    /// its servers or instructions changed: opened again before its next message
    renew: bool,
    instructions: Vec<(String, String)>,
    /// context for its next message
    notes: Vec<String>,
    held: Vec<Vec<Value>>,
    working: bool,
    /// messages sent and not answered: one sent in the middle of a turn joins it
    turns: usize,
    interrupted: bool,
    /// how the turn failed, when a message of it did
    failed: Option<String>,
    /// said to it once the turn ends: a refused permission ends the turn without a word
    refused: Vec<String>,
    /// how many times in a row it was made to go on so: one that insists is left where it stopped
    nudged: usize,
    asks: HashMap<String, Ask>,
    /// allowed for this conversation
    always: HashSet<String>,
    context: Value,
    tr: Translator,
}

impl Session {
    fn new(id: &str, key: &str, setup: Setup, sid: Option<String>) -> Session {
        Session {
            setup,
            key: key.to_string(),
            past: None,
            sid,
            loaded: false,
            renew: false,
            instructions: vec![],
            notes: vec![],
            held: vec![],
            working: false,
            turns: 0,
            interrupted: false,
            failed: None,
            refused: vec![],
            nudged: 0,
            asks: HashMap::new(),
            always: HashSet::new(),
            context: Value::Null,
            tr: Translator::new(id),
        }
    }
}

#[derive(Default)]
struct State {
    sessions: HashMap<String, Session>,
    waiting: VecDeque<String>,
    limit: usize,
    /// the environment changed: another process, once nobody works in this one
    stale: bool,
    /// conversations being read back: their updates are the past, kept here instead of told
    replays: HashMap<String, Vec<Value>>,
    /// the commands each conversation offers, as they are told
    commands: HashMap<String, Value>,
}

impl State {
    fn working(&self) -> usize {
        self.sessions.values().filter(|s| s.working).count()
    }

    fn by_sid(&mut self, sid: &str) -> Option<(&String, &mut Session)> {
        self.sessions.iter_mut().find(|(_, s)| s.sid.as_deref() == Some(sid))
    }
}

/// Which conversation each agent's is: Antigravity gives its own ids, once the first message is sent
#[derive(Default, Serialize, Deserialize)]
#[serde(default)]
struct Ids {
    /// nebula's -> Antigravity's
    sessions: HashMap<String, String>,
    /// Antigravity's own, put away here: it has no archive
    archived: HashSet<String>,
}

impl Ids {
    fn path() -> PathBuf {
        crate::state::config_dir().join("engines").join("antigravity-sessions.json")
    }

    fn load() -> Ids {
        std::fs::read(Ids::path()).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
    }

    fn save(&self) {
        if let Err(e) = crate::catalog::write_atomic(&Ids::path(), &serde_json::to_vec_pretty(self).unwrap_or_default()) {
            tracing::warn!("cannot keep Antigravity's session ids: {e:#}");
        }
    }
}

/// What was said before a conversation nebula began in the middle of another (Antigravity has no way back to a message):
/// in the shape `stored` gives
fn past_path(key: &str) -> PathBuf {
    let key: String = key.chars().filter(|c| c.is_ascii_alphanumeric() || *c == '-').collect();
    crate::state::config_dir().join("engines").join("antigravity").join(format!("{key}.json"))
}

fn past_of(key: &str) -> Vec<Value> {
    std::fs::read(past_path(key)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
}

/// The same, for the model: the newest of it when it is long
fn told(past: &[Value]) -> Option<String> {
    const MOST: usize = 60_000;
    let mut out: Vec<String> = vec![];
    let mut size = 0;
    for m in past.iter().rev() {
        let line = if m["type"] == "user" {
            format!("User: {}{}", m["text"].as_str().unwrap_or_default(), if m["files"].as_array().is_some_and(|f| !f.is_empty()) { " [with images]" } else { "" })
        } else {
            let c = &m["content"][0];
            match c["type"].as_str() {
                Some("text") => format!("You: {}", c["text"].as_str().unwrap_or_default()),
                Some("tool") => format!("(You used {} {})", c["name"].as_str().unwrap_or("a tool"), crate::timeline::tool_title(c["name"].as_str().unwrap_or_default(), &c["state"]["input"])),
                _ => continue,
            }
        };
        size += line.len();
        if size > MOST {
            out.push("(what was said before this is left out)".into());
            break;
        }
        out.push(line);
    }
    out.reverse();
    (!out.is_empty()).then(|| format!("This conversation began before. This is what was said in it: go on from there.\n\n{}", out.join("\n\n")))
}

struct Inner {
    program: PathBuf,
    events: mpsc::UnboundedSender<Value>,
    server: tokio::sync::Mutex<Option<Arc<Server>>>,
    /// the one running, for who cannot wait for the lock above
    now: Mutex<Option<Arc<Server>>>,
    closed: AtomicBool,
    st: Mutex<State>,
    ids: Mutex<Ids>,
}

pub struct Bridge {
    inner: Arc<Inner>,
    /// the sessions it was told about
    pub opened: Mutex<HashSet<String>>,
}

impl Drop for Bridge {
    fn drop(&mut self) {
        self.inner.closed.store(true, Ordering::SeqCst);
        if let Some(s) = self.inner.now.lock().take() {
            s.end();
        }
    }
}

enum End {
    Succeeded,
    Interrupted,
    Failed(String),
}

fn text_of(p: &Value, k: &str) -> String {
    p.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

/// nebula's names for the modes, and Antigravity's
fn mode_id(mode: &str) -> &str {
    match mode {
        "acceptEdits" => "accept-edits",
        "" => "default",
        m => m,
    }
}

fn mode_from(id: &str) -> &str {
    if id == "accept-edits" {
        "acceptEdits"
    } else {
        id
    }
}

fn option<'a>(config: &'a Value, id: &str) -> Option<&'a Value> {
    config["configOptions"].as_array()?.iter().find(|o| o["id"] == id)
}

fn values(option: Option<&Value>) -> Vec<Value> {
    option.and_then(|o| o["options"].as_array()).into_iter().flatten().map(|o| o["value"].clone()).collect()
}

impl Bridge {
    pub fn start(settings: &EngineSettings, events: mpsc::UnboundedSender<Value>) -> Result<Bridge> {
        let program = crate::claude::find_program(&settings.command).ok_or_else(|| anyhow!("Antigravity is not installed on this machine ({} was not found)", settings.command))?;
        let st = State { limit: settings.agents.max(1), ..Default::default() };
        let inner = Inner { program, events, server: Default::default(), now: Default::default(), closed: AtomicBool::new(false), st: Mutex::new(st), ids: Mutex::new(Ids::load()) };
        Ok(Bridge { inner: Arc::new(inner), opened: Default::default() })
    }

    pub async fn call(&self, method: &str, p: Value) -> Result<Value> {
        let i = &self.inner;
        let s = |k: &str| text_of(&p, k);
        match method {
            "lists" => i.lists(&s("dir")).await,
            // the program tells nobody how its MCP servers do
            "mcp.status" => Ok(json!({})),
            "env" => {
                i.st.lock().stale = true;
                Ok(json!(true))
            }
            "limit" => {
                i.st.lock().limit = p["agents"].as_u64().unwrap_or(1).max(1) as usize;
                i.next();
                Ok(json!(true))
            }
            "session.open" => {
                let setup = Setup { dir: s("dir"), model: s("model"), effort: s("effort"), mode: s("mode"), mcp: s("mcp"), connectors: p["connectors"].clone(), role: s("role") };
                let sid = i.ids.lock().sessions.get(&s("uuid")).cloned();
                i.st.lock().sessions.entry(s("session")).or_insert_with(|| Session::new(&s("session"), &s("uuid"), setup, sid));
                Ok(json!(true))
            }
            "session.configure" => i.configure(&s("session"), &p).await,
            "session.instruct" => i.with(&s("session"), |x| {
                let (key, text) = (s("key"), s("text"));
                match x.instructions.iter_mut().find(|(k, _)| *k == key) {
                    Some((_, t)) if *t == text => return,
                    Some((_, t)) => *t = text,
                    None => x.instructions.push((key, text)),
                }
                x.renew |= x.loaded;
            }),
            "session.note" => i.with(&s("session"), |x| x.notes.push(s("text"))),
            "session.prompt" => {
                let content = content_of(&s("text"), p["files"].as_array().map(Vec::as_slice).unwrap_or_default())?;
                Ok(json!({"state": i.prompt(&s("session"), content)?}))
            }
            "session.interrupt" => {
                i.interrupt(&s("session"));
                Ok(json!(true))
            }
            // the protocol has no way to: a long command is left running by Antigravity itself, when it decides so
            "session.background" => Ok(json!(false)),
            "session.reply" => i.reply(&s("session"), &p),
            "session.context" => Ok(i.st.lock().sessions.get(&s("session")).map(|x| x.context.clone()).unwrap_or(Value::Null)),
            "session.close" => {
                i.close(&s("session"));
                Ok(json!(true))
            }
            "session.messages" => i.messages(&s("uuid"), &s("dir")).await,
            "session.rewind" => i.rewind(&s("uuid"), &s("dir"), &s("mark"), p["after"].as_u64().unwrap_or(0) as usize).await,
            "session.info" => {
                let id = s("uuid");
                let found = i.list(None).await?.into_iter().find(|x| x["sessionId"] == json!(id));
                if found.is_some() {
                    let mut ids = i.ids.lock();
                    ids.sessions.entry(id.clone()).or_insert(id);
                    ids.save();
                }
                Ok(found.unwrap_or(Value::Null))
            }
            // it names its conversations itself
            "session.rename" => Ok(json!(true)),
            "session.archive" => {
                let mut ids = i.ids.lock();
                let id = ids.sessions.get(&s("uuid")).cloned().unwrap_or_else(|| s("uuid"));
                if p["archived"] == true {
                    ids.archived.insert(id);
                } else {
                    ids.archived.remove(&id);
                }
                ids.save();
                Ok(json!(true))
            }
            "sessions.list" => {
                let mut list = i.list(p["dir"].as_str()).await?;
                list.truncate(p["limit"].as_u64().unwrap_or(200) as usize);
                Ok(json!(list))
            }
            "task.stop" | "task.output" => bail!("Antigravity gives no way to follow what it left running"),
            _ => bail!("unknown method {method}"),
        }
    }
}

impl Inner {
    fn emit(&self, ty: &str, data: Value) {
        let _ = self.events.send(json!({"type": ty, "data": data}));
    }

    fn tell(&self, events: Vec<Value>) {
        for e in events {
            let _ = self.events.send(e);
        }
    }

    fn with(&self, session: &str, f: impl FnOnce(&mut Session)) -> Result<Value> {
        let mut st = self.st.lock();
        f(st.sessions.get_mut(session).ok_or_else(|| anyhow!("no Antigravity session {session}"))?);
        Ok(json!(true))
    }

    // the program

    /// The program running, started when it is not
    async fn server(self: &Arc<Self>) -> Result<Arc<Server>> {
        let mut g = self.server.lock().await;
        if let Some(s) = g.as_ref().filter(|s| s.alive.load(Ordering::SeqCst)) {
            let mut st = self.st.lock();
            // whoever asks may be the only one at work, about to start
            if !(st.stale && st.sessions.values().all(|x| x.turns == 0) && st.replays.is_empty()) {
                return Ok(s.clone());
            }
            st.sessions.values_mut().for_each(|x| x.loaded = false);
            s.alive.store(false, Ordering::SeqCst);
            s.end();
        }
        self.st.lock().stale = false;
        let s = self.spawn()?;
        *self.now.lock() = Some(s.clone());
        if self.closed.load(Ordering::SeqCst) {
            s.end();
            bail!("Antigravity was turned off");
        }
        let hello = json!({"protocolVersion": 1, "clientInfo": {"name": "nebula", "version": env!("CARGO_PKG_VERSION")}, "clientCapabilities": {"elicitation": {"form": {}}}});
        let r = tokio::time::timeout(Duration::from_secs(30), s.call("initialize", hello)).await;
        let r = match r {
            Ok(r) => r.map_err(|f| anyhow!("{} (nebula needs an Antigravity CLI that has `agy acp`)", f.message)),
            Err(_) => Err(anyhow!("Antigravity did not answer in 30 seconds")),
        };
        match r {
            Ok(r) if r["protocolVersion"] == 1 => {}
            Ok(r) => {
                s.end();
                bail!("this Antigravity speaks version {} of the protocol, and nebula speaks 1", r["protocolVersion"]);
            }
            Err(e) => {
                s.end();
                return Err(e);
            }
        }
        *g = Some(s.clone());
        Ok(s)
    }

    fn spawn(self: &Arc<Self>) -> Result<Arc<Server>> {
        let mut cmd = Command::new(&self.program);
        cmd.arg("acp").envs(crate::env::for_children()).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped()).kill_on_drop(true);
        crate::childguard::prepare(&mut cmd);
        let mut child = cmd.spawn().context("cannot start Antigravity")?;
        crate::childguard::adopt(&child);
        let mut stdin = child.stdin.take().ok_or_else(|| anyhow!("no stdin"))?;
        let stdout = child.stdout.take().ok_or_else(|| anyhow!("no stdout"))?;
        let stderr = child.stderr.take().ok_or_else(|| anyhow!("no stderr"))?;
        let (out, mut lines) = mpsc::unbounded_channel::<String>();
        let s = Arc::new(Server { out: Mutex::new(Some(out)), pending: Default::default(), seq: AtomicU64::new(1), alive: AtomicBool::new(true), said: Default::default(), child: Mutex::new(child) });
        tokio::spawn(async move {
            while let Some(l) = lines.recv().await {
                if stdin.write_all(l.as_bytes()).await.is_err() {
                    break;
                }
            }
        });
        {
            let s = Arc::downgrade(&s);
            tokio::spawn(async move {
                let mut lines = BufReader::new(stderr).lines();
                while let Ok(Some(line)) = lines.next_line().await {
                    tracing::debug!(target: "antigravity", "{line}");
                    if let Some(s) = s.upgrade().filter(|_| !line.trim().is_empty()) {
                        *s.said.lock() = line;
                    }
                }
            });
        }
        let (me, server): (Weak<Inner>, Arc<Server>) = (Arc::downgrade(self), s.clone());
        tokio::spawn(async move {
            let mut lines = BufReader::new(stdout).lines();
            while let Ok(Some(line)) = lines.next_line().await {
                let Ok(mut m) = serde_json::from_str::<Value>(&line) else { continue };
                if m.get("method").is_some() {
                    let Some(me) = me.upgrade() else { break };
                    me.hear(&server, &m);
                } else if let Some(tx) = m["id"].as_u64().and_then(|id| server.pending.lock().remove(&id)) {
                    let _ = tx.send(match m.get("error") {
                        Some(e) => Err(Failure { code: e["code"].as_i64().unwrap_or(-1), message: e["message"].as_str().unwrap_or("Antigravity answered with an error").to_string() }),
                        None => Ok(m["result"].take()),
                    });
                }
            }
            // each message being answered hears that it ended
            let current = server.alive.swap(false, Ordering::SeqCst);
            server.pending.lock().clear();
            if let Some(me) = me.upgrade().filter(|_| current) {
                me.st.lock().sessions.values_mut().for_each(|x| x.loaded = false);
            }
        });
        Ok(s)
    }

    /// What the program says or asks by itself
    fn hear(self: &Arc<Self>, server: &Arc<Server>, m: &Value) {
        let p = &m["params"];
        let sid = p["sessionId"].as_str().unwrap_or_default();
        match m["method"].as_str().unwrap_or_default() {
            "session/update" => self.update(sid, &p["update"]),
            "session/request_permission" => self.permission(server, sid, m["id"].clone(), p),
            "elicitation/create" if p["mode"] == "form" => self.form(server, sid, m["id"].clone(), p),
            _ if m.get("id").is_some() => server.write(json!({"id": m["id"], "error": {"code": -32601, "message": "nebula does not do that"}})),
            _ => {}
        }
    }

    fn update(&self, sid: &str, u: &Value) {
        let kind = u["sessionUpdate"].as_str().unwrap_or_default();
        let mut events = vec![];
        {
            let mut st = self.st.lock();
            if kind == "available_commands_update" {
                st.commands.insert(sid.to_string(), u["availableCommands"].clone());
                return;
            }
            if let Some(past) = st.replays.get_mut(sid) {
                past.push(u.clone());
                return;
            }
            let Some((id, x)) = st.by_sid(sid) else { return };
            match kind {
                "usage_update" => {
                    let (used, size) = (u["used"].as_f64().unwrap_or(0.0), u["size"].as_f64().unwrap_or(0.0));
                    if used > 0.0 && size > 0.0 {
                        let context = json!({"total": used, "max": size, "percentage": used * 100.0 / size, "categories": []});
                        if x.context != context {
                            x.context = context.clone();
                            events.push(json!({"type": "antigravity.context", "data": {"sessionID": id, "context": context}}));
                            if !x.setup.model.is_empty() {
                                events.push(json!({"type": "antigravity.model", "data": {"id": x.setup.model, "context": size, "output": null}}));
                            }
                        }
                    }
                }
                "current_mode_update" => {
                    let mode = mode_from(u["currentModeId"].as_str().unwrap_or("default"));
                    // it was asked for one, or a command of its own changed it
                    if x.loaded && crate::engine::MODES.contains(&mode) && x.setup.mode != mode {
                        x.setup.mode = mode.to_string();
                        events.push(json!({"type": "antigravity.mode", "data": {"sessionID": id, "mode": mode}}));
                    }
                }
                _ => events = x.tr.on(u, &x.setup.names()),
            }
        }
        self.tell(events);
    }

    // what it asks

    fn permission(&self, server: &Arc<Server>, sid: &str, id: Value, p: &Value) {
        let options = p["options"].clone();
        let mut events = vec![];
        let answer = {
            let mut st = self.st.lock();
            match st.by_sid(sid) {
                None => Some("reject_once"),
                Some((session, x)) => {
                    let call = &p["toolCall"];
                    let names = x.setup.names();
                    let (tool, input) = translate::tool(call, &names);
                    let raw = call["name"].as_str().unwrap_or_default();
                    match refusal(raw, &input, &tool, &x.setup.role, &x.setup.connectors) {
                        Refusal::Allow => Some("allow_once"),
                        Refusal::Deny(why) => {
                            x.refused.push(why);
                            Some("reject_once")
                        }
                        Refusal::Ask { always } => {
                            let what = input["command"].as_str().or_else(|| input["file_path"].as_str()).or_else(|| input["url"].as_str()).unwrap_or_default().to_string();
                            let key = format!("{tool}\n{}", input["command"].as_str().unwrap_or_default());
                            if always && x.always.contains(&key) {
                                Some("allow_once")
                            } else {
                                let ask = text_of(call, "toolCallId");
                                let said = input["description"].as_str().filter(|_| input.get("command").is_some()).or_else(|| call["title"].as_str().filter(|t| *t != what)).unwrap_or_default();
                                events.push(json!({"type": "permission.asked", "data": {
                                    "id": ask, "sessionID": session, "action": tool, "resources": if what.is_empty() { json!([]) } else { json!([what]) },
                                    "message": said, "always": always,
                                }}));
                                let shown = if what.is_empty() { tool } else { what };
                                x.asks.insert(ask, Ask { id: id.clone(), server: server.clone(), kind: AskKind::Permission { options: options.clone(), always: if always { key } else { String::new() }, what: shown } });
                                None
                            }
                        }
                    }
                }
            }
        };
        if let Some(kind) = answer {
            server.write(json!({"id": id, "result": choose(&options, kind)}));
        }
        self.tell(events);
    }

    fn form(&self, server: &Arc<Server>, sid: &str, id: Value, p: &Value) {
        let mut st = self.st.lock();
        let schema = p["requestedSchema"].clone();
        let questions = form_questions(&schema);
        let Some((session, x)) = st.by_sid(sid).filter(|_| !questions.is_empty()) else {
            return server.write(json!({"id": id, "result": {"action": "cancel"}}));
        };
        let ask = format!("form_{}", id.as_str().map(str::to_string).unwrap_or_else(|| id.to_string()));
        let ev = json!({"type": "permission.asked", "data": {"id": ask, "sessionID": session, "action": "AskUserQuestion", "resources": [], "message": p["message"], "always": false, "questions": questions}});
        x.asks.insert(ask, Ask { id, server: server.clone(), kind: AskKind::Form { schema } });
        self.tell(vec![ev]);
    }

    fn reply(&self, session: &str, p: &Value) -> Result<Value> {
        let request = text_of(p, "request");
        let mut st = self.st.lock();
        let x = st.sessions.get_mut(session).ok_or_else(|| anyhow!("no Antigravity session {session}"))?;
        let ask = x.asks.remove(&request).ok_or_else(|| anyhow!("nothing is waiting for that answer"))?;
        let decision = text_of(p, "decision");
        let result = match &ask.kind {
            AskKind::Permission { options, always, what } => {
                if decision == "reject" {
                    // a refusal ends its turn; with words, it goes on from them
                    if let Some(why) = p["message"].as_str().filter(|m| !m.trim().is_empty()) {
                        x.refused.push(format!("The user did not allow this: {what}\nThey said: {why}"));
                    }
                } else if decision == "always" && !always.is_empty() {
                    x.always.insert(always.clone());
                }
                choose(options, if decision == "reject" { "reject_once" } else { "allow_once" })
            }
            AskKind::Form { .. } if decision == "reject" => json!({"action": "decline"}),
            AskKind::Form { schema } => json!({"action": "accept", "content": answer_form(schema, &p["answers"])}),
        };
        ask.server.write(json!({"id": ask.id, "result": result}));
        self.emit("permission.replied", json!({"sessionID": session, "requestID": request}));
        Ok(json!(true))
    }

    fn drop_asks(&self, session: &str, x: &mut Session) {
        for (id, a) in x.asks.drain() {
            a.cancel();
            self.emit("permission.replied", json!({"sessionID": session, "requestID": id}));
        }
    }

    // turns

    fn prompt(self: &Arc<Self>, session: &str, content: Vec<Value>) -> Result<&'static str> {
        let mut st = self.st.lock();
        let free = st.working() < st.limit;
        let x = st.sessions.get_mut(session).ok_or_else(|| anyhow!("no Antigravity session {session}"))?;
        // a command is one only when it is all the message says: what nebula has to add waits for the next one
        let command = content.len() == 1 && content[0]["text"].as_str().is_some_and(|t| t.starts_with('/'));
        let mut all: Vec<Value> = if command { vec![] } else { x.notes.drain(..).map(|t| json!({"type": "text", "text": format!("<context from=\"nebula\">\n{t}\n</context>\n")})).collect() };
        all.extend(content);
        x.held.push(all);
        x.nudged = 0;
        if x.working {
            // in the middle of its work it joins the turn; before it began, it goes with the message that starts it
            if x.turns > 0 {
                drop(st);
                self.flush(session);
            }
            return Ok("sent");
        }
        if free {
            drop(st);
            self.release(session);
            return Ok("sent");
        }
        if !st.waiting.iter().any(|w| w == session) {
            st.waiting.push_back(session.to_string());
        }
        Ok("waiting")
    }

    /// Its turn to work
    fn release(self: &Arc<Self>, session: &str) {
        {
            let mut st = self.st.lock();
            let Some(x) = st.sessions.get_mut(session) else { return };
            x.working = true;
            x.interrupted = false;
            x.failed = None;
        }
        self.emit("session.execution.started", json!({"sessionID": session}));
        let (me, session) = (self.clone(), session.to_string());
        tokio::spawn(async move {
            match me.ready(&session).await {
                Ok(()) => me.flush(&session),
                Err(e) => me.finish(&session, End::Failed(format!("{e:#}"))),
            }
        });
    }

    /// Starts who waits, as far as the limit goes
    fn next(self: &Arc<Self>) {
        loop {
            let one = {
                let mut st = self.st.lock();
                if st.working() >= st.limit {
                    return;
                }
                st.waiting.pop_front()
            };
            match one {
                Some(s) => self.release(&s),
                None => return,
            }
        }
    }

    /// The conversation open in the program, as this session is set up now
    async fn ready(self: &Arc<Self>, session: &str) -> Result<()> {
        let server = self.server().await?;
        let look = |st: &mut State| st.sessions.get(session).map(|x| (x.setup.clone(), x.sid.clone(), x.loaded, x.renew, x.instructions.iter().map(|(_, t)| t.as_str()).collect::<Vec<_>>().join("\n\n"), x.key.clone())).ok_or_else(|| anyhow!("the agent was closed"));
        let (setup, sid, loaded, renew, instructions, key) = look(&mut self.st.lock())?;
        if loaded && !renew {
            return Ok(());
        }
        if let (true, Some(sid)) = (loaded, &sid) {
            server.call("session/close", json!({"sessionId": sid})).await.map_err(Failure::say)?;
        }
        let mut open = json!({"cwd": setup.dir, "mcpServers": setup.servers(), "_meta": {"antigravity": {"systemPrompt": {"append": instructions}, "eagerMcpServers": setup.names()}}});
        let mut config = Value::Null;
        if let Some(sid) = &sid {
            // it tells the whole conversation again, which the window already has
            self.st.lock().replays.insert(sid.clone(), vec![]);
            open["sessionId"] = json!(sid);
            let r = server.call("session/load", open.clone()).await;
            self.st.lock().replays.remove(sid);
            match r {
                Ok(c) => config = c,
                Err(f) if f.code == UNKNOWN => {
                    self.emit("antigravity.notice", json!({"sessionID": session, "text": "Antigravity no longer has this conversation: the agent goes on, without what was said before."}));
                }
                Err(f) => return Err(f.say()),
            }
        }
        if config.is_null() {
            open.as_object_mut().map(|o| o.remove("sessionId"));
            config = server.call("session/new", open).await.map_err(Failure::say)?;
            let new = config["sessionId"].as_str().ok_or_else(|| anyhow!("Antigravity gave the conversation no id"))?.to_string();
            {
                let mut ids = self.ids.lock();
                ids.sessions.insert(key.clone(), new.clone());
                ids.save();
            }
            let past = told(&past_of(&key));
            self.with(session, |x| (x.sid, x.past) = (Some(new), past))?;
        }
        let sid = look(&mut self.st.lock())?.1.unwrap_or_default();
        self.apply(&server, &sid, &setup, &config).await?;
        self.with(session, |x| {
            x.loaded = true;
            x.renew = false;
        })?;
        Ok(())
    }

    /// Its model, effort and mode, where they are not what the program has
    async fn apply(&self, server: &Server, sid: &str, setup: &Setup, config: &Value) -> Result<()> {
        let mut config = config.clone();
        // the model first: it decides which efforts there are
        for (id, want) in [("model", setup.model.as_str()), ("thought_level", setup.effort.as_str()), ("mode", mode_id(&setup.mode))] {
            let o = option(&config, id);
            if want.is_empty() || o.is_some_and(|o| o["currentValue"] == want) {
                continue;
            }
            if id == "thought_level" && !values(o).iter().any(|v| v == want) {
                continue;
            }
            match server.call("session/set_config_option", json!({"sessionId": sid, "configId": id, "value": want})).await {
                Ok(c) if c["configOptions"].is_array() => config = c,
                Ok(_) => {}
                Err(f) => bail!("Antigravity did not take {} {want:?}: {}", if id == "thought_level" { "the effort" } else { id }, f.message),
            }
        }
        Ok(())
    }

    /// Sends what the person wrote meanwhile
    fn flush(self: &Arc<Self>, session: &str) {
        let Some(server) = self.now.lock().clone() else { return };
        let stopped = {
            let mut st = self.st.lock();
            let Some(x) = st.sessions.get_mut(session) else { return };
            if x.interrupted && x.turns == 0 {
                x.held.clear();
                true
            } else {
                let sid = x.sid.clone().unwrap_or_default();
                for mut prompt in x.held.drain(..) {
                    let command = prompt.len() == 1 && prompt[0]["text"].as_str().is_some_and(|t| t.starts_with('/'));
                    if let Some(past) = x.past.take_if(|_| !command) {
                        prompt.insert(0, json!({"type": "text", "text": format!("<context from=\"nebula\">\n{}\n</context>\n", past.replace("</context>", ""))}));
                    }
                    x.turns += 1;
                    let rx = server.request("session/prompt", json!({"sessionId": sid, "prompt": prompt}));
                    let (me, server, session) = (self.clone(), server.clone(), session.to_string());
                    tokio::spawn(async move {
                        let r = server.wait(rx).await;
                        me.turned(&session, r);
                    });
                }
                false
            }
        };
        if stopped {
            self.finish(session, End::Interrupted);
        }
    }

    /// A message was answered: the turn is over once each one of it was
    fn turned(self: &Arc<Self>, session: &str, r: Reply) {
        let mut events = vec![];
        let end = {
            let mut st = self.st.lock();
            let Some(x) = st.sessions.get_mut(session) else { return };
            x.turns = x.turns.saturating_sub(1);
            let stop = match &r {
                Ok(v) => v["stopReason"].as_str().unwrap_or("end_turn").to_string(),
                Err(f) => {
                    x.failed = Some(f.clone().say().to_string());
                    String::new()
                }
            };
            if x.turns > 0 {
                return;
            }
            events.extend(x.tr.settle());
            if let Ok(v) = &r {
                let u = &v["usage"];
                events.push(json!({"type": "session.step.ended", "data": {"sessionID": session, "cost": 0, "tokens": {"input": u["inputTokens"].as_u64().unwrap_or(0), "output": u["outputTokens"].as_u64().unwrap_or(0)}}}));
            }
            let refused = std::mem::take(&mut x.refused);
            if x.interrupted || stop == "cancelled" {
                Some(End::Interrupted)
            } else if let Some(why) = x.failed.take() {
                Some(End::Failed(why))
            } else if !refused.is_empty() && x.nudged < 3 {
                x.nudged += 1;
                x.held.push(vec![json!({"type": "text", "text": format!("<context from=\"nebula\">\n{}\n</context>\nGo on without it.", refused.join("\n\n"))})]);
                None
            } else {
                Some(match stop.as_str() {
                    "end_turn" => End::Succeeded,
                    "max_tokens" => End::Failed("the answer reached the model's longest output".into()),
                    "max_turn_requests" => End::Failed("the turn reached Antigravity's limit of requests".into()),
                    "refusal" => End::Failed("the model refused to go on".into()),
                    other => End::Failed(other.replace('_', " ")),
                })
            }
        };
        self.tell(events);
        match end {
            Some(end) => self.finish(session, end),
            None => self.flush(session),
        }
    }

    fn finish(self: &Arc<Self>, session: &str, end: End) {
        {
            let mut st = self.st.lock();
            let Some(x) = st.sessions.get_mut(session).filter(|x| x.working) else { return };
            x.working = false;
            x.interrupted = false;
            x.held.clear();
            self.drop_asks(session, x);
        }
        match end {
            End::Succeeded => self.emit("session.execution.succeeded", json!({"sessionID": session})),
            End::Interrupted => self.emit("session.execution.interrupted", json!({"sessionID": session})),
            End::Failed(why) => self.emit("session.execution.failed", json!({"sessionID": session, "error": {"message": why}})),
        }
        self.next();
    }

    fn interrupt(self: &Arc<Self>, session: &str) {
        let mut st = self.st.lock();
        if let Some(at) = st.waiting.iter().position(|w| w == session) {
            st.waiting.remove(at);
            if let Some(x) = st.sessions.get_mut(session) {
                x.held.clear();
            }
            return self.emit("session.execution.interrupted", json!({"sessionID": session}));
        }
        let Some(x) = st.sessions.get_mut(session).filter(|x| x.working) else { return };
        x.interrupted = true;
        self.drop_asks(session, x);
        // before its first message is sent, the start sees the mark
        if let (true, Some(sid), Some(server)) = (x.turns > 0, &x.sid, &*self.now.lock()) {
            server.write(json!({"method": "session/cancel", "params": {"sessionId": sid}}));
        }
    }

    async fn configure(self: &Arc<Self>, session: &str, p: &Value) -> Result<Value> {
        let live = {
            let mut st = self.st.lock();
            let x = st.sessions.get_mut(session).ok_or_else(|| anyhow!("no Antigravity session {session}"))?;
            let was = x.setup.clone();
            for (key, field) in [("model", &mut x.setup.model), ("effort", &mut x.setup.effort), ("mode", &mut x.setup.mode), ("mcp", &mut x.setup.mcp)] {
                if let Some(v) = p.get(key) {
                    *field = v.as_str().unwrap_or_default().to_string();
                }
            }
            if let Some(c) = p.get("connectors") {
                x.setup.connectors = c.clone();
            }
            // it has the servers it was opened with
            x.renew |= x.loaded && was.servers() != x.setup.servers();
            (x.loaded && !x.renew).then(|| (x.setup.clone(), x.sid.clone().unwrap_or_default()))
        };
        let server = self.now.lock().clone();
        if let (Some((setup, sid)), Some(server)) = (live, server) {
            self.apply(&server, &sid, &setup, &Value::Null).await?;
        }
        Ok(json!(true))
    }

    fn close(self: &Arc<Self>, session: &str) {
        let gone = {
            let mut st = self.st.lock();
            st.waiting.retain(|w| w != session);
            st.sessions.remove(session).map(|mut x| {
                self.drop_asks(session, &mut x);
                x
            })
        };
        let server = self.now.lock().clone();
        if let (Some(x), Some(server)) = (gone, server) {
            if let (true, Some(sid)) = (x.loaded, x.sid) {
                if x.turns > 0 {
                    server.write(json!({"method": "session/cancel", "params": {"sessionId": sid}}));
                }
                drop(server.request("session/close", json!({"sessionId": sid})));
            }
        }
        self.next();
    }

    // what it keeps and offers

    /// A conversation read back
    async fn messages(self: &Arc<Self>, key: &str, dir: &str) -> Result<Value> {
        let mut all = past_of(key);
        let Some(sid) = self.ids.lock().sessions.get(key).cloned() else {
            return Ok(json!({"messages": all, "used": 0}));
        };
        let server = self.server().await?;
        let open = {
            let mut st = self.st.lock();
            if st.by_sid(&sid).is_some_and(|(_, x)| x.working) {
                bail!("the agent is working: its conversation can be read once it ends");
            }
            st.replays.insert(sid.clone(), vec![]);
            st.by_sid(&sid).is_some_and(|(_, x)| std::mem::take(&mut x.loaded))
        };
        if open {
            let _ = server.call("session/close", json!({"sessionId": sid})).await;
        }
        let r = server.call("session/load", json!({"sessionId": sid, "cwd": dir, "mcpServers": []})).await;
        let past = self.st.lock().replays.remove(&sid).unwrap_or_default();
        match r {
            Ok(_) => drop(server.request("session/close", json!({"sessionId": sid}))),
            // said at its next message
            Err(f) if f.code == UNKNOWN => {}
            Err(f) => return Err(f.say()),
        }
        let used = past.iter().rev().find(|u| u["sessionUpdate"] == "usage_update").and_then(|u| u["used"].as_u64()).unwrap_or(0);
        all.extend(stored(&past));
        Ok(json!({"messages": all, "used": used}))
    }

    /// Another conversation, which begins with what this one said before a message: the one with this text that has
    /// `after` more like it after it (Antigravity gives its messages no ids)
    async fn rewind(self: &Arc<Self>, key: &str, dir: &str, mark: &str, after: usize) -> Result<Value> {
        let mut all = self.messages(key, dir).await?["messages"].take();
        let all = all.as_array_mut().ok_or_else(|| anyhow!("no messages"))?;
        let at = all.iter().enumerate().filter(|(_, m)| m["type"] == "user" && crate::history::mark(m["text"].as_str().unwrap_or_default()) == mark).map(|(n, _)| n).rev().nth(after);
        all.truncate(at.ok_or_else(|| anyhow!("Antigravity did not keep that message: choose another one"))?);
        let new = parts(&crate::engine::Engine::Antigravity.new_session()).0.to_string();
        for (n, m) in all.iter_mut().enumerate() {
            m["id"] = json!(format!("{}-{n}", &new[..8]));
        }
        if !all.is_empty() {
            crate::catalog::write_private(&past_path(&new), &serde_json::to_vec(all)?)?;
        }
        Ok(json!({"uuid": new}))
    }

    /// Its conversations, newest first, by the ids nebula knows them by
    async fn list(self: &Arc<Self>, dir: Option<&str>) -> Result<Vec<Value>> {
        let server = self.server().await?;
        let mut out = vec![];
        let mut cursor = Value::Null;
        for _ in 0..20 {
            let mut p = Map::new();
            if let Some(d) = dir {
                p.insert("cwd".into(), json!(d));
            }
            if !cursor.is_null() {
                p.insert("cursor".into(), cursor);
            }
            let r = server.call("session/list", Value::Object(p)).await.map_err(Failure::say)?;
            out.extend(r["sessions"].as_array().cloned().unwrap_or_default());
            cursor = r["nextCursor"].clone();
            if cursor.is_null() {
                break;
            }
        }
        let ids = self.ids.lock();
        let ours: HashMap<&String, &String> = ids.sessions.iter().map(|(n, a)| (a, n)).collect();
        let mut out: Vec<Value> = out
            .iter()
            .filter_map(|s| {
                let id = s["sessionId"].as_str()?.to_string();
                let at = s["updatedAt"].as_str().and_then(|t| chrono::DateTime::parse_from_rfc3339(t).ok()).map(|t| t.timestamp_millis());
                Some(json!({"sessionId": ours.get(&id).copied().unwrap_or(&id), "cwd": s["cwd"], "summary": s["title"], "lastModified": at, "createdAt": null, "archived": ids.archived.contains(&id)}))
            })
            .collect();
        out.sort_by_key(|s| std::cmp::Reverse(s["lastModified"].as_i64().unwrap_or(0)));
        Ok(out)
    }

    /// What it offers in a folder: models with their efforts, commands, the plan. A conversation is opened to ask, and
    /// closed with nothing said in it.
    async fn lists(self: &Arc<Self>, dir: &str) -> Result<Value> {
        let server = self.server().await?;
        let account = |plan: Value| json!({"plan": plan, "provider": "firstParty", "apiKey": false});
        let c = match server.call("session/new", json!({"cwd": dir, "mcpServers": []})).await {
            Ok(c) => c,
            Err(f) if f.code == SIGNED_OUT => return Ok(json!({"models": [], "commands": [], "account": account(Value::Null), "note": null})),
            Err(f) => return Err(f.say()),
        };
        let sid = text_of(&c, "sessionId");
        let model = option(&c, "model");
        let first = model.map(|m| m["currentValue"].clone()).unwrap_or_default();
        let mut models = vec![];
        for o in model.and_then(|m| m["options"].as_array()).into_iter().flatten() {
            // each model says its efforts once it is the one chosen
            let efforts = if o["value"] == first {
                values(option(&c, "thought_level"))
            } else {
                match server.call("session/set_config_option", json!({"sessionId": sid, "configId": "model", "value": o["value"]})).await {
                    Ok(c) => values(option(&c, "thought_level")),
                    Err(_) => vec![],
                }
            };
            models.push(json!({"id": o["value"], "resolved": o["value"], "name": o["name"], "description": o["description"].as_str().unwrap_or_default(), "older": false, "efforts": efforts}));
        }
        // told right after the conversation opens
        let mut commands = None;
        for _ in 0..60 {
            commands = self.st.lock().commands.remove(&sid);
            if commands.is_some() {
                break;
            }
            tokio::time::sleep(Duration::from_millis(25)).await;
        }
        let _ = server.call("session/close", json!({"sessionId": sid})).await;
        self.st.lock().commands.remove(&sid);
        let commands: Vec<Value> = commands.iter().filter_map(Value::as_array).flatten().map(|c| json!({"name": c["name"], "description": c["description"]})).collect();
        let tier = c.pointer("/_meta/antigravity/tier/name").cloned().unwrap_or_else(|| json!("Antigravity"));
        Ok(json!({"models": models, "commands": commands, "account": account(tier), "note": null}))
    }
}

fn image(path: &Path) -> Option<&'static str> {
    Some(match path.extension()?.to_str()?.to_ascii_lowercase().as_str() {
        "png" => "image/png",
        "jpg" | "jpeg" => "image/jpeg",
        "gif" => "image/gif",
        "webp" => "image/webp",
        _ => return None,
    })
}

/// A message's text and files as the protocol takes them: images themselves, other files' contents, the folder's by name
fn content_of(text: &str, files: &[Value]) -> Result<Vec<Value>> {
    let b64 = base64::engine::general_purpose::STANDARD;
    let mut out = vec![];
    let mut names = vec![];
    for f in files {
        let (uri, name) = (text_of(f, "uri"), text_of(f, "name"));
        if let Some(rest) = uri.strip_prefix("data:") {
            let (head, body) = rest.split_once(',').ok_or_else(|| anyhow!("{name}: cannot be read"))?;
            let mime = head.split(';').next().unwrap_or_default();
            let bytes = if head.ends_with(";base64") { b64.decode(body).map_err(|_| anyhow!("{name}: cannot be read"))? } else { unescape(body) };
            if mime.starts_with("image/") {
                out.push(json!({"type": "image", "mimeType": mime, "data": b64.encode(bytes)}));
            } else {
                let at = format!("file:///{}", name.replace(' ', "%20"));
                let mime = if mime.is_empty() { "text/plain" } else { mime };
                out.push(json!({"type": "resource", "resource": match String::from_utf8(bytes) {
                    Ok(text) => json!({"uri": at, "mimeType": mime, "text": text}),
                    Err(e) => json!({"uri": at, "mimeType": mime, "blob": b64.encode(e.into_bytes())}),
                }}));
            }
        } else if let Some(p) = uri.strip_prefix("file://") {
            let p = String::from_utf8_lossy(&unescape(p)).to_string();
            let p = if cfg!(windows) { p.trim_start_matches('/').to_string() } else { p };
            match image(Path::new(&p)) {
                Some(mime) => out.push(json!({"type": "image", "mimeType": mime, "data": b64.encode(std::fs::read(&p).with_context(|| format!("reading {p}"))?)})),
                None => names.push(p),
            }
        }
    }
    let mut said = text.trim().to_string();
    if !names.is_empty() {
        said = format!("{said}\n\nFiles attached by the user: {}", names.join(", ")).trim().to_string();
    }
    if !said.is_empty() {
        out.push(json!({"type": "text", "text": said}));
    }
    Ok(out)
}

/// %20 and the like
fn unescape(s: &str) -> Vec<u8> {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        let hex = (b[i] == b'%').then(|| b.get(i + 1..i + 3)).flatten().and_then(|h| u8::from_str_radix(std::str::from_utf8(h).ok()?, 16).ok());
        out.push(hex.unwrap_or(b[i]));
        i += if hex.is_some() { 3 } else { 1 };
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::engine::Engine;

    #[test]
    fn settings_default_to_asking() {
        let s: AntigravitySettings = serde_json::from_str("{}").unwrap();
        assert_eq!((s.command.as_str(), s.agents, s.mode.as_str(), s.enabled), ("agy", 2, "default", true));
        assert_eq!(Engine::Antigravity.id(), PROVIDER);
    }

    #[test]
    fn modes_both_ways() {
        for m in crate::engine::MODES {
            assert_eq!(mode_from(mode_id(m)), *m);
        }
    }

    #[test]
    fn paid_connectors_stay_out_of_auto() {
        let mut s = Setup {
            mcp: "http://127.0.0.1:1/mcp".into(),
            connectors: json!({"on": {"docs": {"type": "http", "url": "https://d"}, "paid": {"type": "stdio", "command": "uvx", "args": ["x"], "env": {"K": "v"}}}, "off": [], "ask": ["paid"]}),
            ..Default::default()
        };
        assert_eq!(s.names(), ["nebula", "docs", "paid"]);
        assert_eq!(s.servers()[2], json!({"name": "paid", "command": "uvx", "args": ["x"], "env": [{"name": "K", "value": "v"}]}));
        s.mode = "auto".into();
        assert_eq!(s.names(), ["nebula", "docs"]);
    }

    #[test]
    fn messages_with_files() {
        let d = tempfile::tempdir().unwrap();
        let pic = d.path().join("a b.png");
        std::fs::write(&pic, [1, 2, 3]).unwrap();
        let source = if cfg!(windows) { "C:/src/x.rs" } else { "/src/x.rs" };
        let files = [
            json!({"name": "shot.png", "uri": "data:image/png;base64,AQID"}),
            json!({"name": "notes.txt", "uri": "data:text/plain,a%20b"}),
            json!({"name": "a b.png", "uri": format!("file://{}", pic.display()).replace(' ', "%20")}),
            json!({"name": "x.rs", "uri": format!("file:///{}", source.trim_start_matches('/'))}),
        ];
        let c = content_of("Look", &files).unwrap();
        assert_eq!(c[0], json!({"type": "image", "mimeType": "image/png", "data": "AQID"}));
        assert_eq!(c[1]["resource"]["text"], "a b");
        assert_eq!(c[2], c[0]);
        assert!(c[3]["text"].as_str().unwrap().ends_with(&format!("Files attached by the user: {source}")));
        assert!(content_of("", &[json!({"name": "x", "uri": "data:image/png;base64,***"})]).is_err());
    }
}
