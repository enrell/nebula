//! An agent that needs a key asks the person for it (`nebula_env_request`): nebula shows its name and the reason, the
//! person pastes the value or closes the question, and the agent is told only which of the two happened.

use super::*;
use std::sync::mpsc as sync;

/// How long the tool's call waits for the answer. Engines give up on a call after a while, so past this the agent goes
/// on and is told by message.
const WAIT: Duration = Duration::from_secs(50);

pub(super) struct Ask {
    id: String,
    name: String,
    reason: String,
    link: String,
    session: String,
    dir: PathBuf,
    /// the agent's letter and name
    who: (String, String),
    at: f64,
    tx: Option<sync::Sender<bool>>,
}

impl Ask {
    pub fn view(&self) -> Value {
        json!({"id": self.id, "name": self.name, "reason": self.reason, "link": self.link, "session": self.session, "dir": self.dir, "letter": self.who.0, "agent": self.who.1, "at": self.at})
    }
}

fn told(name: &str, saved: bool) -> String {
    if saved {
        format!("{name} is saved in the person's environment. You are not told its value, and you do not need it: use the variable by name, and never print it. {}", crate::env::how_to_load(name))
    } else {
        format!("The person closed the request for {name} without giving it. Go on without it, or say what cannot be done without it. Ask again only if they tell you to.")
    }
}

impl Hub {
    /// Runs on a thread that may wait
    pub(super) fn env_request(&self, session: &str, name: &str, reason: &str, link: &str, replace: bool) -> Result<String, String> {
        let name = name.trim();
        if let Some(why) = crate::env::refused(name) {
            return Err(why);
        }
        if reason.trim().is_empty() {
            return Err("say in `reason` what you need it for: the person decides by it".into());
        }
        if !replace && (std::env::var_os(name).is_some_and(|v| !v.is_empty()) || crate::env::get(name).ok().flatten().is_some()) {
            return Ok(format!("{name} is already set. If it does not work, say so with replace: true to ask for a new one. {}", crate::env::how_to_load(name)));
        }
        let sh = self.shared();
        let p = sh.owner(session).ok_or("nebula cannot tell which agent is asking")?;
        let who = p.with_ws(|ws| ws.root_of(session).and_then(|r| ws.state.agent(&r)).map(|a| (a.letter.clone(), a.name.clone())).ok_or_else(|| anyhow!("no agent"))).map_err(|e| e.to_string())?;
        let (tx, rx) = sync::channel();
        let id = format!("env_{}", random_id());
        {
            let mut asks = sh.asks.lock();
            if asks.iter().any(|a| a.name == name) {
                return Ok(format!("The person is already being asked for {name}. Go on with what does not need it, or end your turn."));
            }
            let link = if link.starts_with("https://") { link.chars().take(500).collect() } else { String::new() };
            asks.push(Ask { id: id.clone(), name: name.into(), reason: reason.trim().chars().take(400).collect(), link, session: session.into(), dir: p.0.dir.clone(), who, at: now_ms(), tx: Some(tx) });
        }
        self.emit_asks();
        match rx.recv_timeout(WAIT) {
            Ok(saved) => return Ok(told(name, saved)),
            Err(_) => {
                let mut asks = sh.asks.lock();
                match asks.iter_mut().find(|a| a.id == id) {
                    // still open: whoever answers it now tells the agent by message
                    Some(a) => a.tx = None,
                    // answered in the meantime
                    None => return rx.try_recv().map(|saved| told(name, saved)).map_err(|_| "the request ended".into()),
                }
            }
        }
        Ok(format!("The person has not answered yet; the request for {name} stays on their screen. Go on with what does not need it, or end your turn: a message tells you when it is answered."))
    }

    fn emit_asks(&self) {
        let asks: Vec<Value> = self.shared().asks.lock().iter().map(Ask::view).collect();
        self.shared().emit(json!({"requests": asks}), "env.requests");
    }

    /// The person's answer: a value, saved before the agent is told, or none
    pub(super) async fn env_answer(&self, id: &str, value: Option<String>) -> Result<Value> {
        let name = self.shared().asks.lock().iter().find(|a| a.id == id).map(|a| a.name.clone()).ok_or_else(|| anyhow!("this request was already answered"))?;
        if let Some(v) = &value {
            self.env_set(&name, v).await?;
        }
        let ask = {
            let mut asks = self.shared().asks.lock();
            let i = asks.iter().position(|a| a.id == id).ok_or_else(|| anyhow!("this request was already answered"))?;
            let a = asks.remove(i);
            // sent under the lock: the thread that waits looks for the request under it too
            if let Some(tx) = &a.tx {
                let _ = tx.send(value.is_some());
            }
            a
        };
        self.emit_asks();
        if ask.tx.is_none() {
            if let Some(p) = self.shared().owner(&ask.session) {
                let text = format!("[nebula] {}", told(&ask.name, value.is_some()));
                let root = p.with_ws(|ws| Ok(ws.root_of(&ask.session)))?.unwrap_or(ask.session.clone());
                p.call("agent.prompt", json!({"session": root, "text": text})).await?;
            }
        }
        Ok(Value::Null)
    }

    async fn env_set(&self, name: &str, value: &str) -> Result<()> {
        let (n, v) = (name.to_string(), value.trim().to_string());
        tokio::task::spawn_blocking(move || crate::env::set(&n, &v)).await??;
        self.env_changed(name).await;
        Ok(())
    }

    /// Claude and Antigravity agents started from now on have the change; opencode's programs have the environment it started with
    async fn env_changed(&self, name: &str) {
        let value = crate::env::get(name).ok().flatten();
        for e in Engine::ALL {
            if let Some(b) = self.shared().running(e).await {
                let _ = b.call("env", json!({"name": name, "value": value})).await;
            }
        }
        if self.shared().settings.lock().connectors.iter().any(|c| c.env.iter().any(|n| n == name)) {
            for p in self.shared().projects() {
                p.sync_connectors().await;
            }
        }
    }

    pub(super) async fn env_call(&self, method: &str, p: &Value) -> Result<Value> {
        let s = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        match method {
            "env.list" => Ok(json!(tokio::task::spawn_blocking(crate::env::list).await??)),
            "env.set" => self.env_set(&s("name"), &s("value")).await.map(|_| Value::Null),
            "env.remove" => {
                let name = s("name");
                let n = name.clone();
                tokio::task::spawn_blocking(move || crate::env::remove(&n)).await??;
                self.env_changed(&name).await;
                Ok(Value::Null)
            }
            // shown to the person, on their click
            "env.reveal" => {
                let n = s("name");
                Ok(json!(tokio::task::spawn_blocking(move || crate::env::get(&n)).await??))
            }
            "env.answer" => self.env_answer(&s("id"), p.get("value").and_then(Value::as_str).map(str::to_string)).await,
            _ => Err(anyhow!("unknown method {method}")),
        }
    }

    /// The requests of agents that are gone
    pub(super) fn drop_asks(&self, dir: &Path) {
        let before = self.shared().asks.lock().len();
        self.shared().asks.lock().retain(|a| a.dir != dir);
        if self.shared().asks.lock().len() != before {
            self.emit_asks();
        }
    }
}
