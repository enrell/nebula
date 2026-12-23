//! What the harness does differently for an agent of another engine than opencode (see crate::engine): how it starts, takes
//! messages, answers permissions and questions, changes model and mode, and is read back. Everything the UI shows about
//! it (timeline, activity, subagents, background work) goes through the same code as an opencode agent.

use super::*;
use crate::engine::Bridge;

/// What nebula knows about an engine's program on this machine
pub(super) struct EngineState {
    engine: Engine,
    /// off | starting | ready | signed-out | failed
    pub status: String,
    pub error: Option<String>,
    pub plan: Value,
    /// what to know about its version, when it is not of the kind nebula was made for
    pub note: Value,
    pub models: Vec<Value>,
    /// each workspace's commands: a project has some of its own
    pub commands: HashMap<PathBuf, Vec<Value>>,
    /// the plan's usage limits, as last told
    pub limits: Value,
    /// model id -> {context, output}: a model's limits are told only once an agent has used it
    pub known: Map<String, Value>,
}

fn known_path(e: Engine) -> PathBuf {
    crate::state::config_dir().join(format!("{}-models.json", e.id()))
}

impl EngineState {
    pub fn load(engine: Engine) -> EngineState {
        let known = std::fs::read(known_path(engine)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
        EngineState {
            engine,
            status: "off".into(),
            error: None,
            plan: Value::Null,
            note: Value::Null,
            models: vec![],
            commands: HashMap::new(),
            limits: Value::Null,
            known,
        }
    }

    pub fn view(&self) -> Value {
        json!({"status": self.status, "error": self.error, "plan": self.plan, "note": self.note, "limits": self.limits})
    }

    /// Its models in the shape of opencode's, under nebula's own provider name
    pub fn model_views(&self) -> Vec<Value> {
        self.models
            .iter()
            .map(|m| {
                let known = m.get("resolved").and_then(Value::as_str).and_then(|r| self.known.get(r));
                json!({
                    "id": m["id"], "providerID": self.engine.id(), "name": m["name"], "description": m["description"], "older": m["older"],
                    "free": false, "image": true, "variants": m["efforts"],
                    "context": known.map(|k| k["context"].clone()), "output": known.map(|k| k["output"].clone()),
                })
            })
            .collect()
    }
}

/// "default" is the program's own choice, the one it makes when it is told nothing
fn model_id(m: Option<&ModelRef>) -> &str {
    m.map(|m| m.id.as_str()).filter(|id| *id != "default").unwrap_or_default()
}

fn effort(m: Option<&ModelRef>) -> &str {
    m.and_then(|m| m.variant.as_deref()).unwrap_or_default()
}

pub(super) const SIDE_MODE: &str = "dontAsk";

impl Project {
    fn emit_engine(&self, e: Engine) {
        let v = self.0.sh.slot(e).state.lock().view();
        self.emit("engine", json!({"engine": e.id(), "state": v}));
    }

    /// The bridge of the engine a session runs on
    async fn bridge_of(&self, session: &str) -> Result<Arc<Bridge>> {
        self.0.sh.bridge(Engine::of(session).ok_or_else(|| anyhow!("{session} is opencode's"))?).await
    }

    /// Events only these engines have; false for those opencode has too
    pub(super) fn engine_event(&self, e: Engine, ev: &Value) -> bool {
        let ty = ev.get("type").and_then(Value::as_str).unwrap_or_default().strip_prefix(e.id()).unwrap_or_default();
        let d = &ev["data"];
        let session = d["sessionID"].as_str().unwrap_or_default().to_string();
        match ty {
            ".context" => {
                let _ = self.with_ws(|ws| {
                    ws.contexts.insert(session.clone(), d["context"].clone());
                    Ok(())
                });
                self.emit("context", json!({"session": session, "context": d["context"]}));
            }
            ".limits" => {
                self.0.sh.slot(e).state.lock().limits = d["limits"].clone();
                self.emit_engine(e);
            }
            ".model" => {
                let (id, v) = (d["id"].as_str().unwrap_or_default().to_string(), json!({"context": d["context"], "output": d["output"]}));
                let known = {
                    let mut st = self.0.sh.slot(e).state.lock();
                    if st.known.get(&id) == Some(&v) {
                        return true;
                    }
                    st.known.insert(id, v);
                    st.known.clone()
                };
                let _ = crate::catalog::write_atomic(&known_path(e), &serde_json::to_vec_pretty(&known).unwrap_or_default());
                self.emit("lists", json!({"snapshot": self.snapshot()}));
            }
            ".mode" => {
                let _ = self.with_ws(|ws| {
                    if let Some(a) = ws.state.agent_mut(&session) {
                        a.mode = d["mode"].as_str().unwrap_or("default").into();
                    }
                    Self::save_state(ws);
                    Ok(())
                });
                self.emit_agent(&session);
            }
            ".init" => {}
            // something the person should know about this agent
            ".notice" => self.toast("warn", d["text"].as_str().unwrap_or_default()),
            ".ended" => {
                let why = d["error"].as_str().filter(|e| !e.is_empty()).unwrap_or("it stopped").to_string();
                let busy = self
                    .with_ws(|ws| Ok(ws.activity.iter().filter(|(s, a)| Engine::of(s) == Some(e) && matches!(a.state.as_str(), "working" | "waiting") && !a.question).map(|(s, _)| s.clone()).collect::<Vec<_>>()))
                    .unwrap_or_default();
                for s in busy {
                    self.on_event(&json!({"type": "session.execution.failed", "data": {"sessionID": s, "error": {"message": format!("nebula's {} engine ended: {why}", e.label())}}}));
                }
            }
            _ => return false,
        }
        true
    }

    /// Asks an engine's program what it offers here: models, commands and the plan. It sends no message to any model.
    pub(super) async fn engine_lists(&self, e: Engine) {
        let (dir, enabled) = (self.ws_dir(), self.0.sh.settings.lock().engine(e).enabled);
        let Ok(dir) = dir else { return };
        if !enabled {
            *self.0.sh.slot(e).state.lock() = EngineState::load(e);
            self.emit("lists", json!({"snapshot": self.snapshot()}));
            return;
        }
        {
            let mut st = self.0.sh.slot(e).state.lock();
            if st.status != "ready" {
                st.status = "starting".into();
            }
        }
        let r = async { self.0.sh.bridge(e).await?.call("lists", json!({"dir": dir.clone()})).await }.await;
        {
            let mut st = self.0.sh.slot(e).state.lock();
            match r {
                Ok(l) => {
                    let acc = &l["account"];
                    let signed = !acc["plan"].is_null() || acc["apiKey"] == true || !matches!(acc["provider"].as_str(), None | Some("firstParty"));
                    st.status = if signed { "ready" } else { "signed-out" }.into();
                    st.error = None;
                    st.plan = acc["plan"].clone();
                    st.note = l["note"].clone();
                    st.models = l["models"].as_array().cloned().unwrap_or_default();
                    st.commands.insert(dir, l["commands"].as_array().cloned().unwrap_or_default());
                }
                Err(why) => {
                    st.status = "failed".into();
                    st.error = Some(format!("{why:#}"));
                }
            }
        }
        self.emit_engine(e);
        self.emit("lists", json!({"snapshot": self.snapshot()}));
    }

    /// The conversations its engine has of an agent, the one it is in first (a subagent's: its agent's)
    fn conversations(ws: &Ws, session: &str) -> Vec<String> {
        let own = engine::parts(session).0;
        let agent = Engine::of(session).and_then(|e| ws.state.agent(&e.session_from(own)));
        agent.iter().flat_map(|a| a.trail.iter().rev().cloned()).chain([own.to_string()]).collect()
    }

    fn conversation(&self, session: &str) -> String {
        self.with_ws(|ws| Ok(Self::conversations(ws, session).swap_remove(0))).unwrap_or_else(|_| engine::parts(session).0.to_string())
    }

    /// The agent goes on in a conversation that ends before a message
    pub(super) async fn engine_rewind(&self, session: &str, at: &crate::history::At) -> Result<()> {
        self.engine_close(session).await;
        let b = self.bridge_of(session).await?;
        let (was, dir) = (self.conversation(session), self.dir_of(session)?);
        let title = self.with_ws(|ws| Ok(ws.state.agent(session).map(|a| format!("{} · {}", a.letter, a.name))))?;
        let r = b.call("session.rewind", json!({"uuid": was, "dir": dir, "message": at.message, "mark": at.mark, "after": at.after, "title": title})).await?;
        let new = r["uuid"].as_str().ok_or_else(|| anyhow!("no conversation came back"))?.to_string();
        self.with_ws(|ws| {
            ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent {session}"))?.trail.push(new);
            Ok(())
        })?;
        // out of its program's own list, not gone
        let _ = b.call("session.archive", json!({"uuid": was, "archived": true})).await;
        Ok(())
    }

    pub(super) async fn engine_unrewind(&self, session: &str) -> Result<()> {
        self.engine_close(session).await;
        let dropped = self.with_ws(|ws| Ok(ws.state.agent_mut(session).and_then(|a| a.trail.pop())))?;
        let b = self.bridge_of(session).await?;
        if let Some(id) = dropped {
            let _ = b.call("session.archive", json!({"uuid": id, "archived": true})).await;
        }
        let _ = b.call("session.archive", json!({"uuid": self.conversation(session), "archived": false})).await;
        Ok(())
    }

    /// The bridge with this session told to it: its folder, model, mode and instructions
    async fn engine_session(&self, session: &str) -> Result<Arc<Bridge>> {
        if engine::parts(session).1.is_some() {
            bail!("this subagent takes no messages of its own: write to the agent that launched it");
        }
        let e = Engine::of(session).ok_or_else(|| anyhow!("{session} is opencode's"))?;
        let b = self.0.sh.bridge(e).await?;
        if b.opened().lock().contains(session) {
            return Ok(b);
        }
        let mcp = self.mcp_url();
        let connectors = [false, true].map(|board| self.engine_connectors(board));
        let (setup, how) = self.with_ws(|ws| {
            let side = ws.children.get(session).filter(|s| s.side).map(|s| s.parent.clone());
            let owner = side.as_deref().unwrap_or(session);
            let a = ws.state.agent(owner).ok_or_else(|| anyhow!("no agent {session}"))?;
            let model = a.model.as_ref().filter(|m| m.provider_id == e.id());
            let mut how = vec![];
            let (allow, deny) = tasks::claude_limits(if side.is_some() { "" } else { &a.role });
            if side.is_some() {
                how.push(("nebula-side", side_instructions(&a.letter, &a.name)));
            } else {
                how.push(("nebula", instructions_in(ws.state.mode(), &ws.dir, a.task > 0)));
                if !a.goal.is_empty() {
                    how.push(("nebula-goal", goal_instructions(&a.goal)));
                }
                if !a.role.is_empty() {
                    how.push(("nebula-role", Self::role_instructions(&a.role).to_string()));
                }
                if let Some(pb) = a.playbook.as_ref().and_then(|r| ws.playbooks.iter().find(|p| p.id == r.id)) {
                    how.push(("nebula-playbook", playbooks::instructions(pb)));
                }
            }
            Ok((
                json!({
                    "session": session, "uuid": Self::conversations(ws, session)[0], "dir": ws.dir_of(session),
                    "model": model_id(model), "effort": effort(model),
                    "mode": if side.is_some() { SIDE_MODE } else { a.mode.as_str() },
                    // the address tells nebula which agent calls its tools
                    "mcp": if side.is_some() || mcp.is_empty() { String::new() } else { format!("{mcp}&session={session}") },
                    "connectors": if side.is_some() { Value::Null } else { connectors[usize::from(a.task > 0)].clone() },
                    "allow": allow, "deny": deny, "role": a.role,
                    "title": if side.is_some() { format!("{} · side chat", a.letter) } else { format!("{} · {}", a.letter, a.name) },
                }),
                how,
            ))
        })?;
        b.call("session.open", setup).await?;
        for (key, text) in how {
            b.call("session.instruct", json!({"session": session, "key": key, "text": text})).await?;
        }
        b.opened().lock().insert(session.to_string());
        Ok(b)
    }

    /// The connectors as the bridge takes them. An agent of the board works on a copy, so it goes without the one of an
    /// open editor.
    fn engine_connectors(&self, board: bool) -> Value {
        let mut on = self.mcp_on();
        on.retain(|c| !(board && crate::unreal::is_editor(c)));
        let vars = crate::env::for_children();
        let all = self.0.sh.settings.lock().connectors.clone();
        json!({
            "on": on.iter().map(|c| (c.id.clone(), c.for_engines(&vars))).collect::<Map<_, _>>(),
            "off": all.iter().filter(|c| !on.contains(c)).map(|c| &c.id).collect::<Vec<_>>(),
            "ask": on.iter().filter(|c| c.ask).map(|c| &c.id).collect::<Vec<_>>(),
        })
    }

    pub(super) async fn sync_engine_connectors(&self) {
        let mcp = self.mcp_url();
        let sessions: Vec<(String, bool)> = self.with_ws(|ws| Ok(ws.state.agents.iter().filter(|a| engine::bridged(&a.session)).map(|a| (a.session.clone(), a.task > 0)).collect())).unwrap_or_default();
        for (s, board) in sessions {
            if let Some(b) = self.engine_open(&s).await {
                let _ = b.call("session.configure", json!({"session": s, "connectors": self.engine_connectors(board), "mcp": if mcp.is_empty() { mcp.clone() } else { format!("{mcp}&session={s}") }})).await;
            }
        }
    }

    /// Whether the bridge already knows this session: otherwise what changed is told when it first does
    async fn engine_open(&self, session: &str) -> Option<Arc<Bridge>> {
        self.0.sh.running(Engine::of(session)?).await.filter(|b| b.opened().lock().contains(session))
    }

    pub(super) async fn engine_instruct(&self, session: &str, key: &str, text: &str) -> Result<()> {
        if let Some(b) = self.engine_open(session).await {
            b.call("session.instruct", json!({"session": session, "key": key, "text": text})).await?;
        }
        Ok(())
    }

    pub(super) async fn engine_rename(&self, session: &str, title: &str) -> Result<()> {
        let dir = self.dir_of(session)?;
        self.bridge_of(session).await?.call("session.rename", json!({"uuid": self.conversation(session), "dir": dir, "title": title})).await?;
        Ok(())
    }

    pub(super) async fn engine_interrupt(&self, session: &str) -> Result<()> {
        // a subagent stops as the task it is
        if engine::parts(session).1.is_some() {
            let root = self.with_ws(|ws| ws.root_of(session).ok_or_else(|| anyhow!("no agent {session}")))?;
            let task = self.with_ws(|ws| Ok(ws.children.get(session).map(|s| s.task.clone()).unwrap_or_default()))?;
            if let Some(b) = self.engine_open(&root).await {
                b.call("task.stop", json!({"session": root, "task": task})).await?;
            }
            return Ok(());
        }
        if let Some(b) = self.engine_open(session).await {
            b.call("session.interrupt", json!({"session": session})).await?;
        }
        Ok(())
    }

    /// The process that served an agent goes with it; its conversation stays with its program
    pub(super) async fn engine_close(&self, session: &str) {
        if let Some(b) = self.engine_open(session).await {
            let _ = b.call("session.close", json!({"session": session})).await;
            b.opened().lock().remove(session);
        }
    }

    /// The methods that mean something else for such an agent; None for the rest
    pub(super) async fn engine_call(&self, method: &str, p: &Value) -> Option<Result<Value>> {
        let session = p.get("session").and_then(Value::as_str).filter(|s| engine::bridged(s))?.to_string();
        Some(match method {
            "agent.interrupt" => self.engine_interrupt(&session).await.map(|_| json!(true)),
            "agent.background" => {
                // a subagent's command is among its agent's own
                let root = self.with_ws(|ws| ws.root_of(&session).ok_or_else(|| anyhow!("no agent {session}")));
                match root {
                    Ok(root) => match self.engine_open(&root).await {
                        Some(b) => b.call("session.background", json!({"session": root})).await,
                        None => Ok(json!(false)),
                    },
                    Err(e) => Err(e),
                }
            }
            "agent.model" => self.engine_model(&session, p).await,
            "agent.mode" => self.engine_mode(&session, p.get("mode").and_then(Value::as_str).unwrap_or_default()).await,
            "agent.permission" => self.engine_permission(&session, p).await,
            "agent.skill" => self.engine_skill(&session, p.get("skill").and_then(Value::as_str).unwrap_or_default()).await,
            "agent.context" => self.engine_context(&session).await,
            "agent.compact" => self.engine_send(&session, "/compact", &[], "/compact").await,
            "agent.diff" => self.engine_diff(&session).await,
            "agent.adopt" => self.engine_adopt(&session).await,
            "sessions.archive" => {
                let archived = p.get("archived").and_then(Value::as_bool).unwrap_or(true);
                async { self.bridge_of(&session).await?.call("session.archive", json!({"uuid": self.conversation(&session), "archived": archived})).await }.await
            }
            "commands.list" => Ok(json!(self.0.sh.slot(Engine::of(&session)?).state.lock().commands.get(&self.0.dir).cloned().unwrap_or_default())),
            _ => return None,
        })
    }

    async fn engine_model(&self, session: &str, p: &Value) -> Result<Value> {
        let m: ModelRef = serde_json::from_value(p.get("model").cloned().unwrap_or_default()).context("model")?;
        if let Some(e) = Engine::of(session).filter(|e| e.id() != m.provider_id) {
            bail!("this agent runs on {}: start another agent to use {}", e.program(), m.id);
        }
        if let Some(b) = self.engine_open(session).await {
            b.call("session.configure", json!({"session": session, "model": model_id(Some(&m)), "effort": effort(Some(&m))})).await?;
        }
        self.with_ws(|ws| {
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent {session}"))?;
            a.model = Some(m.clone());
            ws.sessions.insert(session.to_string(), json!({"model": m}));
            Self::save_state(ws);
            Ok(())
        })?;
        self.emit_agent(session);
        Ok(json!(true))
    }

    async fn engine_mode(&self, session: &str, mode: &str) -> Result<Value> {
        if !Engine::of(session).is_some_and(|e| e.takes_mode(mode)) {
            bail!("unknown mode {mode:?}");
        }
        if mode == engine::BYPASS && self.with_ws(|ws| Ok(ws.state.agent(session).is_some_and(|a| a.task > 0)))? {
            bail!("an agent of the board always asks for what its role does not allow");
        }
        if let Some(b) = self.engine_open(session).await {
            b.call("session.configure", json!({"session": session, "mode": mode})).await?;
        }
        self.with_ws(|ws| {
            ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent {session}"))?.mode = mode.into();
            Self::save_state(ws);
            Ok(())
        })?;
        self.emit_agent(session);
        Ok(json!(true))
    }

    async fn engine_permission(&self, session: &str, p: &Value) -> Result<Value> {
        let decision = p.get("decision").and_then(Value::as_str).unwrap_or_default();
        if !matches!(decision, "once" | "always" | "reject") {
            bail!("unknown decision {decision:?}");
        }
        // what a subagent asks comes through its agent's process
        let root = self.with_ws(|ws| ws.root_of(session).ok_or_else(|| anyhow!("no agent {session}")))?;
        let b = self.engine_open(&root).await.ok_or_else(|| anyhow!("nothing is waiting for that answer"))?;
        b.call("session.reply", json!({"session": root, "request": p.get("request"), "decision": decision, "answers": p.get("answers"), "message": p.get("message")})).await
    }

    async fn engine_skill(&self, session: &str, skill: &str) -> Result<Value> {
        self.engine_note(session, &format!("The examiner wants you to work with the skill \"{skill}\" from here on: load it before you go on."), &format!("skill {skill}")).await?;
        self.with_ws(|ws| {
            if let Some(a) = ws.state.agent_mut(session).filter(|a| !a.skills.iter().any(|s| s == skill)) {
                a.skills.push(skill.to_string());
            }
            Self::save_state(ws);
            Ok(())
        })?;
        self.emit_agent(session);
        Ok(json!(true))
    }

    /// Context for the agent, which goes with its next message; the timeline shows it now
    pub(super) async fn engine_note(&self, session: &str, text: &str, what: &str) -> Result<()> {
        self.engine_session(session).await?.call("session.note", json!({"session": session, "text": text})).await?;
        self.on_event(&json!({"type": "session.inbox.enqueued", "data": {"sessionID": session, "item": {"id": format!("cc-note-{}", random_id()), "type": "synthetic", "payload": {"text": text, "description": what}}}}));
        Ok(())
    }

    /// Sends a message. `shown` is what the conversation shows for it.
    pub(super) async fn engine_send(&self, session: &str, text: &str, files: &[Value], shown: &str) -> Result<Value> {
        let b = self.engine_session(session).await?;
        // Claude Code keeps it by this id, for the way back to it
        let id = engine::parts(&Engine::Claude.new_session()).0.to_string();
        // shown first, so nothing the agent says comes before the message it answers
        self.on_event(&json!({"type": "session.inbox.enqueued", "data": {"sessionID": session, "item": {"id": id, "type": "user", "payload": {"text": shown, "files": files}}}}));
        match b.call("session.prompt", json!({"session": session, "id": id, "text": text, "files": files})).await {
            Ok(r) => {
                if r["state"] == "waiting" {
                    let change = self.with_ws(|ws| {
                        let working = ws.activity.get(session).is_some_and(|a| a.state == "working");
                        Ok(ws.timelines.get_mut(session).filter(|_| !working).and_then(|t| t.queue(&id)))
                    })?;
                    if let Some(c) = change {
                        self.emit("timeline", json!({"session": session, "changes": [c]}));
                    }
                    let e = Engine::of(session).unwrap_or(Engine::Claude);
                    let over = self.0.sh.slot(e).state.lock().limits["status"] == "rejected";
                    self.toast("info", if over { format!("Your {} plan's limit was reached: this agent starts when it resets.", e.label()) } else { format!("This agent starts when another {} agent finishes: Settings has the limit.", e.label()) });
                }
                Ok(json!({"id": id, "state": r["state"]}))
            }
            Err(e) => {
                let _ = self.with_ws(|ws| {
                    if let Some(t) = ws.timelines.get_mut(session) {
                        t.remove(&id);
                    }
                    Ok(())
                });
                self.emit("timeline.reset", json!({"session": session}));
                Err(e)
            }
        }
    }

    async fn engine_context(&self, session: &str) -> Result<Value> {
        if let Some(b) = self.engine_open(session).await {
            let c = b.call("session.context", json!({"session": session})).await?;
            if !c.is_null() {
                self.with_ws(|ws| {
                    ws.contexts.insert(session.to_string(), c.clone());
                    Ok(())
                })?;
                return Ok(c);
            }
        }
        self.with_ws(|ws| Ok(ws.contexts.get(session).cloned().unwrap_or(Value::Null)))
    }

    /// A conversation read back from what its program stored
    pub(super) async fn engine_timeline(&self, session: &str) -> Result<()> {
        let tool = engine::parts(session).1;
        let dir = self.dir_of(session)?;
        // what a subagent said stays with the conversation that launched it
        let all = self.with_ws(|ws| Ok(Self::conversations(ws, session)))?;
        let r = self.bridge_of(session).await?.call("session.messages", json!({"session": session, "uuid": all[0], "before": all[1..], "dir": dir, "tool": tool})).await?;
        let t = Timeline::from_messages(r["messages"].as_array().map(Vec::as_slice).unwrap_or_default());
        self.with_ws(|ws| {
            // the subagents it launched before
            for it in t.items.iter().filter(|i| i.child.as_deref().is_some_and(engine::bridged)) {
                let child = it.child.clone().unwrap_or_default();
                let st = |k: &str| it.input.as_ref().and_then(|i| i.get(k)).and_then(Value::as_str).unwrap_or_default().to_string();
                ws.children.entry(child.clone()).or_insert_with(|| Sub {
                    session: child,
                    parent: session.to_string(),
                    title: st("description"),
                    agent: st("subagent_type"),
                    description: String::new(),
                    status: if it.status.as_deref() == Some("completed") { "completed" } else { "failed" }.into(),
                    started: it.time,
                    completed: it.ended.or(Some(it.time)),
                    side: false,
                    task: String::new(),
                });
            }
            if let Some(used) = r["used"].as_u64().filter(|u| *u > 0) {
                let model = ws.state.agent(session).and_then(|a| a.model.clone());
                let max = {
                    let st = self.0.sh.slot(Engine::of(session).ok_or_else(|| anyhow!("no engine"))?).state.lock();
                    let id = model.map(|m| m.id).unwrap_or_else(|| "default".into());
                    st.models.iter().find(|m| m["id"] == json!(id)).and_then(|m| st.known.get(m["resolved"].as_str()?)).map(|k| k["context"].clone())
                };
                let pct = max.as_ref().and_then(Value::as_f64).map(|m| used as f64 * 100.0 / m);
                ws.contexts.entry(session.to_string()).or_insert_with(|| json!({"total": used, "max": max, "percentage": pct, "categories": []}));
            }
            ws.timelines.entry(session.to_string()).or_insert(t);
            ws.activity.entry(session.to_string()).or_insert_with(Activity::idle);
            Ok(())
        })
    }

    /// The line the window shows for an agent: how its last answer opens. Its session is named after what it was asked.
    /// No model is asked for either.
    pub(super) fn answered(&self, session: &str) {
        let mut renamed = None;
        let _ = self.with_ws(|ws| {
            let last = ws.timelines.get(session).and_then(|t| t.items.iter().rev().find(|i| i.kind == "text" && !i.text.trim().is_empty())).map(|i| i.text.clone()).unwrap_or_default();
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent"))?;
            if a.auto_name && !a.goal.is_empty() {
                a.name = short_name(&a.goal);
                a.auto_name = false;
                renamed = Some(format!("{} · {}", a.letter, a.name));
            }
            if !last.is_empty() {
                a.summary = opening(&last);
                a.summary_at = now_ms();
            }
            Self::save_state(ws);
            Ok(())
        });
        self.emit_agent(session);
        if let Some(title) = renamed {
            let (hub, session) = (self.clone(), session.to_string());
            tokio::spawn(async move { hub.rename(&session, &title).await });
        }
    }

    /// The files this agent (or its subagents) wrote, as git sees them against the last commit
    async fn engine_diff(&self, session: &str) -> Result<Value> {
        let (dir, files, reviewed) = self.with_ws(|ws| {
            let mut files: Vec<String> = vec![];
            let dir = ws.dir_of(session);
            let mut all: Vec<&str> = vec![session];
            all.extend(ws.children.keys().filter(|c| ws.root_of(c).as_deref() == Some(session)).map(String::as_str));
            for it in all.iter().filter_map(|s| ws.timelines.get(*s)).flat_map(|t| t.items.iter()) {
                if !matches!(it.name.as_deref(), Some("Edit" | "Write" | "MultiEdit" | "NotebookEdit")) || it.status.as_deref() != Some("completed") {
                    continue;
                }
                let Some(path) = it.input.as_ref().and_then(|i| i.get("file_path").or_else(|| i.get("notebook_path"))).and_then(Value::as_str) else { continue };
                let Ok(rel) = Path::new(path).strip_prefix(&dir) else { continue };
                let rel = rel.to_string_lossy().replace('\\', "/");
                if !files.contains(&rel) {
                    files.push(rel);
                }
            }
            Ok((dir, files, ws.state.reviewed.get(session).cloned().unwrap_or_default()))
        })?;
        let mut out = vec![];
        for file in files {
            let known = crate::cli::run("git", &["ls-files", "--error-unmatch", "--", &file], Some(&dir), 15).await.is_ok_and(|o| o.ok);
            let null = if cfg!(windows) { "NUL" } else { "/dev/null" };
            let args: Vec<&str> = if known { vec!["diff", "--no-color", "--no-ext-diff", "HEAD", "--", &file] } else { vec!["diff", "--no-color", "--no-ext-diff", "--no-index", "--", null, &file] };
            let Ok(o) = crate::cli::run("git", &args, Some(&dir), 20).await else { continue };
            // committed since, or put back as it was
            if o.stdout.trim().is_empty() {
                continue;
            }
            let count = |c: char| o.stdout.lines().skip_while(|l| !l.starts_with("@@")).filter(|l| l.starts_with(c)).count();
            let hash = patch_hash(&o.stdout);
            let status = if !known { "added" } else if dir.join(&file).exists() { "modified" } else { "deleted" };
            out.push(json!({"file": file, "patch": o.stdout, "additions": count('+'), "deletions": count('-'), "status": status, "hash": hash, "reviewed": reviewed.get(&file) == Some(&hash)}));
        }
        Ok(json!({"files": out}))
    }

    /// The program's own sessions, as sessions.browse lists them
    pub(super) async fn engine_sessions(&self, e: Engine, all: bool, query: &str, archived: bool, limit: usize) -> Result<Vec<Value>> {
        let dir = self.ws_dir()?;
        let list = self.0.sh.bridge(e).await?.call("sessions.list", json!({"dir": if all { Value::Null } else { json!(dir) }, "limit": if query.is_empty() { limit } else { 500 }})).await?;
        let query = query.to_lowercase();
        self.with_ws(|ws| {
            // an agent that went back has several: it is listed once, as itself
            let trails: HashMap<String, Option<&str>> = ws.state.agents.iter().filter(|a| !a.trail.is_empty() && Engine::of(&a.session) == Some(e)).flat_map(|a| Self::conversations(ws, &a.session).into_iter().enumerate().map(|(n, id)| (id, (n == 0).then_some(a.session.as_str())))).collect();
            let sides: HashSet<&str> = ws.state.agents.iter().filter_map(|a| a.side.as_deref()).collect();
            Ok(list
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(|s| {
                    let id = match trails.get(s["sessionId"].as_str()?) {
                        Some(agent) => agent.as_ref()?.to_string(),
                        None => e.session_from(s["sessionId"].as_str()?),
                    };
                    let title = s["customTitle"].as_str().or_else(|| s["summary"].as_str()).or_else(|| s["firstPrompt"].as_str()).unwrap_or_default().to_string();
                    if sides.contains(id.as_str()) || s["archived"].as_bool().unwrap_or(false) != archived || !title.to_lowercase().contains(&query) {
                        return None;
                    }
                    let at = s["cwd"].as_str().unwrap_or_default().to_string();
                    let agent = ws.state.agent(&id);
                    Some(json!({
                        "id": id, "engine": e.id(), "title": title, "directory": at, "here": at.is_empty() || Path::new(&at) == ws.dir,
                        "updated": s["lastModified"], "created": s["createdAt"], "agent": agent.map(|a| a.letter.clone()), "archived": agent.is_some_and(|a| a.archived),
                    }))
                })
                .take(limit)
                .collect())
        })
    }

    async fn engine_adopt(&self, session: &str) -> Result<Value> {
        if let Some(archived) = self.with_ws(|ws| Ok(ws.state.agent(session).map(|a| a.archived)))? {
            if archived {
                Box::pin(self.call("agent.archive", json!({"session": session, "archived": false}))).await?;
            }
            return Ok(json!({"session": session}));
        }
        let e = Engine::of(session).ok_or_else(|| anyhow!("no engine"))?;
        let info = self.0.sh.bridge(e).await?.call("session.info", json!({"uuid": engine::parts(session).0})).await?;
        if info.is_null() {
            bail!("{} has no such session any more", e.program());
        }
        let dir = self.ws_dir()?;
        if let Some(at) = info["cwd"].as_str().filter(|at| crate::opencode::workspace_dir(Path::new(at)) != dir) {
            bail!("that conversation belongs to {at}: open that folder to resume it");
        }
        let title = info["customTitle"].as_str().or_else(|| info["summary"].as_str()).unwrap_or_default().trim().to_string();
        let name = match title.split_once(" · ") {
            Some((l, rest)) if l.len() == 1 => rest.trim().to_string(),
            _ => title,
        };
        self.with_ws(|ws| {
            let most = max_agents(ws.state.mode());
            if ws.state.open_agents() >= most {
                bail!("{most} agents are open: archive one first");
            }
            let letter = ws.state.next_letter();
            let color = ws.state.next_color(PALETTE);
            let mode = self.0.sh.settings.lock().engine(e).mode;
            let name = if name.is_empty() { format!("Agent {letter}") } else { short_name(&name) };
            ws.state.agents.push(Agent { session: session.to_string(), letter, name, color, mode, created: now_ms(), ..Default::default() });
            Self::save_state(ws);
            Ok(())
        })?;
        self.ensure_timeline(session).await?;
        self.emit_agent(session);
        Ok(json!({"session": session}))
    }

    /// The output of a command such an agent left running
    pub(super) async fn engine_output(&self, root: &str, task: &str, p: &Value) -> Result<Value> {
        let b = self.engine_open(root).await.ok_or_else(|| anyhow!("its output went with the process that ran it"))?;
        b.call("task.output", json!({"session": root, "task": task, "cursor": p.get("cursor"), "tail": p.get("tail")})).await
    }

    pub(super) async fn engine_stop_job(&self, root: &str, id: &str) -> Result<Value> {
        let status = || self.with_ws(|ws| Ok(ws.jobs.get(id).map(|j| j["status"].clone()).unwrap_or(json!("ended"))));
        if status()? == "running" {
            let b = self.engine_open(root).await.ok_or_else(|| anyhow!("the process that ran it is gone"))?;
            b.call("task.stop", json!({"session": root, "task": id})).await?;
            for _ in 0..25 {
                if status()? != "running" {
                    break;
                }
                tokio::time::sleep(Duration::from_millis(100)).await;
            }
        }
        match status()? {
            s if s == "running" => bail!("it did not stop"),
            s => Ok(json!({"status": s})),
        }
    }
}

/// A name from a task: its first words
pub(super) fn short_name(text: &str) -> String {
    let line = goal_from(text);
    let line = line.trim_end_matches(['.', '!', '?', ':']);
    let mut out = String::new();
    for w in line.split_whitespace() {
        if !out.is_empty() && out.chars().count() + w.chars().count() > 38 {
            break;
        }
        if !out.is_empty() {
            out.push(' ');
        }
        out.push_str(w);
    }
    out.chars().take(48).collect()
}

/// The first paragraph of an answer that says something, without its Markdown, at most 280 characters
pub(super) fn opening(text: &str) -> String {
    let line = text.lines().map(str::trim).find(|l| !l.is_empty() && !l.starts_with("```") && !l.starts_with('#') && !l.starts_with('|')).unwrap_or_default();
    let line = line.trim_start_matches(['-', '*', '>', ' ']).replace("**", "").replace('`', "");
    if line.chars().count() > 280 {
        line.chars().take(279).collect::<String>() + "…"
    } else {
        line
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_and_openings() {
        assert_eq!(short_name("Fix the rounding in the invoice totals of the billing page. Then test."), "Fix the rounding in the invoice totals");
        assert_eq!(opening("# Done\n\n**Fixed** the `total()` rounding.\n\nMore"), "Fixed the total() rounding.");
    }
}
