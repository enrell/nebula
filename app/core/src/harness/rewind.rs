//! Going back to before a message the person sent, to say it another way: the conversation as it was then, and the files
//! this conversation changed since (crate::history keeps them). Each engine goes back its own way:
//!
//! - opencode marks the message, and drops it and what follows when the next one is sent;
//! - Claude Code copies the conversation up to there, and the agent goes on in the copy;
//! - Antigravity cannot: the agent starts another conversation, which is told what was said until then.
//!
//! In all of them the way back can be taken back until the next message.

use super::*;
use crate::history::{self, At, History, Plan, What};
use crate::state::Rewound;
use std::sync::atomic::AtomicBool;

/// How long a message waits for the look at the folder
const LOOK: Duration = Duration::from_secs(10);

/// The look at the folder before a message, still under way when it took too long
pub(super) struct Before {
    history: Arc<History>,
    job: Option<tokio::task::JoinHandle<bool>>,
}

/// The words of an agent's calls that can name a file
fn named(ws: &Ws, of: impl Fn(&str) -> bool) -> Vec<String> {
    let mut out = vec![];
    for (_, t) in ws.timelines.iter().filter(|(s, _)| ws.root_of(s).is_some_and(|r| of(&r))) {
        for input in t.items.iter().filter(|i| i.kind == "tool").filter_map(|i| i.input.as_ref()) {
            let keys = ["file_path", "filePath", "notebook_path", "path", "file", "command", "cmd", "patch", "patchText"];
            out.extend(keys.iter().filter_map(|k| input[*k].as_str()).map(|v| v.replace('\\', "/")));
        }
    }
    out
}

fn shown(plan: &Plan) -> Value {
    let files: Vec<Value> = plan
        .files
        .iter()
        .map(|f| {
            let how = match (&f.now, &f.to) {
                (_, What::Absent) => "remove",
                (What::Absent, _) => "bring back",
                _ => "restore",
            };
            json!({"path": f.path, "how": how, "other": f.doubt})
        })
        .collect();
    json!({"known": plan.known, "why": plan.why, "late": plan.late, "files": files, "aside": plan.aside})
}

impl Project {
    /// Kept open as long as the workspace is: what is under way in it is known only here
    fn history(&self, dir: &Path) -> Arc<History> {
        self.0.histories.lock().entry(dir.to_path_buf()).or_insert_with(|| History::open(dir)).clone()
    }

    fn turn_began(&self, session: &str) {
        *self.0.turns.lock().entry(session.to_string()).or_default() += 1;
    }

    /// The folder of an agent there is a way back for: not the board's (its task has a copy of its own), nor a
    /// subagent's or a side chat's
    fn kept_dir(&self, session: &str) -> Option<PathBuf> {
        self.with_ws(|ws| Ok(ws.state.agent(session).filter(|a| a.task == 0).map(|_| ws.dir_of(session)))).ok()?
    }

    /// The folder as it is, before a message is sent
    pub(super) async fn files_before(&self, session: &str, text: &str) -> Option<Before> {
        let dir = self.kept_dir(session)?;
        self.turn_began(session);
        let hub = self.clone();
        let history = tokio::task::spawn_blocking(move || hub.history(&dir)).await.ok()?;
        let late = Arc::new(AtomicBool::new(false));
        let mut job = {
            let (h, late, session, mark) = (history.clone(), late.clone(), session.to_string(), history::mark(text));
            tokio::task::spawn_blocking(move || h.begin(&session, &mark, &late).is_ok())
        };
        match tokio::time::timeout(LOOK, &mut job).await {
            Ok(Ok(true)) => Some(Before { history, job: None }),
            Ok(_) => None,
            Err(_) => {
                late.store(true, Ordering::SeqCst);
                Some(Before { history, job: Some(job) })
            }
        }
    }

    /// The message was sent, with this id, or (None) was not
    pub(super) async fn files_named(&self, session: &str, before: Option<Before>, id: Option<String>) {
        let Some(Before { history, job }) = before else { return };
        let session = session.to_string();
        let name = move || match id {
            Some(id) => history.name(&session, &id),
            None => history.cancel(&session),
        };
        match job {
            None => drop(tokio::task::spawn_blocking(name).await),
            Some(job) => drop(tokio::spawn(async move {
                if job.await.unwrap_or(false) {
                    let _ = tokio::task::spawn_blocking(name).await;
                }
            })),
        }
    }

    /// The agent stopped: what is different in the folder is what its turn changed
    pub(super) fn files_after(&self, session: &str) {
        let Some(dir) = self.kept_dir(session) else { return };
        let last = self.with_ws(|ws| Ok(ws.timelines.get(session).and_then(|t| t.items.iter().rev().find(|i| i.kind == "user")).map(|i| i.id.clone()))).ok().flatten().unwrap_or_default();
        let turn = self.0.turns.lock().get(session).copied();
        let (hub, session) = (self.clone(), session.to_string());
        tokio::task::spawn_blocking(move || {
            let _ = hub.history(&dir).end(&session, &last, &|| hub.0.turns.lock().get(&session).copied() == turn);
        });
    }

    /// The agent works: after a message, or by itself when something it left running ended. Then what was gone back over
    /// is gone for good.
    pub(super) fn files_again(&self, session: &str) {
        let Some(dir) = self.kept_dir(session) else { return };
        self.turn_began(session);
        let _ = self.with_ws(|ws| {
            if ws.state.agent_mut(session).is_some_and(|a| a.rewound.take().is_some()) {
                Self::save_state(ws);
            }
            Ok(())
        });
        let (hub, session) = (self.clone(), session.to_string());
        tokio::task::spawn_blocking(move || hub.history(&dir).resume(&session));
    }

    /// The folder looked at as the workspace opens, and what no agent can go back to let go of
    pub(super) fn files_watched(&self) {
        let Ok((dir, sessions)) = self.with_ws(|ws| Ok((ws.dir.clone(), ws.state.agents.iter().filter(|a| !a.archived && a.task == 0).map(|a| a.session.clone()).collect::<HashSet<_>>()))) else { return };
        let hub = self.clone();
        tokio::task::spawn_blocking(move || {
            history::forget_old();
            let h = hub.history(&dir);
            h.tidy(&sessions);
            h.look_ahead();
        });
    }

    /// `agent.rewind {session, message, dry, files, others}`: to before a message. `dry` only says which files go back.
    pub(super) async fn rewind(&self, p: &Value) -> Result<Value> {
        let st = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let is = |k: &str| p.get(k).and_then(Value::as_bool).unwrap_or(false);
        let (session, message) = (st("session"), st("message"));
        self.with_ws(|ws| match ws.state.agent(&session) {
            Some(a) if a.task == 0 => Ok(()),
            Some(a) => bail!("task {} has its own way back: send it back with what to change", a.task),
            None => bail!("only an agent's own conversation goes back"),
        })?;
        self.ensure_timeline(&session).await?;
        // the message and the ones after it, each found by its id or its text
        let (at, item, first) = self.with_ws(|ws| {
            let items = ws.timelines.get(&session).map(|t| t.items.as_slice()).unwrap_or_default();
            let users: Vec<&timeline::Item> = items.iter().filter(|i| i.kind == "user").collect();
            let n = users.iter().position(|i| i.id == message).ok_or_else(|| anyhow!("that message is not in the conversation any more"))?;
            if users[n].status.as_deref() == Some("queued") {
                bail!("the agent has not read that message yet: stop it instead");
            }
            let marks: Vec<String> = users.iter().map(|i| history::mark(&i.text)).collect();
            let at: Vec<At> = (n..users.len()).map(|i| At { message: users[i].id.clone(), mark: marks[i].clone(), after: marks[i + 1..].iter().filter(|m| **m == marks[i]).count() }).collect();
            Ok((at, users[n].clone(), n == 0))
        })?;
        let dir = self.dir_of(&session)?;
        let whose = {
            let (mine, theirs) = self.with_ws(|ws| Ok((named(ws, |s| s == session), named(ws, |s| s != session))))?;
            move |path: &str| match (mine.iter().any(|w| w.contains(path)), theirs.iter().any(|w| w.contains(path))) {
                (true, false) => Some(true),
                (false, true) => Some(false),
                _ => None,
            }
        };
        if is("dry") {
            let (hub, s) = (self.clone(), session.clone());
            return Ok(shown(&tokio::task::spawn_blocking(move || hub.history(&dir).plan(&s, &at, &whose)).await?));
        }
        self.halt(&session, item.time).await?;
        if engine::bridged(&session) {
            self.engine_rewind(&session, &at[0]).await?;
        } else {
            let c = self.client()?;
            // one way back can be taken back: another one after it begins from there
            if self.with_ws(|ws| Ok(ws.state.agent(&session).is_some_and(|a| a.rewound.is_some())))? {
                c.revert_commit(&session).await?;
            }
            c.revert(&session, &message).await?;
        }
        self.turn_began(&session);
        let (hub, files, others, s) = (self.clone(), is("files"), is("others"), session.clone());
        let failed = tokio::task::spawn_blocking(move || hub.history(&dir).back(&s, &at, files, others, &whose)).await??;
        self.with_ws(|ws| {
            let last = ws.timelines.get(&session).and_then(|t| t.items.iter().take_while(|i| i.id != message).filter(|i| i.kind == "text" && !i.text.trim().is_empty()).last()).map(|i| engines::opening(&i.text)).unwrap_or_default();
            let a = ws.state.agent_mut(&session).ok_or_else(|| anyhow!("no agent {session}"))?;
            a.rewound = Some(Rewound { goal: a.goal.clone(), name: a.name.clone(), auto_name: a.auto_name, summary: a.summary.clone(), told: a.told.clone() });
            a.summary = last;
            // the instructions it was told again since then went with the rest
            a.told = String::new();
            // what it was called after is not what it is asked now
            if first && a.goal == goal_from(&item.text) {
                if a.name == engines::short_name(&a.goal) {
                    a.name = format!("Agent {}", a.letter);
                    a.auto_name = true;
                }
                a.goal = String::new();
            }
            Ok(())
        })?;
        self.told_again(&session).await?;
        Ok(json!({"failed": failed}))
    }

    /// `agent.unrewind {session}`: the last way back, taken back
    pub(super) async fn unrewind(&self, session: &str) -> Result<Value> {
        let was = self.with_ws(|ws| Ok(ws.state.agent(session).and_then(|a| a.rewound.clone())))?.ok_or_else(|| anyhow!("the conversation went on: there is nothing to undo"))?;
        if engine::bridged(session) {
            self.engine_unrewind(session).await?;
        } else {
            self.client()?.unrevert(session).await?;
        }
        self.turn_began(session);
        let (hub, dir, s) = (self.clone(), self.dir_of(session)?, session.to_string());
        let failed = tokio::task::spawn_blocking(move || hub.history(&dir).undo(&s)).await??;
        self.with_ws(|ws| {
            let a = ws.state.agent_mut(session).ok_or_else(|| anyhow!("no agent {session}"))?;
            (a.goal, a.name, a.auto_name, a.summary, a.told) = (was.goal, was.name, was.auto_name, was.summary, was.told);
            a.rewound = None;
            Ok(())
        })?;
        self.told_again(session).await?;
        Ok(json!({"failed": failed}))
    }

    /// The conversation read again from its engine, and shown so
    async fn told_again(&self, session: &str) -> Result<()> {
        self.with_ws(|ws| {
            ws.timelines.remove(session);
            ws.contexts.remove(session);
            if let Some(a) = ws.activity.get_mut(session) {
                (a.state, a.question, a.error, a.doing) = ("idle".into(), false, None, None);
            }
            Self::save_state(ws);
            Ok(())
        })?;
        let read = self.ensure_timeline(session).await;
        self.emit_agent(session);
        self.emit("timeline.reset", json!({"session": session}));
        read
    }

    /// Stops the agent, and what it left running since `from`
    async fn halt(&self, session: &str, from: f64) -> Result<()> {
        let busy = || {
            self.with_ws(|ws| Ok(ws.activity.get(session).is_some_and(|a| a.state == "working" || (a.state == "waiting" && !a.question)))).unwrap_or(false)
        };
        if busy() || engine::bridged(session) {
            Box::pin(self.call("agent.interrupt", json!({"session": session}))).await?;
        }
        for _ in 0..100 {
            if !busy() {
                break;
            }
            tokio::time::sleep(Duration::from_millis(100)).await;
        }
        if busy() {
            bail!("the agent did not stop: try again");
        }
        // those of another engine end with the process that ran them
        if !engine::bridged(session) {
            let jobs: Vec<String> = self.with_ws(|ws| {
                let since = |j: &Value| j.pointer("/time/started").and_then(Value::as_f64).is_some_and(|t| t >= from);
                Ok(ws.jobs.iter().filter(|(_, j)| j["root"] == json!(session) && j["status"] == "running" && since(j)).map(|(id, _)| id.clone()).collect())
            })?;
            for j in jobs {
                self.stop_job(&j).await?;
            }
        }
        Ok(())
    }
}
