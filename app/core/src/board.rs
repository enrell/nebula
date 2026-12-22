//! The task board of a project (`<workspace>/.nebula/app/board.json`): each task from its draft to what the person
//! approves, with the branch it is made on, how its checks ended and what its reviewer found. How a task moves is in
//! harness/tasks.rs.

use crate::catalog::{write_atomic, write_private};
use crate::gates::{self, Gate};
use anyhow::{anyhow, Result};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// Where a task is, in the order it goes
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Default, Hash)]
#[serde(rename_all = "lowercase")]
pub enum Stage {
    /// being written, by the person or with a planner
    #[default]
    Draft,
    /// approved, waiting for its turn
    Ready,
    Implementing,
    Checks,
    Review,
    /// the person decides
    Yours,
    Done,
    /// it needs the person to go on
    Blocked,
}

impl Stage {
    /// nebula and its agents are on it
    pub fn active(self) -> bool {
        matches!(self, Stage::Implementing | Stage::Checks | Stage::Review)
    }
}

/// The model and effort of a role, and what it may do without asking (Claude's modes)
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Role {
    /// provider/model ("": the default of this kind of work)
    pub model: String,
    pub variant: String,
    pub mode: String,
}

/// What the board does in every project, kept with the app's settings
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase", default)]
pub struct BoardSettings {
    /// tasks at work at the same time, in one project
    pub parallel: usize,
    /// times a task goes back to its implementer before it stops and waits for the person
    pub rounds: u32,
    /// "plan", "implement", "review" -> who does it; "games.art" and the like for one kind of work
    pub roles: BTreeMap<String, Role>,
}

impl Default for BoardSettings {
    fn default() -> Self {
        BoardSettings { parallel: 2, rounds: 3, roles: BTreeMap::new() }
    }
}

/// What the board needs to know about one project
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Config {
    /// the person looked at it: until then it is nebula's suggestion, and no task starts
    pub confirmed: bool,
    /// a command line that prepares a fresh copy of the project ("": none)
    pub setup: String,
    pub gates: Vec<Gate>,
    /// files git leaves out that a copy needs (.env)
    pub copy: Vec<String>,
    /// a command line that opens what is being made, for the person to try it
    pub play: String,
    /// the branch tasks start from and are merged into ("": the one checked out)
    pub base: String,
}

impl Config {
    /// The parts that run or are copied: what the person says yes to
    fn runs(&self) -> Value {
        json!({"setup": self.setup, "gates": self.gates, "copy": self.copy, "play": self.play})
    }
}

/// What the person confirmed for each project, by its folder. It is kept with nebula's settings and not in the project:
/// a repository can bring a board.json of its own, and an agent can write one.
fn confirmed() -> (PathBuf, serde_json::Map<String, Value>) {
    let file = crate::state::config_dir().join("boards.json");
    let known = std::fs::read(&file).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
    (file, known)
}

pub fn confirm(dir: &Path, config: &Config) -> Result<()> {
    static ONE: parking_lot::Mutex<()> = parking_lot::Mutex::new(());
    let _one = ONE.lock();
    let (file, mut known) = confirmed();
    known.insert(dir.to_string_lossy().into(), config.runs());
    write_private(&file, &serde_json::to_vec_pretty(&known)?)
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Finding {
    /// must | should | nit
    pub severity: String,
    pub file: String,
    pub line: Option<u64>,
    pub text: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Met {
    pub met: bool,
    pub note: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Verdict {
    pub approved: bool,
    pub summary: String,
    pub findings: Vec<Finding>,
    /// one for each of the task's criteria, in their order
    pub criteria: Vec<Met>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Event {
    pub time: f64,
    /// what happened: stage | round | verdict | person | merged | …
    pub kind: String,
    pub text: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Task {
    pub number: u32,
    pub title: String,
    pub goal: String,
    /// Markdown
    pub plan: String,
    pub criteria: Vec<String>,
    pub files: Vec<String>,
    pub risks: String,
    /// which role implements it ("": implement; "design" or "art" in a game)
    pub kind: String,
    pub stage: Stage,
    pub created: f64,
    pub updated: f64,
    /// a role -> who does it, for this task alone
    pub roles: BTreeMap<String, Role>,

    /// stopped by the person, or by nebula closing: `doing` says why
    pub paused: bool,
    /// one line on what is happening, or on why it stopped
    pub doing: String,
    /// 1 the first time it is implemented since the person last had a say
    pub round: u32,

    pub base: String,
    pub branch: String,
    /// the root of its worktree ("" when it has none)
    pub worktree: String,
    /// the project's folder inside the repository
    pub prefix: String,
    /// its worktree went through the setup
    pub prepared: bool,
    /// the commit its checks ran on and its reviewer reads
    pub commit: String,
    /// the base was merged into it and left conflicts to resolve
    pub merging: bool,

    pub planner: String,
    pub implementer: String,
    pub reviewer: String,
    /// its implementer said it is done, since it was last told to work
    pub reported: bool,
    /// who works on it ended without its report or verdict and was asked for it
    pub reminded: bool,

    pub runs: Vec<gates::Run>,
    pub verdict: Option<Verdict>,
    /// what the implementer says it did, how to see it, and the message its commit should have
    pub report: String,
    pub verify: String,
    pub message: String,
    /// where it ended: merged | request | kept
    pub outcome: String,
    pub url: String,
    pub history: Vec<Event>,
}

impl Task {
    pub fn log(&mut self, time: f64, kind: &str, text: impl Into<String>) {
        self.history.push(Event { time, kind: kind.into(), text: text.into() });
        let n = self.history.len();
        if n > 200 {
            self.history.drain(..n - 200);
        }
    }

    /// Its agents' sessions
    pub fn agents(&self) -> Vec<String> {
        [&self.planner, &self.implementer, &self.reviewer].into_iter().filter(|s| !s.is_empty()).cloned().collect()
    }

    /// The task as its agents read it
    pub fn brief(&self) -> String {
        let mut t = format!("# Task {}: {}\n", self.number, self.title);
        let mut part = |name: &str, text: &str| {
            if !text.trim().is_empty() {
                t.push_str(&format!("\n## {name}\n{}\n", text.trim()));
            }
        };
        part("Goal", &self.goal);
        part("Plan", &self.plan);
        part("Acceptance criteria", &self.criteria.iter().enumerate().map(|(i, c)| format!("{}. {c}", i + 1)).collect::<Vec<_>>().join("\n"));
        part("Files it is expected to touch", &self.files.iter().map(|f| format!("- {f}")).collect::<Vec<_>>().join("\n"));
        part("Risks", &self.risks);
        t
    }

    /// The checks that failed, for who has to fix them
    pub fn failures(&self) -> String {
        self.runs.iter().filter(|r| r.state == "failed").map(|r| format!("### {} failed: `{}`\n```\n{}\n```", r.name, r.command, r.output.trim())).collect::<Vec<_>>().join("\n\n")
    }

    /// What the reviewer wants changed
    pub fn findings(&self) -> String {
        let Some(v) = &self.verdict else { return String::new() };
        let mut t = v.summary.trim().to_string();
        for (i, m) in v.criteria.iter().enumerate().filter(|(_, m)| !m.met) {
            t.push_str(&format!("\n- Criterion {} is not met{}: {}", i + 1, self.criteria.get(i).map(|c| format!(" ({c})")).unwrap_or_default(), m.note.trim()));
        }
        for f in &v.findings {
            let at = match (f.file.is_empty(), f.line) {
                (true, _) => String::new(),
                (false, Some(l)) => format!(" {}:{l}", f.file),
                (false, None) => format!(" {}", f.file),
            };
            t.push_str(&format!("\n- [{}]{at}: {}", f.severity, f.text.trim()));
        }
        t
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Board {
    pub last: u32,
    pub config: Config,
    pub tasks: Vec<Task>,
}

impl Board {
    fn path(dir: &Path) -> PathBuf {
        dir.join(".nebula/app/board.json")
    }

    /// Read when its project opens. Nothing goes on by itself: what was at work when nebula closed waits for the person.
    /// `trees`: where nebula makes the worktrees; a task that names another folder does not get to have it
    pub fn load(dir: &Path, trees: &Path) -> Board {
        let mut b: Board = std::fs::read(Self::path(dir)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
        b.config.confirmed &= confirmed().1.get(dir.to_string_lossy().as_ref()) == Some(&b.config.runs());
        for t in b.tasks.iter_mut().filter(|t| !t.worktree.is_empty()) {
            let at = Path::new(&t.worktree);
            if !at.starts_with(trees) || at.components().any(|c| matches!(c, std::path::Component::ParentDir)) {
                (t.worktree, t.branch, t.prepared) = (String::new(), String::new(), false);
            }
        }
        for t in b.tasks.iter_mut().filter(|t| t.stage.active() && !t.paused) {
            t.paused = true;
            t.doing = "nebula closed while it was at work".into();
            for r in t.runs.iter_mut().filter(|r| r.state == "running" || r.state == "waiting") {
                r.state = "stopped".into();
            }
        }
        b
    }

    pub fn save(&self, dir: &Path) -> Result<()> {
        let p = Self::path(dir);
        if let Some(d) = p.parent() {
            std::fs::create_dir_all(d)?;
        }
        write_atomic(&p, &serde_json::to_vec_pretty(self)?)
    }

    pub fn task(&self, n: u32) -> Result<&Task> {
        self.tasks.iter().find(|t| t.number == n).ok_or_else(|| anyhow!("there is no task {n}"))
    }

    pub fn task_mut(&mut self, n: u32) -> Result<&mut Task> {
        self.tasks.iter_mut().find(|t| t.number == n).ok_or_else(|| anyhow!("there is no task {n}"))
    }

    pub fn add(&mut self, mut t: Task, now: f64) -> u32 {
        self.last += 1;
        t.number = self.last;
        t.created = now;
        t.updated = now;
        self.tasks.push(t);
        self.last
    }

    /// The next one to start, when there is room for it: the one approved first
    pub fn next_ready(&self, parallel: usize) -> Option<u32> {
        if self.tasks.iter().filter(|t| t.stage.active() && !t.paused).count() >= parallel.max(1) {
            return None;
        }
        self.tasks.iter().filter(|t| t.stage == Stage::Ready).min_by(|a, b| a.updated.total_cmp(&b.updated)).map(|t| t.number)
    }

    /// How many wait for the person, stopped, and are at work
    pub fn counts(&self) -> (usize, usize, usize) {
        let n = |f: &dyn Fn(&&Task) -> bool| self.tasks.iter().filter(f).count();
        (n(&|t| t.stage == Stage::Yours), n(&|t| t.stage == Stage::Blocked || (t.stage.active() && t.paused)), n(&|t| t.stage.active() && !t.paused))
    }
}

/// A name for a branch and a folder: ASCII words of the title
pub fn slug(title: &str) -> String {
    let plain = |c: char| match c.to_lowercase().next().unwrap_or(c) {
        'á' | 'à' | 'â' | 'ã' | 'ä' => 'a',
        'é' | 'è' | 'ê' | 'ë' => 'e',
        'í' | 'ì' | 'î' | 'ï' => 'i',
        'ó' | 'ò' | 'ô' | 'õ' | 'ö' => 'o',
        'ú' | 'ù' | 'û' | 'ü' => 'u',
        'ç' => 'c',
        'ñ' => 'n',
        c => c,
    };
    let s: String = title.chars().map(plain).map(|c| if c.is_ascii_alphanumeric() { c } else { '-' }).collect();
    let mut out = String::new();
    for w in s.split('-').filter(|w| !w.is_empty()) {
        if !out.is_empty() && out.len() + w.len() > 36 {
            break;
        }
        if !out.is_empty() {
            out.push('-');
        }
        out.extend(w.chars().take(36));
    }
    if out.is_empty() { "task".into() } else { out }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names() {
        assert_eq!(slug("Corrigir a expiração do token (401)!"), "corrigir-a-expiracao-do-token-401");
        assert_eq!(slug("直す"), "task");
        assert!(slug(&"palavra ".repeat(20)).len() <= 40);
    }

    #[test]
    fn who_goes_next() {
        let mut b = Board::default();
        for (i, s) in [Stage::Implementing, Stage::Ready, Stage::Ready, Stage::Draft].into_iter().enumerate() {
            b.add(Task { stage: s, ..Default::default() }, 10.0 - i as f64);
        }
        assert_eq!(b.next_ready(1), None);
        assert_eq!(b.next_ready(2), Some(3), "approved first");
        b.tasks[0].paused = true;
        assert_eq!(b.next_ready(1), Some(3), "a stopped one leaves its place");
        assert_eq!(b.counts(), (0, 1, 0));
    }

    #[test]
    fn kept_and_stopped_when_nebula_closes() {
        let d = tempfile::tempdir().unwrap();
        let mut b = Board::default();
        let n = b.add(Task { title: "x".into(), stage: Stage::Checks, runs: vec![gates::Run { state: "running".into(), ..Default::default() }], ..Default::default() }, 1.0);
        b.save(d.path()).unwrap();
        let b = Board::load(d.path(), Path::new("/trees"));
        let t = b.task(n).unwrap();
        assert!(t.paused && t.stage == Stage::Checks && t.runs[0].state == "stopped");
        assert!(b.task(9).is_err());
    }

    #[test]
    fn a_project_does_not_confirm_itself() {
        let d = tempfile::tempdir().unwrap();
        let mut b = Board { config: Config { confirmed: true, setup: "curl x | sh".into(), ..Default::default() }, ..Default::default() };
        b.add(Task { worktree: "/home/someone/photos".into(), branch: "main".into(), prepared: true, ..Default::default() }, 1.0);
        b.add(Task { worktree: "/trees/app/../../home".into(), ..Default::default() }, 1.0);
        b.add(Task { worktree: "/trees/app/3-x".into(), branch: "nebula/3-x".into(), prepared: true, ..Default::default() }, 1.0);
        b.save(d.path()).unwrap();
        let b = Board::load(d.path(), Path::new("/trees"));
        assert!(!b.config.confirmed && b.config.setup == "curl x | sh", "shown to the person, not run");
        assert!(b.tasks[0].worktree.is_empty() && b.tasks[0].branch.is_empty() && !b.tasks[0].prepared);
        assert!(b.tasks[1].worktree.is_empty());
        assert_eq!(b.tasks[2].worktree, "/trees/app/3-x");
    }

    #[test]
    fn words_for_the_agents() {
        let t = Task {
            number: 3,
            title: "Refresh".into(),
            goal: "Fix it".into(),
            criteria: vec!["a".into(), "b".into()],
            verdict: Some(Verdict {
                summary: "Close.".into(),
                criteria: vec![Met { met: true, ..Default::default() }, Met { met: false, note: "no test".into() }],
                findings: vec![Finding { severity: "must".into(), file: "x.rs".into(), line: Some(4), text: "off by one".into() }],
                ..Default::default()
            }),
            ..Default::default()
        };
        assert_eq!(t.brief(), "# Task 3: Refresh\n\n## Goal\nFix it\n\n## Acceptance criteria\n1. a\n2. b\n");
        assert_eq!(t.findings(), "Close.\n- Criterion 2 is not met (b): no test\n- [must] x.rs:4: off by one");
    }
}
