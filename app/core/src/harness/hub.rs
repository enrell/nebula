//! What the open workspaces share, and the way in: the UI's calls and the agents' MCP calls go to the workspace they are
//! about. One workspace is the one in view; the others keep working behind it.

use super::*;
use crate::engine::Bridge;
use engines::EngineState;

pub(super) struct Shared {
    pub settings: Mutex<Settings>,
    pub tx: broadcast::Sender<Value>,
    pub mcp_url: Mutex<String>,
    pub terms: crate::term::Terms,
    claude: Slot,
    antigravity: Slot,
    /// workspaces whose opencode ended, to start it again (restart_loop)
    pub restart: Mutex<Vec<Project>>,
    pub restart_wake: tokio::sync::Notify,
    /// what the agents ask the person to set
    pub asks: Mutex<Vec<asks::Ask>>,
    /// the open workspaces, in the order they were opened
    projects: Mutex<Vec<Project>>,
    /// the one in view
    active: Mutex<Option<Project>>,
    /// one opens or closes at a time
    opening: tokio::sync::Mutex<()>,
}

/// An engine: the one bridge that runs every workspace's agents of it, so that its limit counts them all
pub(super) struct Slot {
    pub bridge: tokio::sync::Mutex<Option<Arc<Bridge>>>,
    pub state: Mutex<EngineState>,
}

impl Slot {
    fn new(e: Engine) -> Slot {
        Slot { bridge: tokio::sync::Mutex::new(None), state: Mutex::new(EngineState::load(e)) }
    }
}

#[derive(Clone)]
pub struct Hub(Arc<Shared>);

/// The sessions an event names, the one it is about first
fn sessions_of(ev: &Value) -> impl Iterator<Item = &str> {
    ["/data/sessionID", "/data/parentID", "/data/info/sessionID"].into_iter().filter_map(|p| ev.pointer(p).and_then(Value::as_str))
}

impl Shared {
    pub fn projects(&self) -> Vec<Project> {
        self.projects.lock().clone()
    }

    fn active(&self) -> Option<Project> {
        self.active.lock().clone()
    }

    pub fn emit(&self, mut payload: Value, ty: &str) {
        payload["type"] = json!(ty);
        let _ = self.tx.send(payload);
    }

    /// The workspace a session is an agent of, or a subagent or side chat of one of its agents
    pub fn owner(&self, session: &str) -> Option<Project> {
        self.projects().into_iter().find(|p| p.with_ws(|ws| Ok(ws.root_of(session).is_some())).unwrap_or(false))
    }

    /// Everything the UI needs to draw itself: the workspace in view in full, the others by their agents
    pub fn snapshot(&self) -> Value {
        let settings = self.settings.lock().clone();
        let models = Engine::ALL.iter().flat_map(|e| self.slot(*e).state.lock().model_views()).collect();
        let ws = self.active().and_then(|p| p.view(models));
        let view = |e: Engine| self.slot(e).state.lock().view();
        let projects: Vec<Value> = self.projects().iter().filter_map(Project::brief).collect();
        json!({"settings": settings, "workspace": ws, "projects": projects, "envRequests": self.asks.lock().iter().map(asks::Ask::view).collect::<Vec<_>>(), "claude": view(Engine::Claude), "antigravity": view(Engine::Antigravity), "generalDir": modes::general_dir(), "version": env!("CARGO_PKG_VERSION"), "palette": PALETTE})
    }

    pub fn slot(&self, e: Engine) -> &Slot {
        match e {
            Engine::Claude => &self.claude,
            Engine::Antigravity => &self.antigravity,
        }
    }

    /// An engine's bridge when it runs now
    pub async fn running(&self, e: Engine) -> Option<Arc<Bridge>> {
        self.slot(e).bridge.lock().await.clone().filter(|b| b.alive())
    }

    /// An engine's bridge, started on first use and again when it ended
    pub async fn bridge(self: &Arc<Self>, e: Engine) -> Result<Arc<Bridge>> {
        let mut g = self.slot(e).bridge.lock().await;
        if let Some(b) = g.as_ref().filter(|b| b.alive()) {
            return Ok(b.clone());
        }
        let settings = self.settings.lock().engine(e);
        if !settings.enabled {
            bail!("{} is turned off in Settings", e.label());
        }
        let (tx, mut rx) = mpsc::unbounded_channel::<Value>();
        let b = Arc::new(e.start(&settings, tx)?);
        *g = Some(b.clone());
        let sh = self.clone();
        tokio::spawn(async move {
            while let Some(ev) = rx.recv().await {
                sh.engine_event(e, &ev);
            }
        });
        Ok(b)
    }

    fn engine_event(&self, e: Engine, ev: &Value) {
        let ty = ev["type"].as_str().unwrap_or_default();
        match ty.strip_prefix(e.id()).unwrap_or_default() {
            // about the program on this machine, not about one agent
            ".limits" | ".model" => {
                if let Some(p) = self.projects().first() {
                    p.engine_event(e, ev);
                }
            }
            ".ended" => self.projects().iter().for_each(|p| {
                p.engine_event(e, ev);
            }),
            _ => {
                if let Some(p) = sessions_of(ev).find_map(|s| self.owner(s)) {
                    if !p.engine_event(e, ev) {
                        p.on_event(ev);
                    }
                }
            }
        }
    }

    pub async fn stop_engine(&self, e: Engine) {
        // dropped, it is killed, and what it ran ends with it
        self.slot(e).bridge.lock().await.take();
    }
}

impl Hub {
    pub fn new(settings: Settings) -> Hub {
        let (tx, _) = broadcast::channel(4096);
        Hub(Arc::new(Shared {
            settings: Mutex::new(settings),
            tx,
            mcp_url: Mutex::new(String::new()),
            terms: crate::term::Terms::default(),
            claude: Slot::new(Engine::Claude),
            antigravity: Slot::new(Engine::Antigravity),
            restart: Mutex::new(vec![]),
            restart_wake: tokio::sync::Notify::new(),
            asks: Mutex::new(vec![]),
            projects: Mutex::new(vec![]),
            active: Mutex::new(None),
            opening: tokio::sync::Mutex::new(()),
        }))
    }

    pub(super) fn shared(&self) -> &Arc<Shared> {
        &self.0
    }

    pub fn subscribe(&self) -> broadcast::Receiver<Value> {
        self.0.tx.subscribe()
    }

    pub fn set_mcp_url(&self, url: String) {
        *self.0.mcp_url.lock() = url;
    }

    pub fn toast(&self, level: &str, text: impl Into<String>) {
        self.0.emit(json!({"level": level, "text": text.into()}), "toast");
    }

    /// The workspace in view, or one that is not open, for what needs none (settings, the machine's folders)
    fn current(&self) -> Project {
        self.0.active().unwrap_or_else(|| Project::new(self.0.clone(), PathBuf::new()))
    }

    /// Brings a folder's workspace into view, opening it when it is not open yet
    pub async fn open(&self, dir: &Path) -> Result<()> {
        self.bring(dir, "").await.map(|_| ())
    }

    /// `from`: the mode the person is in, which a folder that never had one takes
    async fn bring(&self, dir: &Path, from: &str) -> Result<Project> {
        let dir = crate::opencode::workspace_dir(dir);
        if !dir.is_dir() {
            bail!("{} is not a folder", dir.display());
        }
        let _one = self.0.opening.lock().await;
        let open = self.0.projects().into_iter().find(|p| p.is_at(&dir));
        let p = match open {
            Some(p) => p,
            None => {
                let p = Project::new(self.0.clone(), dir.clone());
                p.open(from).await?;
                self.0.projects.lock().push(p.clone());
                p
            }
        };
        {
            let mut s = self.0.settings.lock();
            s.remember(&dir, &p.mode());
            let _ = s.save();
        }
        self.show(Some(p.clone()));
        Ok(p)
    }

    fn show(&self, p: Option<Project>) {
        *self.0.active.lock() = p;
        self.0.emit(json!({"snapshot": self.0.snapshot()}), "workspace");
    }

    /// Closes a workspace: its opencode and its agents' work end, their conversations stay
    async fn shut(&self, dir: &str) {
        let _one = self.0.opening.lock().await;
        let p = if dir.is_empty() { self.0.active() } else { self.0.projects().into_iter().find(|p| p.is_at(Path::new(dir))) };
        let Some(p) = p else { return };
        p.close().await;
        self.drop_asks(&p.0.dir);
        self.0.projects.lock().retain(|x| !Arc::ptr_eq(&x.0, &p.0));
        let active = self.0.active();
        let next = if active.as_ref().is_some_and(|a| Arc::ptr_eq(&a.0, &p.0)) { self.0.projects().pop() } else { active };
        self.show(next);
    }

    /// Everything stops: nebula is closing
    pub async fn close(&self) {
        let _one = self.0.opening.lock().await;
        for e in Engine::ALL {
            self.0.stop_engine(e).await;
        }
        *self.0.active.lock() = None;
        let all: Vec<Project> = std::mem::take(&mut *self.0.projects.lock());
        futures_util::future::join_all(all.iter().map(Project::close)).await;
    }

    /// One method the UI calls
    pub async fn call(&self, method: &str, p: Value) -> Result<Value> {
        let s = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default();
        let session = s("session");
        match method {
            "app.snapshot" => Ok(self.0.snapshot()),
            "workspace.open" => {
                self.bring(&crate::fs::expand(s("dir")), s("mode")).await?;
                Ok(self.0.snapshot())
            }
            // the conversations that are about no folder
            "workspace.general" => {
                let dir = modes::general_dir();
                std::fs::create_dir_all(&dir)?;
                self.bring(&dir, "general").await?;
                Ok(self.0.snapshot())
            }
            // no workspace in view; the open ones go on
            "workspace.leave" => {
                self.show(None);
                Ok(self.0.snapshot())
            }
            "workspace.mode" => {
                let dir = s("dir");
                let p = self.0.projects().into_iter().find(|p| p.is_at(Path::new(dir))).ok_or_else(|| anyhow!("{dir} is not open"))?;
                p.set_mode(s("mode")).await?;
                {
                    let mut st = self.0.settings.lock();
                    st.remember(&p.0.dir, &p.mode());
                    let _ = st.save();
                }
                self.0.emit(json!({"snapshot": self.0.snapshot()}), "workspace");
                Ok(self.0.snapshot())
            }
            "workspace.close" => {
                self.shut(s("dir")).await;
                Ok(self.0.snapshot())
            }
            _ if method.starts_with("env.") => self.env_call(method, &p).await,
            // an agent taken to another folder, whose workspace comes into view
            "agent.move" => self.move_agent(session, &crate::fs::expand(s("dir"))).await,
            // a session that is an agent of another open workspace: that one comes into view
            "agent.adopt" => match self.0.owner(session).filter(|p| p.with_ws(|ws| Ok(ws.state.agent(session).is_some_and(|a| !a.archived))).unwrap_or(false)) {
                Some(p) => {
                    self.show(Some(p));
                    Ok(json!({"session": session}))
                }
                None => self.current().call(method, p).await,
            },
            "automations.run" => {
                let id = s("id");
                let a = crate::automations::load().into_iter().find(|a| a.id == id).ok_or_else(|| anyhow!("no automation {id}"))?;
                let at = self.0.projects().into_iter().find(|p| p.is_at(Path::new(&a.workspace)));
                at.ok_or_else(|| anyhow!("{} runs in {}: open that workspace first", a.name, a.workspace))?.run_automation(&a).await
            }
            _ => self.0.owner(session).unwrap_or_else(|| self.current()).call(method, p).await,
        }
    }

    async fn move_agent(&self, session: &str, to: &Path) -> Result<Value> {
        let to = crate::opencode::workspace_dir(to);
        if !to.is_dir() {
            bail!("{} is not a folder", to.display());
        }
        if let Some(e) = Engine::of(session) {
            bail!("{} keeps its conversations by folder, so this agent stays in this one: open the other folder and start an agent there", e.program());
        }
        let from = self.0.owner(session).ok_or_else(|| anyhow!("no agent {session}"))?;
        let agent = from.leaving(session)?;
        if from.is_at(&to) {
            bail!("{} is already in {}", agent.name, to.display());
        }
        let there = self.bring(&to, &from.mode()).await?;
        if let Err(e) = there.receive(agent).await {
            self.show(Some(from));
            return Err(e);
        }
        from.forget(session);
        self.show(Some(there));
        Ok(json!({"session": session, "dir": to}))
    }

    /// Starts again the opencode of the workspaces where it ended (the event loop asks; it cannot do it itself)
    pub async fn restart_loop(&self) {
        loop {
            self.0.restart_wake.notified().await;
            let ended = std::mem::take(&mut *self.0.restart.lock());
            for p in ended {
                if self.0.projects().iter().any(|x| Arc::ptr_eq(&x.0, &p.0)) {
                    if let Err(e) = p.revive().await {
                        self.toast("error", format!("opencode did not start again: {e:#}"));
                    }
                }
            }
        }
    }

    /// Checks the background work now and then while there is some
    pub async fn background_loop(&self) {
        loop {
            tokio::time::sleep(Duration::from_secs(15)).await;
            for p in self.0.projects().iter().filter(|p| p.has_background()) {
                p.sync_background().await;
            }
        }
    }

    /// Runs the automations that are due, every half minute, for as long as the hub lives: each in its own workspace,
    /// while that is open
    pub async fn automation_loop(&self) {
        loop {
            tokio::time::sleep(Duration::from_secs(30)).await;
            let now = now_ms();
            for a in crate::automations::load().into_iter().filter(|a| a.due(now)) {
                let Some(p) = self.0.projects().into_iter().find(|p| p.is_at(Path::new(&a.workspace))) else { continue };
                if let Err(e) = p.run_automation(&a).await {
                    tracing::warn!("automation {} failed: {e:#}", a.name);
                }
            }
        }
    }

    /// The workspace an agent's MCP call is about; opencode's older versions do not say which session calls
    fn caller(&self, session: &str) -> Project {
        self.0.owner(session).unwrap_or_else(|| self.current())
    }
}

impl crate::mcp::Host for Hub {
    fn catalog_put(&self, session: &str, kind: &str, key: &str, fields: Map<String, Value>) -> Result<String, String> {
        self.caller(session).catalog_put(session, kind, key, fields)
    }
    fn catalog_text(&self, session: &str, kind: Option<&str>) -> String {
        self.caller(session).catalog_text(session, kind)
    }
    fn playbook_step(&self, session: &str, step: usize, state: &str, note: &str) -> Result<String, String> {
        self.caller(session).playbook_step(session, step, state, note)
    }
    fn agents_text(&self, session: &str) -> String {
        self.caller(session).agents_text(session)
    }
    fn automation_put(&self, session: &str, name: &str, prompt: &str, schedule: &Value) -> Result<String, String> {
        self.caller(session).automation_put(session, name, prompt, schedule)
    }
    fn board_text(&self, session: &str) -> String {
        self.caller(session).board_text()
    }
    fn task_put(&self, session: &str, card: &Value) -> Result<String, String> {
        self.caller(session).task_put(session, card)
    }
    fn task_report(&self, session: &str, report: &Value) -> Result<String, String> {
        self.caller(session).task_report(session, report)
    }
    fn task_verdict(&self, session: &str, verdict: &Value) -> Result<String, String> {
        self.caller(session).task_verdict(session, verdict)
    }
    fn env_request(&self, session: &str, name: &str, reason: &str, link: &str, replace: bool) -> Result<String, String> {
        Hub::env_request(self, session, name, reason, link, replace)
    }
}
