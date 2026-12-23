//! The opencode v2 server nebula drives: one it starts itself (a private `opencode serve` with its own password), or
//! one already running that the settings point at. Everything nebula does with agents goes through this HTTP API.

use anyhow::{anyhow, bail, Context, Result};
use futures_util::StreamExt;
use rand::RngCore;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::time::Duration;
use tokio::io::{AsyncBufReadExt, BufReader};
use tokio::process::{Child, Command};
use tokio::sync::mpsc;

/// How to reach opencode: start it (the command, e.g. `["opencode"]` or `["wsl.exe", "-e", "opencode"]`) or attach to
/// a server that is already running.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(tag = "mode", rename_all = "lowercase")]
pub enum Launch {
    Spawn {
        command: Vec<String>,
        #[serde(default)]
        env: Vec<(String, String)>,
    },
    Attach {
        url: String,
        #[serde(default)]
        password: String,
    },
}

impl Default for Launch {
    fn default() -> Self {
        Launch::Spawn { command: vec!["opencode".into()], env: vec![] }
    }
}

impl Launch {
    /// Whether the opencode the person chose is there, for the list of commands: (it is there, it answers or can run,
    /// where it is or what is wrong)
    pub async fn found(&self) -> (bool, bool, String) {
        match self {
            Launch::Attach { url, password } => {
                let asked = async { Client::new(url, password)?.info().await };
                match tokio::time::timeout(Duration::from_secs(5), asked).await {
                    Ok(Ok(_)) => (true, true, url.clone()),
                    Ok(Err(e)) => (true, false, format!("no opencode server answers at {url}: {e:#}")),
                    Err(_) => (true, false, format!("no opencode server answers at {url}")),
                }
            }
            Launch::Spawn { command, .. } => {
                let program = resolve_program(command.first().map(String::as_str).unwrap_or_default());
                let at = if program.components().count() > 1 {
                    program.is_file().then(|| program.clone())
                } else {
                    let names = [program.clone(), std::path::PathBuf::from(format!("{}.exe", program.display()))];
                    std::env::var_os("PATH").and_then(|p| std::env::split_paths(&p).flat_map(|d| names.clone().map(|n| d.join(n))).find(|p| p.is_file()))
                };
                match at {
                    Some(p) => (true, true, p.to_string_lossy().into()),
                    None => (false, false, format!("{} was not found", program.display())),
                }
            }
        }
    }
}

/// The program to run for `opencode`: from PATH, else where its installers put it (the OpenCode desktop app's CLI on
/// Windows, `~/.opencode/bin`, `~/.bun/bin`), so a desktop launch without a shell's PATH still finds it. Any other
/// command is run as given.
pub fn resolve_program(program: &str) -> std::path::PathBuf {
    let given = std::path::PathBuf::from(program);
    if program != "opencode" {
        return given;
    }
    let exts: &[&str] = if cfg!(windows) { &[".exe", ".cmd", ".bat"] } else { &[""] };
    if let Some(path) = std::env::var_os("PATH") {
        for dir in std::env::split_paths(&path) {
            for ext in exts {
                let p = dir.join(format!("opencode{ext}"));
                if p.is_file() {
                    return p;
                }
            }
        }
    }
    let home = std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(std::path::PathBuf::from);
    let mut known = vec![];
    if cfg!(windows) {
        if let Some(l) = std::env::var_os("LOCALAPPDATA") {
            known.push(std::path::PathBuf::from(l).join(r"Programs\ai.opencode.desktop\resources\opencode-cli.exe"));
        }
    }
    if let Some(h) = home {
        let exe = if cfg!(windows) { "opencode.exe" } else { "opencode" };
        known.push(h.join(".opencode").join("bin").join(exe));
        known.push(h.join(".bun").join("bin").join(exe));
    }
    known.into_iter().find(|p| p.is_file()).unwrap_or(given)
}

/// The most pages of messages a timeline loads (200 each)
pub const MESSAGE_PAGES: usize = 25;

/// A connection to one opencode server
#[derive(Clone)]
pub struct Client {
    base: String,
    password: String,
    http: reqwest::Client,
}

/// The process of a server nebula started; stopping it ends the server
pub struct Server {
    pub client: Client,
    pub version: String,
    child: Option<Child>,
    /// the last lines it wrote, to say why it ended
    log: std::sync::Arc<parking_lot::Mutex<Vec<String>>>,
    started: std::time::Instant,
}

impl Server {
    /// Starts or attaches to a server for `dir`. `config` is opencode configuration nebula adds (its MCP server), passed
    /// as OPENCODE_CONFIG_CONTENT so the user's own files stay as they are.
    pub async fn start(launch: &Launch, dir: &Path, config: &Value) -> Result<Server> {
        match launch {
            Launch::Attach { url, password } => {
                let client = Client::new(url, password)?;
                let version = client.info().await.with_context(|| format!("no opencode server answers at {url}"))?.version;
                Ok(Server { client, version, child: None, log: Default::default(), started: std::time::Instant::now() })
            }
            Launch::Spawn { command, env } => {
                let (program, args) = command.split_first().ok_or_else(|| anyhow!("the opencode command is empty"))?;
                let password = random_token();
                let port = free_port()?;
                let mut cmd = Command::new(resolve_program(program));
                cmd.args(args)
                    .args(["serve", "--hostname", "127.0.0.1", "--port", &port.to_string()])
                    .current_dir(dir)
                    .env("OPENCODE_SERVER_PASSWORD", &password)
                    .envs(crate::env::for_children())
                    .env("OPENCODE_CONFIG_CONTENT", config.to_string())
                    .env("OPENCODE_CLIENT", "nebula")
                    .stdin(Stdio::null())
                    .stdout(Stdio::piped())
                    .stderr(Stdio::piped())
                    .kill_on_drop(true);
                for (k, v) in env {
                    cmd.env(k, v);
                }
                crate::childguard::prepare(&mut cmd);
                let mut child = cmd.spawn().with_context(|| format!("cannot start {program}: is opencode installed?"))?;
                crate::childguard::adopt(&child);
                // what the server says while it starts, for the error if it never answers
                let log = std::sync::Arc::new(parking_lot::Mutex::new(Vec::<String>::new()));
                for out in [child.stdout.take().map(|s| Box::new(s) as Box<dyn tokio::io::AsyncRead + Send + Unpin>), child.stderr.take().map(|s| Box::new(s) as Box<dyn tokio::io::AsyncRead + Send + Unpin>)].into_iter().flatten() {
                    let log = log.clone();
                    tokio::spawn(async move {
                        let mut lines = BufReader::new(out).lines();
                        while let Ok(Some(line)) = lines.next_line().await {
                            tracing::debug!(target: "opencode", "{line}");
                            let mut l = log.lock();
                            if l.len() >= 40 {
                                l.remove(0);
                            }
                            l.push(line);
                        }
                    });
                }
                let client = Client::new(&format!("http://127.0.0.1:{port}"), &password)?;
                let deadline = tokio::time::Instant::now() + Duration::from_secs(30);
                loop {
                    if let Some(status) = child.try_wait()? {
                        bail!("opencode exited ({status}) before it answered: {}", log.lock().join(" / "));
                    }
                    if let Ok(info) = client.info().await {
                        return Ok(Server { client, version: info.version, child: Some(child), log, started: std::time::Instant::now() });
                    }
                    if tokio::time::Instant::now() > deadline {
                        let _ = child.kill().await;
                        bail!("opencode did not answer within 30 s: {}", log.lock().join(" / "));
                    }
                    tokio::time::sleep(Duration::from_millis(150)).await;
                }
            }
        }
    }

    /// When nebula started it and it has ended: its exit status and its last lines
    pub fn ended(&mut self) -> Option<String> {
        let status = self.child.as_mut()?.try_wait().ok()??;
        let log = self.log.lock();
        let tail = log.iter().rev().take(3).rev().cloned().collect::<Vec<_>>().join(" / ");
        Some(if tail.is_empty() { status.to_string() } else { format!("{status}: {tail}") })
    }

    /// How long it has been up
    pub fn uptime(&self) -> Duration {
        self.started.elapsed()
    }

    pub async fn stop(&mut self) {
        if let Some(mut c) = self.child.take() {
            let _ = c.kill().await;
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
pub struct Info {
    pub version: String,
}

fn random_token() -> String {
    let mut b = [0u8; 24];
    rand::rng().fill_bytes(&mut b);
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn free_port() -> Result<u16> {
    let l = std::net::TcpListener::bind("127.0.0.1:0")?;
    Ok(l.local_addr()?.port())
}

impl Client {
    pub fn new(base: &str, password: &str) -> Result<Client> {
        let http = reqwest::Client::builder().connect_timeout(Duration::from_secs(5)).build()?;
        Ok(Client { base: base.trim_end_matches('/').to_string(), password: password.to_string(), http })
    }

    pub fn base(&self) -> &str {
        &self.base
    }

    fn req(&self, method: reqwest::Method, path: &str) -> reqwest::RequestBuilder {
        let r = self.http.request(method, format!("{}{}", self.base, path));
        if self.password.is_empty() {
            r
        } else {
            r.basic_auth("opencode", Some(&self.password))
        }
    }

    async fn send(&self, r: reqwest::RequestBuilder, what: &str) -> Result<Value> {
        let resp = r.timeout(Duration::from_secs(120)).send().await.with_context(|| format!("{what}: opencode does not answer"))?;
        let status = resp.status();
        let body = resp.bytes().await?;
        let v: Value = if body.is_empty() { Value::Null } else { serde_json::from_slice(&body).unwrap_or_else(|_| Value::String(String::from_utf8_lossy(&body).into_owned())) };
        if !status.is_success() {
            // what opencode says is for the person who asked; where it was said helps only when it says nothing
            if let Some(msg) = v.get("message").and_then(Value::as_str).filter(|m| !m.trim().is_empty()) {
                bail!("opencode: {msg} ({})", status.as_u16());
            }
            bail!("{}: opencode answered {status}: {v}", what.split('?').next().unwrap_or(what));
        }
        Ok(v)
    }

    pub async fn get(&self, path: &str) -> Result<Value> {
        self.send(self.req(reqwest::Method::GET, path), path).await
    }

    pub async fn post(&self, path: &str, body: &Value) -> Result<Value> {
        self.send(self.req(reqwest::Method::POST, path).json(body), path).await
    }

    pub async fn put(&self, path: &str, body: &Value) -> Result<Value> {
        self.send(self.req(reqwest::Method::PUT, path).json(body), path).await
    }

    pub async fn patch(&self, path: &str, body: &Value) -> Result<Value> {
        self.send(self.req(reqwest::Method::PATCH, path).json(body), path).await
    }

    pub async fn delete(&self, path: &str) -> Result<Value> {
        self.send(self.req(reqwest::Method::DELETE, path), path).await
    }

    pub async fn info(&self) -> Result<Info> {
        let v = self.send(self.req(reqwest::Method::GET, "/api/info").timeout(Duration::from_secs(3)), "/api/info").await?;
        Ok(serde_json::from_value(v)?)
    }

    fn data(v: Value) -> Value {
        match v {
            Value::Object(mut m) if m.contains_key("data") => m.remove("data").unwrap_or(Value::Null),
            other => other,
        }
    }

    pub async fn create_session(&self, dir: &Path, model: Option<&ModelRef>, metadata: Value, rules: Value) -> Result<Value> {
        let mut body = json!({ "location": { "directory": dir.to_string_lossy() }, "metadata": metadata });
        if let Some(m) = model {
            body["model"] = serde_json::to_value(m)?;
        }
        // on top of the person's own, and its subagents' too
        if rules.as_array().is_some_and(|r| !r.is_empty()) {
            body["permissions"] = rules;
        }
        Ok(Self::data(self.post("/api/session", &body).await?))
    }

    pub async fn session(&self, id: &str) -> Result<Value> {
        Ok(Self::data(self.get(&format!("/api/session/{id}")).await?))
    }

    pub async fn sessions(&self, dir: &Path) -> Result<Vec<Value>> {
        let mut all = vec![];
        for d in crate::fs::written(dir) {
            let v = Self::data(self.get(&format!("/api/session?directory={}&limit=200", enc(&d))).await?);
            all.extend(v.as_array().cloned().unwrap_or_default());
        }
        Ok(all)
    }

    /// Root sessions (not subagents) anywhere on this opencode, newest first; `search` filters by title
    pub async fn root_sessions(&self, dir: Option<&Path>, search: &str, archived: bool, limit: usize) -> Result<Vec<Value>> {
        let mut q = format!("/api/session?parentID=null&order=desc&limit={limit}&archived={archived}");
        if !search.trim().is_empty() {
            q.push_str(&format!("&search={}", enc(search.trim())));
        }
        let mut all = vec![];
        for d in dir.map_or(vec![String::new()], |d| crate::fs::written(d).iter().map(|d| format!("&directory={}", enc(d))).collect()) {
            let v = Self::data(self.get(&format!("{q}{d}")).await?);
            all.extend(v.as_array().cloned().unwrap_or_default());
        }
        Ok(all)
    }

    /// Moves a session to another folder: its tools work there from its next step on (after the work it is doing)
    pub async fn move_session(&self, id: &str, dir: &Path) -> Result<()> {
        self.post(&format!("/api/session/{id}/move"), &json!({ "directory": dir.to_string_lossy(), "delivery": "queue" })).await?;
        Ok(())
    }

    /// A session's messages, oldest first, page by page (at most `MESSAGE_PAGES` pages of 200)
    pub async fn messages(&self, id: &str) -> Result<Vec<Value>> {
        let mut out = vec![];
        let mut page = self.get(&format!("/api/session/{id}/message?limit=200&order=asc")).await?;
        for _ in 0..MESSAGE_PAGES {
            out.extend(page.get("data").and_then(Value::as_array).cloned().unwrap_or_default());
            match page.pointer("/cursor/next").and_then(Value::as_str) {
                Some(c) if !c.is_empty() => page = self.get(&format!("/api/session/{id}/message?limit=200&cursor={}", enc(c))).await?,
                _ => break,
            }
        }
        Ok(out)
    }

    /// Messages sent but not yet taken by the session (it was busy, or its model did not answer)
    pub async fn inbox(&self, id: &str) -> Result<Vec<Value>> {
        let v = Self::data(self.get(&format!("/api/session/{id}/inbox")).await?);
        Ok(v.as_array().cloned().unwrap_or_default())
    }

    /// A message: its text, the skills to load with it and the files it carries (`{uri, name, mention}`, a `file:` or a
    /// `data:` URL)
    pub async fn prompt(&self, id: &str, text: &str, skills: &[String], files: &[Value]) -> Result<Value> {
        let skills: Vec<Value> = skills.iter().map(|s| json!({ "id": s })).collect();
        let mut body = json!({ "text": text, "skills": skills });
        if !files.is_empty() {
            body["files"] = json!(files);
        }
        Ok(Self::data(self.post(&format!("/api/session/{id}/prompt"), &body).await?))
    }

    /// One of opencode's commands (`/review`, the user's own): `text` is what follows its name
    pub async fn command(&self, id: &str, name: &str, text: &str, files: &[Value]) -> Result<()> {
        let mut body = json!({ "name": name, "text": text });
        if !files.is_empty() {
            body["files"] = json!(files);
        }
        self.post(&format!("/api/session/{id}/command"), &body).await?;
        Ok(())
    }

    /// The background jobs opencode has as running (shell commands, subagents, images…), every session's. It keeps them
    /// on disk: one whose opencode died stays "running" there for ever, so a shell is checked with `shell`.
    pub async fn jobs(&self) -> Result<Vec<Value>> {
        let v = Self::data(self.get("/api/experimental/job?status=running").await?);
        Ok(v.as_array().cloned().unwrap_or_default())
    }

    /// Stops a background job and the work it started. opencode answers the same when there was nothing to stop.
    pub async fn cancel_job(&self, id: &str) -> Result<()> {
        self.post(&format!("/api/experimental/job/{}/cancel", enc(id)), &json!({})).await?;
        Ok(())
    }

    /// What a shell command printed, from byte `cursor` on: `{output, cursor, size, truncated}`
    pub async fn shell_output(&self, dir: &Path, id: &str, cursor: u64, limit: u64) -> Result<Value> {
        let at = enc(&dir.to_string_lossy());
        Ok(Self::data(self.get(&format!("/api/shell/{}/output?location%5Bdirectory%5D={at}&cursor={cursor}&limit={limit}", enc(id))).await?))
    }

    /// A shell command this opencode runs or ran (`{status: running|exited|timeout|killed, exit, time}`); None when it
    /// does not know it: another opencode runs it, or the one that did has ended
    pub async fn shell(&self, dir: &Path, id: &str) -> Result<Option<Value>> {
        match self.get(&format!("/api/shell/{}?location%5Bdirectory%5D={}", enc(id), enc(&dir.to_string_lossy()))).await {
            Ok(v) => Ok(Some(Self::data(v))),
            Err(e) if e.to_string().contains("404") => Ok(None),
            Err(e) => Err(e),
        }
    }

    /// The sessions working right now in this opencode
    pub async fn active(&self) -> Result<std::collections::HashSet<String>> {
        let v = Self::data(self.get("/api/session/active").await?);
        Ok(v.as_object().ok_or_else(|| anyhow!("opencode did not list its active sessions"))?.keys().cloned().collect())
    }

    /// The commands opencode has for a folder: its own, the user's, the folder's
    pub async fn commands(&self, dir: &Path) -> Result<Vec<Value>> {
        let v = Self::data(self.get(&format!("/api/command?{}", at(dir))).await?);
        Ok(v.as_array().cloned().unwrap_or_default())
    }

    /// Text added to a session as context (another agent's findings, the case's catalog): the agent sees it, the
    /// conversation shows it as context, not as the examiner's words
    pub async fn synthetic(&self, id: &str, text: &str, description: &str) -> Result<Value> {
        Ok(Self::data(self.post(&format!("/api/session/{id}/synthetic"), &json!({ "text": text, "description": description, "delivery": "queue" })).await?))
    }

    pub async fn set_instruction(&self, id: &str, key: &str, value: &str) -> Result<()> {
        self.put(&format!("/api/experimental/session/{id}/instructions/entries/{}", enc(key)), &json!({ "value": value })).await?;
        Ok(())
    }

    pub async fn activate_skill(&self, id: &str, skill: &str) -> Result<()> {
        self.post(&format!("/api/experimental/session/{id}/skill"), &json!({ "id": skill })).await?;
        Ok(())
    }

    pub async fn interrupt(&self, id: &str) -> Result<()> {
        self.post(&format!("/api/session/{id}/interrupt"), &json!({})).await?;
        Ok(())
    }

    /// The commands and subagents a session is waiting for go on in the background, and its agent goes on too. Nothing
    /// happens when it waits for none.
    pub async fn background(&self, id: &str) -> Result<()> {
        self.post(&format!("/api/session/{id}/background"), &json!({})).await?;
        Ok(())
    }

    pub async fn set_model(&self, id: &str, model: &ModelRef) -> Result<()> {
        self.post(&format!("/api/session/{id}/model"), &json!({ "model": model })).await?;
        Ok(())
    }

    /// Archives a session in opencode (hidden from its lists), or brings it back
    pub async fn archive(&self, id: &str, archived: bool) -> Result<()> {
        self.patch(&format!("/api/session/{id}"), &json!({ "archived": archived })).await?;
        Ok(())
    }

    /// Marks a message to go back to before it. It and what follows are dropped at the next prompt; the files are not
    /// opencode's to put back here.
    pub async fn revert(&self, id: &str, message: &str) -> Result<()> {
        for wait in [200, 500, 1000, 0] {
            match self.post(&format!("/api/session/{id}/revert/stage"), &json!({ "messageID": message, "files": false })).await {
                // it is still closing the turn that was interrupted
                Err(e) if wait > 0 && format!("{e:#}").contains("409") => tokio::time::sleep(Duration::from_millis(wait)).await,
                r => return r.map(|_| ()),
            }
        }
        Ok(())
    }

    pub async fn unrevert(&self, id: &str) -> Result<()> {
        self.delete(&format!("/api/session/{id}/revert")).await.map(|_| ())
    }

    pub async fn revert_commit(&self, id: &str) -> Result<()> {
        self.post(&format!("/api/session/{id}/revert/commit"), &json!({})).await.map(|_| ())
    }

    pub async fn rename(&self, id: &str, title: &str) -> Result<()> {
        self.patch(&format!("/api/session/{id}"), &json!({ "title": title })).await?;
        Ok(())
    }

    pub async fn reply_permission(&self, id: &str, request: &str, decision: &str) -> Result<()> {
        self.post(&format!("/api/session/{id}/permission/{request}/reply"), &json!({ "decision": decision })).await?;
        Ok(())
    }

    pub async fn diff(&self, id: &str) -> Result<Vec<Value>> {
        let v = Self::data(self.get(&format!("/api/session/{id}/diff")).await?);
        Ok(v.as_array().cloned().unwrap_or_default())
    }

    /// Answers a form (a question with options), field by field; None closes it unanswered
    pub async fn answer_form(&self, id: &str, form: &str, answer: Option<&Value>) -> Result<()> {
        match answer {
            Some(a) => self.post(&format!("/api/session/{id}/form/{form}/reply"), &json!({ "answer": a })).await?,
            None => self.delete(&format!("/api/session/{id}/form/{form}")).await?,
        };
        Ok(())
    }

    /// How full the session's context is, in the shape the UI shows for every engine
    pub async fn context(&self, id: &str) -> Result<Value> {
        let v = Self::data(self.get(&format!("/api/experimental/session/{id}/context/usage")).await?);
        let total = v.get("estimatedTotal").and_then(Value::as_f64).unwrap_or(0.0);
        let max = v.pointer("/window/limit").and_then(Value::as_f64).filter(|m| *m > 0.0);
        let name = |id: &str| match id {
            "baseline" => "System",
            "agents_global" | "agents_local" => "AGENTS.md",
            "mcp" | "cm_catalog" => "Tools",
            "codemode" => "Code mode",
            "chat" => "Messages",
            "agents" => "Subagents",
            "files" => "Files read",
            "shell" => "Commands",
            other => return other[..1].to_uppercase() + &other[1..],
        }
        .to_string();
        let mut parts: Vec<(String, u64)> = vec![];
        for b in v.get("buckets").and_then(Value::as_array).into_iter().flatten() {
            let (Some(id), Some(n)) = (b.get("id").and_then(Value::as_str).filter(|i| i.is_ascii() && !i.is_empty()), b.get("tokens").and_then(Value::as_u64).filter(|n| *n > 0)) else { continue };
            let label = name(id);
            match parts.iter_mut().find(|(l, _)| *l == label) {
                Some(p) => p.1 += n,
                None => parts.push((label, n)),
            }
        }
        Ok(json!({
            "total": total, "max": max, "percentage": max.map(|m| total * 100.0 / m),
            "categories": parts.iter().map(|(l, n)| json!({"name": l, "tokens": n, "kind": "used"})).collect::<Vec<_>>(),
        }))
    }

    pub async fn compact(&self, id: &str) -> Result<()> {
        self.post(&format!("/api/session/{id}/compact"), &json!({})).await?;
        Ok(())
    }

    pub async fn skills(&self, dir: &Path) -> Result<Vec<Value>> {
        let v = Self::data(self.get(&format!("/api/skill?{}", at(dir))).await?);
        Ok(v.as_array().cloned().unwrap_or_default())
    }

    pub async fn models(&self, dir: &Path) -> Result<Vec<Value>> {
        let v = Self::data(self.get(&format!("/api/model?{}", at(dir))).await?);
        Ok(v.as_array().cloned().unwrap_or_default())
    }

    pub async fn default_model(&self, dir: &Path) -> Result<Value> {
        Ok(Self::data(self.get(&format!("/api/model/default?{}", at(dir))).await?))
    }

    /// The server's events, one JSON value each, until the connection ends
    pub async fn events(&self, tx: mpsc::Sender<Value>) -> Result<()> {
        let resp = self.req(reqwest::Method::GET, "/api/event").header("accept", "text/event-stream").send().await?;
        if !resp.status().is_success() {
            bail!("the event stream answered {}", resp.status());
        }
        let mut stream = resp.bytes_stream();
        let mut buf = String::new();
        while let Some(chunk) = stream.next().await {
            buf.push_str(&String::from_utf8_lossy(&chunk?));
            while let Some(end) = buf.find("\n\n") {
                let block: String = buf.drain(..end + 2).collect();
                if let Some(v) = parse_sse(&block) {
                    if tx.send(v).await.is_err() {
                        return Ok(());
                    }
                }
            }
        }
        Ok(())
    }
}

/// One server-sent event's data, as JSON (`data:` lines joined)
pub fn parse_sse(block: &str) -> Option<Value> {
    let data: Vec<&str> = block.lines().filter_map(|l| l.strip_prefix("data:")).map(|l| l.strip_prefix(' ').unwrap_or(l)).collect();
    if data.is_empty() {
        return None;
    }
    serde_json::from_str(&data.join("\n")).ok()
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct ModelRef {
    pub id: String,
    #[serde(rename = "providerID")]
    pub provider_id: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub variant: Option<String>,
}

/// The folder a request is about (opencode answers for the one it was started in otherwise)
pub fn at(dir: &Path) -> String {
    format!("location%5Bdirectory%5D={}", enc(&dir.to_string_lossy()))
}

pub fn enc(s: &str) -> String {
    let mut out = String::new();
    for b in s.bytes() {
        if b.is_ascii_alphanumeric() || b"-_.~".contains(&b) {
            out.push(b as char);
        } else {
            out.push_str(&format!("%{b:02X}"));
        }
    }
    out
}

/// The opencode a test or a benchmark uses: $NEBULA_OPENCODE, else the one on PATH
pub fn opencode_from_env() -> Vec<String> {
    std::env::var("NEBULA_OPENCODE").ok().filter(|s| !s.is_empty()).map(|s| s.split_whitespace().map(str::to_string).collect()).unwrap_or_else(|| vec!["opencode".into()])
}

pub fn workspace_dir(dir: &Path) -> PathBuf {
    crate::fs::real(dir).unwrap_or_else(|_| dir.to_path_buf())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn the_chosen_opencode_is_found() {
        let d = tempfile::tempdir().unwrap();
        let mine = d.path().join("my-opencode");
        let spawn = |p: &Path| Launch::Spawn { command: vec![p.to_string_lossy().into()], env: vec![] };
        assert_eq!(spawn(&mine).found().await, (false, false, format!("{} was not found", mine.display())));
        std::fs::write(&mine, "").unwrap();
        assert_eq!(spawn(&mine).found().await, (true, true, mine.to_string_lossy().into()));
        assert!(!spawn(Path::new("nebula-no-such-program")).found().await.0);
        // a server that is not up is no reason to install anything
        let (there, ok, why) = Launch::Attach { url: format!("http://127.0.0.1:{}", free_port().unwrap()), password: String::new() }.found().await;
        assert!(there && !ok && why.contains("no opencode server answers"), "{why}");
    }

    #[test]
    fn sse_blocks() {
        assert_eq!(parse_sse("event: x\ndata: {\"a\":1}\n\n"), Some(json!({"a": 1})));
        assert_eq!(parse_sse("data:{\"a\":\ndata: 2}\n\n"), Some(json!({"a": 2})));
        assert_eq!(parse_sse(": keep-alive\n\n"), None);
        assert_eq!(parse_sse("data: not json\n\n"), None);
    }

    #[test]
    fn query_encoding() {
        assert_eq!(enc("/home/u/a b"), "%2Fhome%2Fu%2Fa%20b");
        assert_eq!(enc("C:\\x"), "C%3A%5Cx");
    }

    #[test]
    fn launch_shapes() {
        let s: Launch = serde_json::from_value(json!({"mode": "spawn", "command": ["wsl.exe", "-e", "opencode"]})).unwrap();
        assert_eq!(s, Launch::Spawn { command: vec!["wsl.exe".into(), "-e".into(), "opencode".into()], env: vec![] });
        let a: Launch = serde_json::from_value(json!({"mode": "attach", "url": "http://127.0.0.1:4096"})).unwrap();
        assert_eq!(a, Launch::Attach { url: "http://127.0.0.1:4096".into(), password: String::new() });
    }
}
