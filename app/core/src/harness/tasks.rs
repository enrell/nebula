//! How a task moves on the board: a planner writes it with the person, an agent implements it in a worktree of its own,
//! nebula runs the project's checks, another agent reviews it in a fresh session that cannot write, and the person
//! decides. What fails goes back to the same implementer, a few times at most.

use super::*;
use crate::board::{slug, Board, Config, Finding, Met, Role, Stage, Task, Verdict};
use crate::gates::{self, Run};
use crate::git;
use tokio::sync::watch;

/// How long after a turn ends its state is believed: a message that waited starts another turn at once
const SETTLE: Duration = Duration::from_millis(700);

/// Reading, on Claude Code: what a planner and a reviewer may do without asking
const CLAUDE_READS: &[&str] = &["Read", "Grep", "Glob", "Bash(git log:*)", "Bash(git diff:*)", "Bash(git show:*)", "Bash(git status:*)", "Bash(git blame:*)", "Bash(git grep:*)", "Bash(ls:*)", "Bash(cat:*)", "Bash(rg:*)", "Bash(wc:*)"];
const SHELL_READS: &[&str] = &["git log*", "git diff*", "git show*", "git status*", "git blame*", "git grep*", "git ls-files*", "ls*", "cat *", "rg *", "grep *", "wc *", "head *", "tail *", "pwd"];
/// The reading commands above, with an option that writes a file or runs a program
const CLAUDE_WRITES: &[&str] = &["Bash(* --output*)", "Bash(* --ext-diff*)", "Bash(rg --pre *)", "Bash(rg --pre=*)", "Bash(rg * --pre *)", "Bash(rg * --pre=*)", "Bash(rg *--hostname-bin*)", "Bash(* --open-files-in-pager*)", "Bash(git grep * -O*)", "Bash(git grep -O*)"];
const SHELL_WRITES: &[&str] = &["*>*", "* --output*", "* --ext-diff*", "rg --pre *", "rg --pre=*", "rg * --pre *", "rg * --pre=*", "rg *--hostname-bin*", "* --open-files-in-pager*", "git grep * -O*", "git grep -O*"];
/// What an implementer never does: publishing is the person's
const CLAUDE_NEVER: &[&str] = &["Bash(git push:*)", "Bash(gh pr:*)", "Bash(glab mr:*)", "Bash(git worktree:*)"];
const SHELL_NEVER: &[&str] = &["git push*", "gh pr*", "glab mr*", "git worktree*"];

/// What a role's Claude agents are allowed and refused, beyond what their mode asks about
pub(super) fn claude_limits(role: &str) -> (Vec<&'static str>, Vec<&'static str>) {
    let mut allow = vec!["mcp__nebula"];
    match role {
        "plan" | "review" => {
            allow.extend(CLAUDE_READS);
            if role == "plan" {
                allow.extend(["WebSearch", "WebFetch"]);
            }
            (allow, ["Edit", "Write", "NotebookEdit"].into_iter().chain(CLAUDE_WRITES.iter().copied()).collect())
        }
        "implement" | "design" | "art" => (allow, CLAUDE_NEVER.to_vec()),
        // an agent of the person's own
        _ => (vec![], vec![]),
    }
}

/// What a game engine writes for itself, gigabytes of it, stays out of commits when the project forgot to ignore it
async fn exclude_generated(dir: &Path) -> Result<()> {
    if crate::unreal::project(dir).is_some() {
        for d in crate::unreal::GENERATED {
            git::exclude(dir, &format!("{d}/x"), &format!("{d}/")).await?;
        }
    }
    Ok(())
}

/// The same for opencode, as rules of the session
fn opencode_rules(role: &str) -> Value {
    let rule = |action: &str, resource: &str, effect: &str| json!({"action": action, "resource": resource, "effect": effect});
    let mut rules = vec![];
    match role {
        "plan" | "review" => {
            rules.push(rule("edit", "*", "deny"));
            // nobody is there to answer a reviewer; a planner has the person
            rules.push(rule("shell", "*", if role == "plan" { "ask" } else { "deny" }));
            rules.extend(SHELL_READS.iter().map(|c| rule("shell", c, "allow")));
            // reading commands that write: the last rule that matches holds
            rules.extend(SHELL_WRITES.iter().map(|c| rule("shell", c, "deny")));
        }
        "implement" | "design" | "art" => rules.extend(SHELL_NEVER.iter().map(|c| rule("shell", c, "deny"))),
        _ => {}
    }
    // its folder is a copy, and an open Unreal editor has the original
    rules.push(rule("*unreal*", "*", "deny"));
    json!(rules)
}

const PLANNER: &str = "You plan this task with the user, in nebula's task board; another agent will implement it. Read the code first: find where the change goes, what already exists to reuse, what could break, and how the project checks itself. Ask the user only what the code does not answer and changes the plan. Then write the card with nebula_task: a short title, the goal, a plan another agent can follow without this conversation (the files and functions it touches, the decisions and their reasons), acceptance criteria that someone can check one by one, the files, the risks. Keep it one change that can be reviewed at once: when it is larger, say so and write a card for each part. Update the card with nebula_task whenever the conversation changes it. You change no file and start nothing: the user approves the card.";

const IMPLEMENTER: &str = "You implement one task of nebula's board, in a git worktree of your own: a full copy of the project on the task's branch. Work only inside this folder. Read the project's own instructions before you change anything, follow the plan, and keep the change to what the task asks; where the plan is wrong, do what meets the goal and say so in your report. Write or update the tests the criteria need, and run what you can of the project's checks before you finish. Do not commit, push, switch branches or open a pull request: nebula commits your work. When everything is done, call nebula_report, then end your turn: nebula runs the checks and another agent reviews. If you cannot go on without the user, ask them and end your turn.";

const DESIGNER: &str = "You design one part of a game, a task of nebula's board, in a git worktree of your own: a full copy of the project on the task's branch. Work only inside this folder. Read the project's own instructions and design notes first, then play what is there through its files: scenes, resources, tables, scripts. What you make are levels, rules, numbers, encounters and texts, as the project keeps them (scenes, resources, data files), not notes about them; write code only where the design needs it. Respect what already gives the game its feel, make every choice the player has matter, and keep difficulty honest: hard because of what it asks, never because of what it hides. Leave the game running. Write the reasons for the numbers in the project's design notes, when it has them. Do not commit, push, switch branches or open a pull request: nebula commits your work. When everything is done, call nebula_report, then end your turn: nebula opens the game, captures its screen, and another agent reviews. If you cannot go on without the user, ask them and end your turn.";

const ARTIST: &str = "You make the art and the sound of one task of nebula's board, in a git worktree of your own: a full copy of the project on the task's branch. Work only inside this folder. Look at the art that is there before you make any: palette, scale, line, light, format, resolution, naming; what you add has to look as if the same hand made it. Make assets with your connected generators, or draw them (SVG, scripts that write images, procedural materials and sounds) when that serves the task. Anything that costs money: say what and how much, and end your turn to wait for the user's yes, unless the task already says it. Put the files where the project keeps them, import them, use them in the scene the task names, and check that the game still runs. Keep a line for each generated file (tool, prompt, licence) in the project's credits, or in CREDITS.md. Do not commit, push, switch branches or open a pull request: nebula commits your work. When everything is done, call nebula_report, then end your turn: nebula opens the game, captures its screen, and another agent reviews.";

const REVIEWER: &str = "You review one task of nebula's board that another agent implemented. You did not write it and you cannot change it: read the change and the code around it, and decide whether it can go to the user. Check each acceptance criterion against the code, not against the report. Look for what is wrong, missing or risky: behaviour that breaks, cases not handled, tests that do not test, things the task did not ask for. A finding is `must` when the change cannot go in without it, `should` when it is worth fixing now, `nit` when it is taste. Approve when every criterion is met and there is no `must`. Give your verdict with nebula_review, once, then end your turn. Your shell only reads (git log, diff and show, ls, cat, rg, grep) and refuses redirections. Nobody answers questions here.";

impl Project {
    fn board<T>(&self, f: impl FnOnce(&mut Board) -> Result<T>) -> Result<T> {
        let mut b = self.0.board.lock();
        let r = f(&mut b)?;
        b.save(&self.0.dir)?;
        Ok(r)
    }

    fn task(&self, n: u32) -> Result<Task> {
        self.0.board.lock().task(n).cloned()
    }

    /// A change to a task, kept and shown
    fn change<T>(&self, n: u32, f: impl FnOnce(&mut Task) -> Result<T>) -> Result<T> {
        let r = self.board(|b| {
            let t = b.task_mut(n)?;
            let r = f(t)?;
            t.updated = now_ms();
            Ok(r)
        })?;
        self.emit_board();
        Ok(r)
    }

    pub(super) fn board_view(&self) -> Value {
        let b = self.0.board.lock();
        json!({"config": b.config, "tasks": b.tasks, "playing": self.0.playing.lock().keys().collect::<Vec<_>>()})
    }

    pub(super) fn board_counts(&self) -> Value {
        let (yours, blocked, working) = self.0.board.lock().counts();
        json!({"yours": yours, "blocked": blocked, "working": working})
    }

    fn emit_board(&self) {
        self.emit("board", json!({"board": self.board_view(), "counts": self.board_counts()}));
    }

    /// The person hears of it wherever they are in the window
    fn board_news(&self, t: &Task) {
        self.emit("board.news", json!({"number": t.number, "title": t.title, "stage": t.stage, "text": t.doing}));
    }

    /// Takes over a task: whatever was running for it stops, and its results no longer count
    fn step(&self, n: u32) -> (u64, watch::Receiver<bool>) {
        let (tx, rx) = watch::channel(false);
        let mut g = self.0.steps.lock();
        let id = g.get(&n).map_or(0, |(i, _)| *i) + 1;
        if let Some((_, old)) = g.insert(n, (id, tx)) {
            let _ = old.send(true);
        }
        (id, rx)
    }

    fn is_step(&self, n: u32, id: u64) -> bool {
        self.0.steps.lock().get(&n).is_some_and(|(i, _)| *i == id)
    }

    pub(super) fn stop_steps(&self) {
        for (_, (_, tx)) in self.0.steps.lock().drain() {
            let _ = tx.send(true);
        }
        for (_, tx) in self.0.playing.lock().drain() {
            let _ = tx.send(true);
        }
    }

    /// A change by the step that is at it; false, and nothing changed, once another took its place. Asked under the
    /// board's lock: a stop that comes in between would be written over.
    fn change_in(&self, n: u32, id: u64, f: impl FnOnce(&mut Task)) -> Result<bool> {
        self.change(n, |t| {
            let at_it = self.is_step(n, id);
            if at_it {
                f(t);
            }
            Ok(at_it)
        })
    }

    fn block(&self, n: u32, why: impl Into<String>) {
        let why = why.into();
        let t = self.change(n, |t| {
            t.stage = Stage::Blocked;
            t.paused = false;
            t.doing = why.clone();
            t.log(now_ms(), "blocked", why);
            Ok(t.clone())
        });
        if let Ok(t) = t {
            self.board_news(&t);
        }
        self.wake_board();
    }

    /// Starts the approved tasks there is room for
    pub(super) fn wake_board(&self) {
        if !self.0.board.lock().config.confirmed {
            return;
        }
        loop {
            let parallel = self.0.sh.settings.lock().board.parallel;
            let next = self.board(|b| {
                let Some(n) = b.next_ready(parallel) else { return Ok(None) };
                let t = b.task_mut(n)?;
                t.stage = Stage::Implementing;
                t.round = 1;
                t.doing = "Preparing its worktree".into();
                t.log(now_ms(), "stage", "Started");
                Ok(Some(n))
            });
            let Ok(Some(n)) = next else { return };
            self.emit_board();
            let p = self.clone();
            tokio::spawn(async move {
                if let Err(e) = p.begin(n, None).await {
                    p.block(n, format!("It could not start: {e:#}"));
                }
            });
        }
    }

    fn worktree_of(&self, t: &Task) -> PathBuf {
        let name = workspace_name(&self.0.dir);
        let id = patch_hash(&self.0.dir.to_string_lossy());
        modes::data_dir().join("worktrees").join(format!("{}-{}", slug(&name), &id[..8.min(id.len())])).join(format!("{}-{}", t.number, slug(&t.title)))
    }

    /// The folder its agents work in: the project's place in the worktree
    fn task_dir(t: &Task) -> PathBuf {
        let tree = PathBuf::from(&t.worktree);
        if t.prefix.is_empty() { tree } else { tree.join(&t.prefix) }
    }

    /// Its worktree, prepared, then its implementer with the task
    async fn begin(&self, n: u32, more: Option<String>) -> Result<()> {
        let (id, stop) = self.step(n);
        let repo = git::repo(&self.0.dir).await.ok_or_else(|| anyhow!("{} is not a git repository with a commit", self.0.dir.display()))?;
        git::exclude_nebula(&self.0.dir).await?;
        exclude_generated(&self.0.dir).await?;
        let config = self.0.board.lock().config.clone();
        let t = self.task(n)?;
        let base = [t.base.clone(), config.base.clone(), repo.branch.clone()].into_iter().find(|b| !b.is_empty()).ok_or_else(|| anyhow!("no branch is checked out in {}: check one out, or name one in the board's settings", self.0.dir.display()))?;
        let tree = if t.worktree.is_empty() { self.worktree_of(&t) } else { PathBuf::from(&t.worktree) };
        // one left half made is made again: `git worktree add` writes .git first
        let fresh = !tree.join(".git").exists();
        let branch = if t.branch.is_empty() {
            // never one that is there already: it is somebody's
            let name = format!("nebula/{}-{}", n, slug(&t.title));
            let mut b = name.clone();
            for i in 2.. {
                if git::git(&repo.top, &["rev-parse", "--verify", "-q", &format!("refs/heads/{b}")]).await.is_err() {
                    break;
                }
                b = format!("{name}-{i}");
            }
            b
        } else {
            t.branch.clone()
        };
        if !self.is_step(n, id) {
            return Ok(());
        }
        // kept before it is made: stopped in the middle, the task goes on in the same one
        let t = self.change(n, |t| {
            t.base = base;
            t.branch = branch;
            t.worktree = tree.to_string_lossy().to_string();
            t.prefix = repo.prefix.clone();
            t.prepared &= !fresh;
            Ok(t.clone())
        })?;
        if fresh {
            if tree.exists() {
                std::fs::remove_dir_all(&tree).with_context(|| format!("clearing {}", tree.display()))?;
            }
            git::add_worktree(&repo.top, &tree, &t.branch, &t.base).await?;
        } else if !t.prepared {
            // nobody worked in it yet: whatever is missing of its files comes back
            git::git(&tree, &["reset", "--hard", "-q"]).await?;
        }
        if !self.is_step(n, id) {
            return Ok(());
        }
        let dir = Self::task_dir(&t);
        if !t.prepared {
            for f in config.copy.iter().filter(|f| self.0.dir.join(f).exists()) {
                let from = crate::fs::inside(&self.0.dir, f).with_context(|| format!("copying {f}"))?;
                let to = dir.join(f);
                if from.is_file() && !to.exists() {
                    if let Some(d) = to.parent() {
                        std::fs::create_dir_all(d)?;
                    }
                    // a file git does not ignore would be committed with the task
                    let at = if repo.prefix.is_empty() { f.clone() } else { format!("{}/{f}", repo.prefix) };
                    git::exclude(&dir, f, &format!("/{}", at.replace('\\', "/"))).await?;
                    std::fs::copy(&from, &to).with_context(|| format!("copying {f}"))?;
                }
            }
            if !config.setup.trim().is_empty() {
                let setup = gates::Gate { name: "Setup".into(), command: config.setup.clone() };
                let at_it = self.change_in(n, id, |t| {
                    t.doing = format!("Preparing it: {}", setup.command);
                    t.runs = vec![Run { name: setup.name.clone(), command: setup.command.clone(), state: "running".into(), ..Default::default() }];
                })?;
                if !at_it {
                    return Ok(());
                }
                let (run, full) = gates::run(&setup, &dir, gates::LIMIT, stop).await;
                if !self.is_step(n, id) {
                    return Ok(());
                }
                self.keep_output(n, &run.name, &full);
                let ok = run.state == "passed";
                if !self.change_in(n, id, |t| t.runs = vec![run])? {
                    return Ok(());
                }
                if !ok {
                    // the next start prepares it from nothing
                    let _ = git::remove_worktree(&repo.top, &tree).await;
                    self.block(n, format!("Its worktree could not be prepared: {} failed", config.setup));
                    return Ok(());
                }
            }
            self.change(n, |t| {
                t.prepared = true;
                Ok(())
            })?;
        }
        let mut text = format!("{}\nYou are in its worktree, on the branch {} (from {}).{}", t.brief(), t.branch, t.base, checks_text(&config));
        if let Some(m) = more {
            text.push_str(&format!("\n\n{m}"));
        }
        self.implement(n, id, text, "Implementing").await
    }

    /// The implementer told to go on; a new one when there is none
    async fn implement(&self, n: u32, id: u64, text: String, doing: &str) -> Result<()> {
        let t = self.task(n)?;
        let known = !t.implementer.is_empty() && self.with_ws(|ws| Ok(ws.state.agent(&t.implementer).is_some()))?;
        let session = if known {
            t.implementer.clone()
        } else {
            let role = if t.kind.is_empty() { "implement" } else { t.kind.as_str() };
            self.hire(&t, role, &format!("{} · {}", t.number, t.title)).await?
        };
        if !self.is_step(n, id) {
            return Ok(());
        }
        self.change(n, |t| {
            t.stage = Stage::Implementing;
            t.implementer = session.clone();
            t.paused = false;
            t.reported = false;
            t.reminded = false;
            t.doing = doing.into();
            Ok(())
        })?;
        let text = if known || t.implementer.is_empty() { text } else { format!("{}\n{text}", t.brief()) };
        self.unarchive(&session).await;
        self.prompt(&json!({"session": session, "text": text})).await.map(|_| ())
    }

    /// One of the UI's methods from here: boxed, since they may lead back to the board
    pub(super) fn method<'a>(&'a self, name: &'a str, p: Value) -> std::pin::Pin<Box<dyn std::future::Future<Output = Result<Value>> + Send + 'a>> {
        Box::pin(self.call(name, p))
    }

    async fn unarchive(&self, session: &str) {
        let archived = self.with_ws(|ws| Ok(ws.state.agent(session).is_some_and(|a| a.archived))).unwrap_or(false);
        if archived {
            let _ = self.method("agent.archive", json!({"session": session, "archived": false})).await;
        }
    }

    /// An agent for a role of a task: its model, its folder and what it may do
    async fn hire(&self, t: &Task, role: &str, name: &str) -> Result<String> {
        let who = self.role(t, role);
        let chosen = self.default_model().0;
        let dir = if role == "plan" || t.worktree.is_empty() { None } else { Some(Self::task_dir(t)) };
        let mode = match role {
            "plan" => "default".to_string(),
            "review" => engines::SIDE_MODE.to_string(),
            _ if engine::MODES.contains(&who.mode.as_str()) => who.mode.clone(),
            // nobody watches it work: its engine judges each step, and asks when it is not sure
            _ => "auto".to_string(),
        };
        let place = Place { dir, task: t.number, role: role.into(), mode, rules: opencode_rules(role) };
        let mut model = parse_model(&who.model).map(|m| ModelRef { variant: (!who.variant.is_empty()).then(|| who.variant.clone()), ..m });
        // who only reads is not an agent of an engine that cannot be kept from writing: another does it
        let writes = |m: &str| parse_model(m).and_then(|m| Engine::by_provider(&m.provider_id)).filter(|e| !e.can_only_read());
        if let (true, Some(e)) = (matches!(role, "plan" | "review"), writes(if model.is_some() { &who.model } else { &chosen })) {
            model = self.reader(e)?;
        }
        let made = self.create_agent_at(&json!({"name": name, "goal": t.goal, "model": model}), Some(place)).await?;
        Ok(made["session"].as_str().unwrap_or_default().to_string())
    }

    /// The model of who plans or reviews when the one chosen is of an engine that writes: opencode's own, else Claude's
    fn reader(&self, not: Engine) -> Result<Option<ModelRef>> {
        let own = self.with_ws(|ws| Ok(ws.default_model.clone())).unwrap_or_default();
        let id = own.get("id").or_else(|| own.get("modelID")).and_then(Value::as_str);
        if let (Ok(_), Some(id), Some(p)) = (self.client(), id, own["providerID"].as_str()) {
            return Ok(Some(ModelRef { id: id.into(), provider_id: p.into(), variant: None }));
        }
        if self.0.sh.settings.lock().claude.enabled {
            return Ok(Some(ModelRef { id: "default".into(), provider_id: claude::PROVIDER.into(), variant: None }));
        }
        bail!("{} writes files without asking, so it neither plans nor reviews: choose who does in Settings, Board", not.label())
    }

    /// Who does a role: this task's own choice, the one for this kind of work, the one for all, else the default model
    fn role(&self, t: &Task, role: &str) -> Role {
        let mode = self.mode();
        let roles = &self.0.sh.settings.lock().board.roles;
        let of = |r: &str| t.roles.get(r).or_else(|| roles.get(&format!("{mode}.{r}"))).or_else(|| roles.get(r)).filter(|r| !r.model.is_empty());
        // who makes the levels or the art, when nobody was chosen for it, is who writes the code
        of(role).or_else(|| if matches!(role, "design" | "art") { of("implement") } else { None }).cloned().unwrap_or_default()
    }

    /// An agent's instructions for its role
    pub(super) fn role_instructions(role: &str) -> &'static str {
        match role {
            "plan" => PLANNER,
            "review" => REVIEWER,
            "design" => DESIGNER,
            "art" => ARTIST,
            _ => modes::template_text(role).unwrap_or(IMPLEMENTER),
        }
    }

    fn keep_output(&self, n: u32, name: &str, text: &str) {
        let file = self.0.dir.join(format!(".nebula/app/checks/{n}/{}.log", slug(name)));
        let kept = file.parent().map(std::fs::create_dir_all).transpose().and_then(|_| std::fs::write(&file, gates::tail(text, gates::KEEP)));
        if let Err(e) = kept {
            tracing::warn!("cannot keep the output of {name}: {e}");
        }
    }

    /// An agent of a task ended a turn: the task goes on, unless the agent waits for the person
    pub(super) fn task_turn(&self, session: &str, ty: &str) {
        let Ok(Some((n, role))) = self.with_ws(|ws| Ok(ws.state.agent(session).filter(|a| a.task > 0).map(|a| (a.task, a.role.clone())))) else { return };
        if role == "plan" {
            return;
        }
        let (p, session, ty) = (self.clone(), session.to_string(), ty.to_string());
        tokio::spawn(async move {
            tokio::time::sleep(SETTLE).await;
            let Ok(act) = p.with_ws(|ws| Ok(ws.activity.get(&session).cloned().unwrap_or_else(Activity::idle))) else { return };
            if matches!(act.state.as_str(), "working" | "waiting") {
                return;
            }
            let Ok(t) = p.task(n) else { return };
            let stage = if role == "review" { Stage::Review } else { Stage::Implementing };
            let its = if role == "review" { &t.reviewer } else { &t.implementer };
            if t.stage == Stage::Yours && stage == Stage::Implementing && *its == session {
                // the person asked it for something more in its conversation: that is checked and reviewed too
                if p.touched(&t).await {
                    p.go(n, { let p = p.clone(); async move { p.check(n).await } });
                }
                return;
            }
            if t.stage != stage || t.paused || *its != session {
                return;
            }
            if ty == "session.execution.interrupted" || ty == "session.execution.failed" {
                let why = if ty.ends_with("interrupted") { "You stopped its agent".to_string() } else { format!("Its agent's turn failed: {}", act.error.unwrap_or_else(|| "no reason given".into())) };
                let _ = p.change(n, |t| {
                    t.paused = true;
                    t.doing = why.clone();
                    t.log(now_ms(), "stopped", why);
                    p.board_news(t);
                    Ok(())
                });
                p.wake_board();
                return;
            }
            let r = if role == "review" { p.judged(n).await } else { p.implemented(&t).await };
            if let Err(e) = r {
                p.block(n, format!("{e:#}"));
            }
        });
    }

    /// Whether its worktree is no longer what was reviewed
    async fn touched(&self, t: &Task) -> bool {
        let tree = PathBuf::from(&t.worktree);
        let head = git::git(&tree, &["rev-parse", "HEAD"]).await;
        let left = git::git(&tree, &["status", "--porcelain"]).await;
        head.is_ok_and(|h| h != t.commit) || left.is_ok_and(|l| !l.is_empty())
    }

    /// The implementer's turn ended. It is done when it reported; what it left running in the background may still
    /// change files, and wakes it when it ends.
    async fn implemented(&self, t: &Task) -> Result<()> {
        let n = t.number;
        if t.reported {
            return self.check(n).await;
        }
        let running = self.with_ws(|ws| {
            let its = |s: &str| ws.root_of(s).as_deref() == Some(t.implementer.as_str());
            Ok(ws.jobs.values().any(|j| j["root"] == json!(t.implementer) && j["status"] == "running") || ws.children.values().any(|s| !s.side && s.status == "running" && its(&s.session)))
        })?;
        if running {
            return self.change(n, |t| {
                t.doing = "Waiting for what its agent left running in the background".into();
                Ok(())
            });
        }
        if t.reminded {
            return self.check(n).await;
        }
        self.change(n, |t| {
            t.reminded = true;
            Ok(())
        })?;
        self.prompt(&json!({"session": t.implementer, "text": "Your turn ended without a report. If the task is done, call nebula_report and end your turn; if it is not, go on until it is. Nobody is here to answer a question: decide it yourself and say so in the report."})).await.map(|_| ())
    }

    /// The project's checks on what the implementer left, then a review; what fails goes back
    async fn check(&self, n: u32) -> Result<()> {
        let (id, stop) = self.step(n);
        let config = self.0.board.lock().config.clone();
        let t = self.change(n, |t| {
            t.stage = Stage::Checks;
            t.paused = false;
            t.doing = "Running the checks".into();
            t.runs = config.gates.iter().map(|g| Run { name: g.name.clone(), command: g.command.clone(), state: "waiting".into(), ..Default::default() }).collect();
            Ok(t.clone())
        })?;
        let (tree, dir) = (PathBuf::from(&t.worktree), Self::task_dir(&t));
        let on = git::git(&tree, &["symbolic-ref", "--short", "-q", "HEAD"]).await.unwrap_or_default();
        if on != t.branch {
            bail!("its agent left the task's branch {} ({})", t.branch, if on.is_empty() { "no branch is checked out" } else { &on });
        }
        git::commit_all(&tree, &format!("{}\n\nnebula: task {}, round {}", t.title, n, t.round)).await?;
        let commit = git::git(&tree, &["rev-parse", "HEAD"]).await?;
        if !self.is_step(n, id) {
            return Ok(());
        }
        if t.merging {
            let left = git::unresolved(&tree, &t.base).await;
            if !left.is_empty() {
                return self.send_back(n, "Conflicts are left", format!("Conflict markers are still in: {}. Resolve them so that both changes work.", left.join(", "))).await;
            }
        }
        if git::diff(&tree, &t.base).await?.is_empty() {
            let said = self.with_ws(|ws| Ok(ws.state.agent(&t.implementer).map(|a| a.summary.clone()).unwrap_or_default())).unwrap_or_default();
            bail!("its agent ended without changing a file{}", if said.is_empty() { String::new() } else { format!(": {said}") });
        }
        self.change(n, |t| {
            t.commit = commit;
            t.merging = false;
            Ok(())
        })?;
        for (i, g) in config.gates.iter().enumerate() {
            let at_it = self.change_in(n, id, |t| {
                t.runs[i].state = "running".into();
                t.doing = format!("Running {}: {}", g.name.to_lowercase(), g.command);
            })?;
            if !at_it {
                return Ok(());
            }
            let (mut run, full) = if g.command.contains(gates::SHOTS) {
                let at = self.0.dir.join(format!(".nebula/app/checks/{n}/shots/{}", slug(&g.name)));
                gates::capture(g, &dir, &at, gates::LIMIT, stop.clone()).await
            } else {
                gates::run(g, &dir, gates::LIMIT, stop.clone()).await
            };
            for f in &mut run.shots {
                *f = Path::new(f.as_str()).strip_prefix(&self.0.dir).map(|p| p.to_string_lossy().replace('\\', "/")).unwrap_or_else(|_| f.clone());
            }
            if !self.is_step(n, id) {
                return Ok(());
            }
            self.keep_output(n, &g.name, &full);
            if !self.change_in(n, id, |t| t.runs[i] = run)? {
                return Ok(());
            }
        }
        // what the checks wrote over is not part of the change
        self.clean(&self.task(n)?).await?;
        let t = self.task(n)?;
        if t.runs.iter().any(|r| r.state != "passed") {
            let names: Vec<String> = t.runs.iter().filter(|r| r.state != "passed").map(|r| r.name.clone()).collect();
            return self.send_back(n, &format!("{} failed", names.join(" and ")), format!("nebula ran the project's checks on your work, and these did not pass. Fix the cause, not the check.\n\n{}", t.failures())).await;
        }
        self.review(n).await
    }

    /// The worktree as it was committed: no change of a check or a reviewer stays
    async fn clean(&self, t: &Task) -> Result<()> {
        let tree = PathBuf::from(&t.worktree);
        git::git(&tree, &["reset", "--hard", "-q", &t.commit]).await?;
        git::git(&tree, &["clean", "-fdq"]).await.map(|_| ())
    }

    /// Back to the same implementer, unless it went back too many times
    async fn send_back(&self, n: u32, why: &str, text: String) -> Result<()> {
        let max = self.0.sh.settings.lock().board.rounds.max(1);
        let t = self.change(n, |t| {
            t.log(now_ms(), "round", format!("Round {}: {why}", t.round));
            Ok(t.clone())
        })?;
        if t.round >= max {
            self.block(n, format!("{why} after {} round{}", t.round, if t.round == 1 { "" } else { "s" }));
            return Ok(());
        }
        let (id, _) = self.step(n);
        self.change(n, |t| {
            t.round += 1;
            Ok(())
        })?;
        self.implement(n, id, format!("{text}\n\nWhen it is done, call nebula_report again and end your turn."), &format!("Fixing it: {}", lower_first(why))).await
    }

    /// A message to the implementer of a task that is being checked: what it changed would be thrown away
    pub(super) fn may_prompt(&self, session: &str) -> Result<()> {
        let b = self.0.board.lock();
        match b.tasks.iter().find(|t| t.implementer == session && matches!(t.stage, Stage::Checks | Stage::Review) && !t.paused) {
            Some(t) => bail!("task {} is being {}, and what its agent changed now would be lost: wait for it, or stop the task first", t.number, if t.stage == Stage::Checks { "checked" } else { "reviewed" }),
            None => Ok(()),
        }
    }

    /// opencode started again, or its events were not heard for a while: a task whose agent is no longer at work does
    /// not wait for a turn that already ended. `ended`: opencode itself did, and everything in it.
    pub(super) async fn task_recover(&self, ended: bool) {
        let at_work: Vec<(u32, String)> = self.0.board.lock().tasks.iter().filter(|t| matches!(t.stage, Stage::Implementing | Stage::Review) && !t.paused).map(|t| (t.number, if t.stage == Stage::Review { t.reviewer.clone() } else { t.implementer.clone() })).filter(|(_, s)| !s.is_empty() && !engine::bridged(s)).collect();
        if at_work.is_empty() {
            return;
        }
        if ended {
            for (n, _) in at_work {
                self.step(n);
                let why = "opencode ended while its agent worked";
                let _ = self.change(n, |t| {
                    t.paused = true;
                    t.doing = why.into();
                    t.log(now_ms(), "stopped", why);
                    self.board_news(t);
                    Ok(())
                });
            }
            self.wake_board();
            return;
        }
        let Ok(c) = self.client() else { return };
        let Ok(active) = c.active().await else { return };
        for (_, s) in at_work.into_iter().filter(|(_, s)| !active.contains(s)) {
            // one that was just told to start is not at work yet either: only what was seen working has ended
            let was = self.with_ws(|ws| Ok(ws.activity.get_mut(&s).filter(|a| a.state == "working").map(|a| *a = Activity::idle()).is_some())).unwrap_or(false);
            if was {
                self.emit_agent(&s);
                self.task_turn(&s, "session.execution.succeeded");
            }
        }
    }

    /// Another agent, in a session that knows nothing of how the change was made and cannot write
    async fn review(&self, n: u32) -> Result<()> {
        let (id, _) = self.step(n);
        let t = self.change(n, |t| {
            t.stage = Stage::Review;
            t.paused = false;
            t.verdict = None;
            t.reminded = false;
            t.doing = "Waiting for its reviewer".into();
            Ok(t.clone())
        })?;
        if !t.reviewer.is_empty() {
            self.retire(&t.reviewer).await;
        }
        let session = self.hire(&t, "review", &format!("{} · Review", t.number)).await?;
        if !self.is_step(n, id) {
            self.retire(&session).await;
            return Ok(());
        }
        self.change(n, |t| {
            t.reviewer = session.clone();
            t.doing = "Being reviewed".into();
            Ok(())
        })?;
        let checks = if t.runs.is_empty() { "The project has no automatic checks here: read with more care.".to_string() } else { format!("These checks passed on it: {}.", t.runs.iter().map(|r| format!("`{}`", r.command)).collect::<Vec<_>>().join(", ")) };
        let report = if t.report.is_empty() { String::new() } else { format!("\n\n## What its implementer says\n{}", t.report) };
        // what a check captured, for a reviewer that can see
        let shots: Vec<String> = t.runs.iter().flat_map(|r| r.shots.iter()).filter(|f| crate::media::kind(Path::new(f)).is_some_and(|k| k.0 == "image")).cloned().collect();
        let mut files = vec![];
        if !shots.is_empty() && self.sees(&session) {
            files = shots.iter().filter_map(|f| Some(json!({"name": Path::new(f).file_name()?.to_string_lossy(), "data": crate::media::data_url(&self.0.dir.join(f)).ok()?}))).collect();
        }
        let screens = match (shots.len(), files.len()) {
            (0, _) => String::new(),
            (n, 0) => format!("\n\nThe checks captured {n} images of it running, which your model cannot see: say in your summary that nobody looked at them yet."),
            (_, n) => format!("\n\nWith this message come {n} images, in order, that the checks captured of it running. Judge what they show as you judge the code: whether it draws what the task asks, what is broken, cut, unreadable, empty or out of place, and what does not match the rest."),
        };
        let text = format!(
            "{}{report}{screens}\n\n## The change\nYou are in its worktree. Read it with `git diff {}...HEAD` (add `--stat` first when it is large). {checks}\n\nGive your verdict with nebula_review: one entry in `criteria` for each acceptance criterion, in order.",
            t.brief(),
            t.base
        );
        self.prompt(&json!({"session": session, "text": text, "files": files})).await.map(|_| ())
    }

    /// Whether an agent's model takes images
    fn sees(&self, session: &str) -> bool {
        if engine::bridged(session) {
            return true;
        }
        self.with_ws(|ws| {
            let m = ws.sessions.get(session).and_then(|s| s.get("model").filter(|m| !m.is_null())).cloned().unwrap_or_else(|| ws.default_model.clone());
            let id = m.get("id").or_else(|| m.get("modelID")).cloned().unwrap_or_default();
            let found = ws.models.iter().find(|x| x["id"] == id && x["providerID"] == m["providerID"]);
            Ok(found.and_then(|x| x.pointer("/capabilities/input").and_then(Value::as_array)).is_some_and(|i| i.iter().any(|x| x == "image")))
        })
        .unwrap_or(false)
    }

    /// Where a task's files are: its worktree, or the project once that is gone
    pub(super) fn task_root(&self, n: u32) -> Result<PathBuf> {
        let t = self.task(n)?;
        let tree = PathBuf::from(&t.worktree);
        Ok(if t.worktree.is_empty() || !tree.exists() { self.0.dir.clone() } else { tree })
    }

    /// Opens what a task made (0: the project as it is) for the person to try, until they close it or say Stop
    fn play(&self, n: u32) -> Result<()> {
        let command = self.0.board.lock().config.play.trim().to_string();
        if command.is_empty() {
            bail!("say in Checks and roles how to open it");
        }
        let dir = if n == 0 { self.0.dir.clone() } else { Self::task_dir(&self.task(n)?) };
        if !dir.exists() {
            bail!("task {n} has no worktree any more");
        }
        let (tx, stop) = watch::channel(false);
        {
            let mut p = self.0.playing.lock();
            if p.contains_key(&n) {
                bail!("it is open already");
            }
            p.insert(n, tx);
        }
        self.emit_board();
        let me = self.clone();
        tokio::spawn(async move {
            let gate = gates::Gate { name: "Play".into(), command };
            let (run, full) = gates::run_with(&gate, &dir, Duration::from_secs(24 * 3600), stop, &[], false).await;
            me.0.playing.lock().remove(&n);
            me.keep_output(n, "Play", &full);
            // what trying it wrote in the worktree is not part of the change
            if let Ok(t) = me.task(n) {
                let idle = me.with_ws(|ws| Ok(ws.activity.get(&t.implementer).is_none_or(|a| a.state == "idle"))).unwrap_or(false);
                if t.stage == Stage::Yours && idle && Path::new(&t.worktree).exists() {
                    let _ = me.clean(&t).await;
                }
            }
            if run.state == "failed" {
                let last = run.output.lines().rev().find(|l| !l.trim().is_empty() && !l.starts_with('(')).unwrap_or(&run.output).to_string();
                me.toast("error", format!("It ended with an error: {last}"));
            }
            me.emit_board();
        });
        Ok(())
    }

    /// The reviewer's turn ended
    async fn judged(&self, n: u32) -> Result<()> {
        let t = self.task(n)?;
        // whatever it managed to write is gone: what the person approves is what was reviewed
        self.clean(&t).await?;
        let Some(v) = t.verdict.clone() else {
            if t.reminded {
                bail!("its reviewer gave no verdict");
            }
            self.change(n, |t| {
                t.reminded = true;
                Ok(())
            })?;
            return self.prompt(&json!({"session": t.reviewer, "text": "Give your verdict now with the nebula_review tool, then end your turn."})).await.map(|_| ());
        };
        if !v.approved {
            return self.send_back(n, "The review asks for changes", format!("Another agent reviewed your work and it is not ready. Fix every `must` and every criterion that is not met, and the `should` ones you agree with; where you disagree, say why in your report.\n\n{}", t.findings())).await;
        }
        let t = self.change(n, |t| {
            t.stage = Stage::Yours;
            t.doing = "Checked and reviewed: it is up to you".into();
            t.log(now_ms(), "stage", format!("Approved by its reviewer in round {}", t.round));
            Ok(t.clone())
        })?;
        self.retire(&t.reviewer).await;
        self.board_news(&t);
        self.wake_board();
        Ok(())
    }

    /// An agent whose part is over: its conversation stays readable from the task
    async fn retire(&self, session: &str) {
        if self.with_ws(|ws| Ok(ws.state.agent(session).is_some_and(|a| !a.archived))).unwrap_or(false) {
            let _ = self.method("agent.archive", json!({"session": session})).await;
        }
    }

    // ---- what the agents say ----

    pub(super) fn board_text(&self) -> String {
        let b = self.0.board.lock();
        if b.tasks.is_empty() {
            return "The board is empty.".into();
        }
        b.tasks.iter().map(|t| format!("- {} · {} ({}{}). {}", t.number, t.title, serde_json::to_value(t.stage).ok().and_then(|s| s.as_str().map(str::to_string)).unwrap_or_default(), if t.paused { ", stopped" } else { "" }, goal_from(&t.goal))).collect::<Vec<_>>().join("\n")
    }

    pub(super) fn task_put(&self, session: &str, p: &Value) -> Result<String, String> {
        let r = || -> Result<String> {
            let (task, role, letter) = self.with_ws(|ws| ws.state.agent(session).map(|a| (a.task, a.role.clone(), a.letter.clone())).ok_or_else(|| anyhow!("this session is not one of nebula's agents")))?;
            let of = p.get("number").and_then(Value::as_u64).map(|n| n as u32);
            // a planner's own card first; then the ones it names, or new ones
            let n = match of {
                Some(n) => n,
                None if role == "plan" && task > 0 => {
                    let done = self.with_ws(|ws| Ok(ws.state.agent(session).is_some_and(|a| a.wrote)))?;
                    if done && self.task(task).is_ok_and(|t| p["title"].as_str().is_some_and(|x| !x.is_empty() && x != t.title)) {
                        0
                    } else {
                        task
                    }
                }
                None => 0,
            };
            if n == 0 {
                let mut t = Task { planner: if role == "plan" { session.into() } else { String::new() }, ..Default::default() };
                fill(&mut t, p);
                if t.title.is_empty() || t.goal.is_empty() {
                    bail!("a task needs a title and a goal");
                }
                t.log(now_ms(), "stage", format!("Written by agent {letter}"));
                let n = self.board(|b| Ok(b.add(t, now_ms())))?;
                self.emit_board();
                return Ok(format!("Task {n} is on the board, as a draft. The user approves it there."));
            }
            self.change(n, |t| {
                if t.stage != Stage::Draft {
                    bail!("task {n} is no longer a draft: the user has to take it back first");
                }
                fill(t, p);
                Ok(())
            })?;
            self.with_ws(|ws| {
                if let Some(a) = ws.state.agent_mut(session) {
                    a.wrote = true;
                }
                Self::save_state(ws);
                Ok(())
            })?;
            Ok(format!("Task {n} is updated. The user approves it on the board; nothing starts before that."))
        };
        r().map_err(|e| format!("{e:#}"))
    }

    fn task_of(&self, session: &str, reviewer: bool) -> Result<u32, String> {
        let b = self.0.board.lock();
        let t = b.tasks.iter().find(|t| if reviewer { t.reviewer == session && t.stage == Stage::Review } else { t.implementer == session && t.stage == Stage::Implementing });
        t.map(|t| t.number).ok_or_else(|| if reviewer { "no task waits for your review".into() } else { "you are not implementing a task of the board".into() })
    }

    pub(super) fn task_report(&self, session: &str, p: &Value) -> Result<String, String> {
        let n = self.task_of(session, false)?;
        let s = |k: &str, max: usize| p.get(k).and_then(Value::as_str).unwrap_or_default().trim().chars().take(max).collect::<String>();
        if s("summary", 10).is_empty() {
            return Err("say in `summary` what you changed".into());
        }
        self.change(n, |t| {
            t.reported = true;
            t.report = s("summary", 6000);
            t.verify = s("verify", 3000);
            t.message = s("commit", 3000);
            Ok(())
        })
        .map_err(|e| e.to_string())?;
        Ok("Reported. End your turn now: nebula runs the checks, then another agent reviews.".into())
    }

    pub(super) fn task_verdict(&self, session: &str, p: &Value) -> Result<String, String> {
        let n = self.task_of(session, true)?;
        let approved = match p.get("verdict").and_then(Value::as_str) {
            Some("approve") => true,
            Some("changes") => false,
            _ => return Err("`verdict` is approve or changes".into()),
        };
        let findings: Vec<Finding> = serde_json::from_value(p.get("findings").cloned().unwrap_or_else(|| json!([]))).map_err(|e| format!("findings: {e}"))?;
        let criteria: Vec<Met> = serde_json::from_value(p.get("criteria").cloned().unwrap_or_else(|| json!([]))).map_err(|e| format!("criteria: {e}"))?;
        let want = self.task(n).map(|t| t.criteria.len()).unwrap_or(0);
        if criteria.len() != want {
            return Err(format!("`criteria` needs one entry for each of the {want} acceptance criteria, in order"));
        }
        // the words and the marks have to say the same
        if approved && (criteria.iter().any(|m| !m.met) || findings.iter().any(|f| f.severity == "must")) {
            return Err("a change with a criterion not met or a `must` finding cannot be approved: ask for changes, or correct them".into());
        }
        if !approved && criteria.iter().all(|m| m.met) && findings.iter().all(|f| f.severity == "nit") {
            return Err("say what has to change: a `must` or `should` finding, or a criterion that is not met".into());
        }
        let v = Verdict { approved, summary: p.get("summary").and_then(Value::as_str).unwrap_or_default().trim().to_string(), findings, criteria };
        self.change(n, |t| {
            t.log(now_ms(), "verdict", format!("{}: {}", if approved { "Approved" } else { "Changes asked" }, v.summary));
            t.verdict = Some(v);
            Ok(())
        })
        .map_err(|e| e.to_string())?;
        Ok("Recorded. End your turn now.".into())
    }

    // ---- what the person does ----

    pub(super) async fn board_call(&self, method: &str, p: &Value) -> Result<Value> {
        let n = p.get("number").and_then(Value::as_u64).unwrap_or(0) as u32;
        let s = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default().trim().to_string();
        // these run commands in the project
        if matches!(method, "board.approve" | "board.start" | "board.resume" | "board.changes" | "board.update" | "board.play") && !self.0.board.lock().config.confirmed {
            bail!("look at the board's checks first: they run commands in this project");
        }
        match method {
            // what the project has, for the screen that shows and sets it
            "board.info" => {
                let repo = git::repo(&self.0.dir).await;
                Ok(json!({
                    "repo": repo.as_ref().map(|r| json!({"branch": r.branch, "dirty": r.dirty})),
                    "found": gates::detect(&self.0.dir),
                }))
            }
            // a folder that is not a repository yet, made one because the person asked
            "board.init" => {
                if git::repo(&self.0.dir).await.is_none() {
                    if git::git(&self.0.dir, &["rev-parse", "--git-dir"]).await.is_err() {
                        git::git(&self.0.dir, &["init", "-q"]).await?;
                    }
                    git::exclude_nebula(&self.0.dir).await?;
                    exclude_generated(&self.0.dir).await?;
                    // secrets the project forgot to ignore stay out of its first commit
                    for f in gates::detect(&self.0.dir).copy {
                        git::exclude(&self.0.dir, &f, &format!("/{}", f.replace('\\', "/"))).await?;
                    }
                    git::git(&self.0.dir, &["add", "-A"]).await?;
                    git::git(&self.0.dir, &["commit", "-q", "--allow-empty", "-m", "First commit"]).await?;
                }
                Ok(json!(true))
            }
            "board.config" => {
                let mut c: Config = serde_json::from_value(p.get("config").cloned().unwrap_or_default()).context("config")?;
                c.gates.retain(|g| !g.command.trim().is_empty());
                for (i, g) in c.gates.iter_mut().enumerate() {
                    if g.name.trim().is_empty() {
                        g.name = format!("Check {}", i + 1);
                    }
                }
                for f in c.copy.iter().filter(|f| !f.trim().is_empty()) {
                    if !Path::new(f).components().all(|c| matches!(c, std::path::Component::Normal(_))) {
                        bail!("{f} is not a path inside the project");
                    }
                }
                c.copy.retain(|f| !f.trim().is_empty());
                c.confirmed = true;
                crate::board::confirm(&self.0.dir, &c)?;
                self.board(|b| {
                    b.config = c;
                    Ok(())
                })?;
                self.emit_board();
                Ok(json!(true))
            }
            // a card from what the person wrote; `plan`: with an agent to write it with them
            "board.create" => {
                let text = s("text");
                if text.is_empty() {
                    bail!("say what the task is");
                }
                let mut t = Task { title: goal_from(&text).chars().take(80).collect(), goal: text.clone(), kind: s("kind"), ..Default::default() };
                t.log(now_ms(), "stage", "Written by you");
                let n = self.board(|b| Ok(b.add(t, now_ms())))?;
                self.emit_board();
                if p.get("plan").and_then(Value::as_bool).unwrap_or(false) {
                    let t = self.task(n)?;
                    let planner = match self.hire(&t, "plan", &format!("{n} · Plan")).await {
                        Ok(s) => s,
                        // the card stays: it can be written by hand, or planned later
                        Err(e) => {
                            self.toast("error", format!("No planner for task {n}: {e:#}"));
                            return Ok(json!({"number": n}));
                        }
                    };
                    self.change(n, |t| {
                        t.planner = planner.clone();
                        Ok(())
                    })?;
                    let files = p.get("files").cloned().unwrap_or(Value::Null);
                    self.prompt(&json!({"session": planner, "text": text, "files": files})).await?;
                }
                Ok(json!({"number": n}))
            }
            // an agent to write the card with, for one that has none
            "board.plan" => {
                let t = self.task(n)?;
                if t.stage != Stage::Draft {
                    bail!("only a draft is planned");
                }
                let known = !t.planner.is_empty() && self.with_ws(|ws| Ok(ws.state.agent(&t.planner).is_some()))?;
                let planner = if known { t.planner.clone() } else { self.hire(&t, "plan", &format!("{n} · Plan")).await? };
                self.unarchive(&planner).await;
                self.change(n, |t| {
                    t.planner = planner.clone();
                    Ok(())
                })?;
                if !known {
                    self.prompt(&json!({"session": planner, "text": format!("{}\nPlan this task.", t.brief())})).await?;
                }
                Ok(json!({"session": planner}))
            }
            "board.put" => {
                self.change(n, |t| {
                    if !matches!(t.stage, Stage::Draft | Stage::Ready) {
                        bail!("a task that started is changed by asking its agent");
                    }
                    fill(t, p.get("fields").unwrap_or(&Value::Null));
                    if let Some(r) = p.pointer("/fields/roles") {
                        t.roles = serde_json::from_value(r.clone()).context("roles")?;
                        t.roles.retain(|_, r| !r.model.is_empty());
                    }
                    Ok(())
                })?;
                Ok(json!(true))
            }
            "board.approve" => {
                if git::repo(&self.0.dir).await.is_none() {
                    bail!("tasks need a git repository with at least one commit");
                }
                let t = self.change(n, |t| {
                    if t.stage != Stage::Draft {
                        bail!("task {n} was approved already");
                    }
                    if t.title.trim().is_empty() || t.goal.trim().is_empty() {
                        bail!("the task needs a title and a goal");
                    }
                    t.stage = Stage::Ready;
                    t.doing = String::new();
                    t.log(now_ms(), "stage", "Approved by you");
                    Ok(t.clone())
                })?;
                self.retire(&t.planner).await;
                self.wake_board();
                Ok(json!(true))
            }
            // the approved ones that wait: after nebula opens nothing starts before the person says so
            "board.start" => {
                self.wake_board();
                Ok(json!(true))
            }
            // one of its agents' conversations, brought back when its part was over
            "board.agent" => {
                let t = self.task(n)?;
                let session = match s("role").as_str() {
                    "plan" => t.planner,
                    "review" => t.reviewer,
                    _ => t.implementer,
                };
                if session.is_empty() {
                    bail!("task {n} has no such agent yet");
                }
                self.unarchive(&session).await;
                Ok(json!({"session": session}))
            }
            "board.back" => {
                self.change(n, |t| {
                    if t.stage != Stage::Ready {
                        bail!("task {n} is not waiting to start");
                    }
                    t.stage = Stage::Draft;
                    Ok(())
                })?;
                Ok(json!(true))
            }
            "board.stop" => {
                let t = self.task(n)?;
                if !t.stage.active() {
                    bail!("task {n} is not at work");
                }
                self.step(n);
                self.change(n, |t| {
                    t.paused = true;
                    t.doing = "Stopped by you".into();
                    for r in t.runs.iter_mut().filter(|r| r.state == "running" || r.state == "waiting") {
                        r.state = "stopped".into();
                    }
                    t.log(now_ms(), "person", "You stopped it");
                    Ok(())
                })?;
                let at = if t.stage == Stage::Review { &t.reviewer } else { &t.implementer };
                if !at.is_empty() {
                    let _ = self.method("agent.interrupt", json!({"session": at})).await;
                }
                self.wake_board();
                Ok(json!(true))
            }
            "board.resume" => {
                let t = self.task(n)?;
                if !(t.stage.active() && t.paused) {
                    bail!("task {n} is not stopped");
                }
                self.change(n, |t| {
                    t.paused = false;
                    t.log(now_ms(), "person", "You had it go on");
                    Ok(())
                })?;
                let ready = !t.worktree.is_empty() && Path::new(&t.worktree).exists();
                let me = self.clone();
                self.go(n, async move { match t.stage {
                    Stage::Checks if ready => me.check(n).await,
                    // its implementer may have been told something meanwhile
                    Stage::Review if ready && me.touched(&t).await => me.check(n).await,
                    Stage::Review if ready => me.review(n).await,
                    _ if ready && !t.implementer.is_empty() => {
                        let (id, _) = me.step(n);
                        me.implement(n, id, "Go on with the task from where you stopped. When it is done, call nebula_report and end your turn.".into(), "Implementing").await
                    }
                    _ => me.begin(n, None).await,
                } });
                Ok(json!(true))
            }
            // the person's own words: the rounds count again from the first
            "board.changes" => {
                let text = s("text");
                let t = self.task(n)?;
                if !matches!(t.stage, Stage::Yours | Stage::Blocked) && !(t.stage == Stage::Done && t.outcome == "request") {
                    bail!("task {n} is not waiting for you");
                }
                self.change(n, |t| {
                    t.log(now_ms(), "person", if text.is_empty() { "You had it try again".to_string() } else { format!("You asked: {text}") });
                    t.stage = Stage::Implementing;
                    t.round = 1;
                    t.doing = "Implementing".into();
                    Ok(())
                })?;
                let mut why = vec![];
                if t.stage == Stage::Blocked {
                    why.push(format!("The task stopped here: {}.", t.doing.trim_end_matches('.')));
                    why.extend([t.failures(), if t.verdict.as_ref().is_some_and(|v| !v.approved) { t.findings() } else { String::new() }].into_iter().filter(|x| !x.is_empty()));
                }
                why.push(if text.is_empty() { "Try again.".into() } else { format!("The user looked at the task and asks:\n{text}") });
                let why = why.join("\n\n");
                let me = self.clone();
                self.go(n, async move {
                    if t.worktree.is_empty() || t.implementer.is_empty() || !Path::new(&t.worktree).exists() {
                        return me.begin(n, Some(why)).await;
                    }
                    let (id, _) = me.step(n);
                    me.implement(n, id, format!("{why}\n\nWhen it is done, call nebula_report again and end your turn."), "Making the changes you asked for").await
                });
                Ok(json!(true))
            }
            // the base's new commits brought into the task, then the checks and the review again
            "board.update" => {
                let t = self.task(n)?;
                if t.stage != Stage::Yours {
                    bail!("task {n} is not waiting for you");
                }
                self.bring_base(&t).await?;
                Ok(json!(true))
            }
            "board.play" => {
                let playing = self.0.playing.lock().get(&n).map(|tx| tx.send(true));
                if playing.is_none() {
                    self.play(n)?;
                }
                Ok(json!(playing.is_none()))
            }
            "board.diff" => {
                let t = self.task(n)?;
                if t.worktree.is_empty() || !Path::new(&t.worktree).exists() {
                    return Ok(json!({"files": [], "behind": 0}));
                }
                let tree = PathBuf::from(&t.worktree);
                Ok(json!({"files": git::diff(&tree, &t.base).await?, "behind": git::behind(&tree, &t.base).await}))
            }
            "board.output" => {
                let file = self.0.dir.join(format!(".nebula/app/checks/{n}/{}.log", slug(&s("name"))));
                Ok(json!({"text": std::fs::read_to_string(file).unwrap_or_default()}))
            }
            "board.finish" => self.finish(n, &s("how"), &s("message")).await,
            // the task, its worktree and its branch: the person was told that its work goes too
            "board.discard" => {
                let t = self.task(n)?;
                self.step(n);
                for a in t.agents() {
                    self.retire(&a).await;
                }
                if !t.worktree.is_empty() {
                    let top = git::repo(&self.0.dir).await.map(|r| r.top).unwrap_or_else(|| self.0.dir.clone());
                    self.tidy(&top, &t).await;
                    if t.outcome.is_empty() && !t.branch.is_empty() {
                        let _ = git::git(&top, &["branch", "-D", &t.branch]).await;
                    }
                }
                let _ = std::fs::remove_dir_all(self.0.dir.join(format!(".nebula/app/checks/{n}")));
                self.board(|b| {
                    b.tasks.retain(|t| t.number != n);
                    Ok(())
                })?;
                self.emit_board();
                self.wake_board();
                Ok(json!(true))
            }
            _ => bail!("unknown method {method}"),
        }
    }

    /// Goes on with a task on its own; what stops it is shown on its card
    fn go(&self, n: u32, f: impl std::future::Future<Output = Result<()>> + Send + 'static) {
        let me = self.clone();
        tokio::spawn(async move {
            if let Err(e) = f.await {
                me.block(n, format!("{e:#}"));
            }
        });
    }

    async fn bring_base(&self, t: &Task) -> Result<()> {
        let n = t.number;
        let files = git::update(Path::new(&t.worktree), &t.base).await?;
        self.change(n, |t| {
            t.merging = !files.is_empty();
            t.round = 1;
            t.log(now_ms(), "person", format!("{} brought into the task{}", t.base, if files.is_empty() { String::new() } else { format!(", with conflicts in {}", files.join(", ")) }));
            Ok(())
        })?;
        let base = t.base.clone();
        if files.is_empty() {
            let me = self.clone();
            self.go(n, async move { me.check(n).await });
        } else {
            let me = self.clone();
            self.go(n, async move {
                let (id, _) = me.step(n);
                let text = format!("The branch {base} got new commits, and nebula merged it into yours: these files conflict: {}. Resolve them so that both changes work, without committing. Then call nebula_report again and end your turn.", files.join(", "));
                me.implement(n, id, text, &format!("Resolving conflicts with {base}")).await
            });
        }
        Ok(())
    }

    /// What the person decided: merged into the base, a pull request, or the branch as it is
    async fn finish(&self, n: u32, how: &str, message: &str) -> Result<Value> {
        let t = self.task(n)?;
        if t.stage != Stage::Yours {
            bail!("task {n} is not waiting for you");
        }
        let working = self.with_ws(|ws| Ok(ws.activity.get(&t.implementer).is_some_and(|a| a.state != "idle"))).unwrap_or(false);
        if working {
            bail!("its agent is at work on it: wait for it to end, or stop it");
        }
        if how != "keep" && git::git(Path::new(&t.worktree), &["rev-parse", "HEAD"]).await? != t.commit {
            let me = self.clone();
            self.go(n, async move { me.check(n).await });
            bail!("it changed after it was reviewed: it is checked and reviewed again first");
        }
        let message = if message.is_empty() { t.title.clone() } else { message.to_string() };
        let top = git::repo(&self.0.dir).await.map(|r| r.top).ok_or_else(|| anyhow!("the project's repository cannot be read"))?;
        let tree = PathBuf::from(&t.worktree);
        let (outcome, url, said) = match how {
            "merge" => match git::squash(&top, &tree, &t.base, &message).await? {
                git::Merged::Conflicts(files) => {
                    self.bring_base(&t).await?;
                    return Ok(json!({"conflicts": files}));
                }
                git::Merged::Commit(c) => ("merged", String::new(), format!("Merged into {} as {}", t.base, &c[..10.min(c.len())])),
            },
            "request" => {
                let (title, body) = message.split_once('\n').unwrap_or((&message, ""));
                let url = git::pull_request(&tree, &t.branch, &t.base, title.trim(), body.trim()).await?;
                ("request", url.clone(), format!("Pushed, with a request open: {url}"))
            }
            "keep" => ("kept", String::new(), format!("Left on the branch {}", t.branch)),
            _ => bail!("unknown way to finish: {how:?}"),
        };
        self.change(n, |t| {
            t.stage = Stage::Done;
            t.outcome = outcome.into();
            t.url = url.clone();
            t.doing = said.clone();
            t.runs.iter_mut().for_each(|r| r.output.clear());
            if outcome != "request" {
                t.worktree.clear();
            }
            t.log(now_ms(), "merged", said);
            Ok(())
        })?;
        for a in t.agents() {
            self.retire(&a).await;
        }
        // a request may still get changes: its worktree waits for them
        if outcome != "request" {
            self.tidy(&top, &t).await;
        }
        if outcome == "merged" {
            let _ = git::git(&top, &["branch", "-D", &t.branch]).await;
        }
        Ok(json!({"url": url}))
    }

    /// Its worktree gone. What the person decided holds when some file of it cannot be removed: they are told where it is.
    async fn tidy(&self, top: &Path, t: &Task) {
        let open = self.0.playing.lock().get(&t.number).map(|tx| tx.send(true)).is_some();
        if open {
            tokio::time::sleep(Duration::from_millis(400)).await;
        }
        let tree = Path::new(&t.worktree);
        if let Err(e) = git::remove_worktree(top, tree).await {
            self.toast("warn", format!("Task {}'s worktree could not be removed whole ({e:#}). What is left is in {}", t.number, tree.display()));
        }
    }
}

fn checks_text(c: &Config) -> String {
    if c.gates.is_empty() {
        return String::new();
    }
    format!(" When you finish, nebula runs: {}.", c.gates.iter().map(|g| format!("`{}`", g.command)).collect::<Vec<_>>().join(", "))
}

fn lower_first(s: &str) -> String {
    let mut c = s.chars();
    c.next().map(|f| f.to_lowercase().chain(c).collect()).unwrap_or_default()
}

/// The fields a person or a planner writes; the ones not named stay
fn fill(t: &mut Task, p: &Value) {
    let s = |k: &str, max: usize| p.get(k).and_then(Value::as_str).map(|v| v.trim().chars().take(max).collect::<String>());
    let list = |k: &str| {
        p.get(k).and_then(Value::as_array).map(|l| l.iter().filter_map(Value::as_str).map(|x| x.trim().to_string()).filter(|x| !x.is_empty()).take(60).collect::<Vec<_>>())
    };
    if let Some(v) = s("title", 120).filter(|v| !v.is_empty()) {
        t.title = v.replace('\n', " ");
    }
    if let Some(v) = s("goal", 8000) {
        t.goal = v;
    }
    if let Some(v) = s("plan", 40_000) {
        t.plan = v;
    }
    if let Some(v) = s("risks", 8000) {
        t.risks = v;
    }
    if let Some(v) = s("kind", 20) {
        t.kind = if matches!(v.as_str(), "design" | "art") { v } else { String::new() };
    }
    if let Some(v) = list("criteria") {
        t.criteria = v;
    }
    if let Some(v) = list("files") {
        t.files = v;
    }
}
