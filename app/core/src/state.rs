//! What nebula keeps about a workspace besides opencode's own sessions (`<workspace>/.nebula/app/state.json`): which
//! sessions are its agents and how the examiner named them, what each one said last,
//! the playbook it follows, and what the examiner already reviewed. And the app's settings, kept per user.

use crate::catalog::write_atomic;
use crate::antigravity::AntigravitySettings;
use crate::claude::ClaudeSettings;
use crate::engine::{Engine, EngineSettings};
use crate::opencode::{Launch, ModelRef};
use anyhow::Result;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

pub const MAX_AGENTS: usize = 8;
/// The kinds of work a workspace is for
pub const MODES: &[&str] = &["code", "investigation", "general", "games"];

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct Step {
    pub text: String,
    /// todo | now | done | blocked
    pub state: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub note: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct PlaybookRun {
    pub id: String,
    pub name: String,
    pub steps: Vec<Step>,
    pub started: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct Agent {
    pub session: String,
    pub letter: String,
    pub name: String,
    #[serde(default)]
    pub goal: String,
    /// index into the UI's palette, fixed for the agent's life
    #[serde(default)]
    pub color: usize,
    pub created: f64,
    /// skills sent with every message to this agent
    #[serde(default)]
    pub skills: Vec<String>,
    /// a Claude or Antigravity agent's model and mode (one of engine::MODES), which its program is told at each start; opencode keeps
    /// its agents' models itself
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub model: Option<ModelRef>,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub mode: String,
    /// how its last answer opens, and when it gave it
    #[serde(default)]
    pub summary: String,
    #[serde(default)]
    pub summary_at: f64,
    #[serde(default)]
    pub playbook: Option<PlaybookRun>,
    #[serde(default)]
    pub archived: bool,
    /// opened without a name: it is named after its first message
    #[serde(default)]
    pub auto_name: bool,
    /// its side chat: an opencode session for questions about it that leave it alone
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub side: Option<String>,
    /// the board's task it works on (0: none), as what (plan, implement, art, review), and in which worktree
    #[serde(default, skip_serializing_if = "none")]
    pub task: u32,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub role: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub dir: String,
    /// which of nebula's instructions it has (their hash): an opencode agent from before they changed is told again
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub told: String,
    /// a planner that wrote its card already: another title is another card
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub wrote: bool,
    /// the conversations another engine has of it: going back to before a message begins one. The last is the one it is
    /// in; none: the one its session is named after.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub trail: Vec<String>,
    /// it went back to before a message and none was sent since: what it was, to undo that
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rewound: Option<Rewound>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Rewound {
    pub goal: String,
    pub name: String,
    pub auto_name: bool,
    pub summary: String,
    pub told: String,
}

fn none(n: &u32) -> bool {
    *n == 0
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct WorkspaceState {
    #[serde(default)]
    pub agents: Vec<Agent>,
    /// what the workspace is for, one of MODES ("": an investigation, which all were before there were modes)
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub mode: String,
    /// session -> file -> hash of the patch the examiner marked reviewed
    #[serde(default)]
    pub reviewed: BTreeMap<String, BTreeMap<String, String>>,
    /// catalog entry ("kind/key") -> the revision the examiner last saw
    #[serde(default)]
    pub seen: BTreeMap<String, u64>,
}

impl WorkspaceState {
    pub fn mode(&self) -> &str {
        if MODES.contains(&self.mode.as_str()) { &self.mode } else { "investigation" }
    }

    pub fn path(dir: &Path) -> PathBuf {
        dir.join(".nebula/app/state.json")
    }

    pub fn load(dir: &Path) -> WorkspaceState {
        std::fs::read(Self::path(dir)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
    }

    pub fn save(&self, dir: &Path) -> Result<()> {
        write_atomic(&Self::path(dir), &serde_json::to_vec_pretty(self)?)
    }

    pub fn agent(&self, session: &str) -> Option<&Agent> {
        self.agents.iter().find(|a| a.session == session)
    }

    pub fn agent_mut(&mut self, session: &str) -> Option<&mut Agent> {
        self.agents.iter_mut().find(|a| a.session == session)
    }

    /// The first letter no open agent uses, A to Z
    /// A letter no agent of this workspace ever had, archived ones included: the Case and the requests name their author
    /// by letter, so a new agent never inherits an old one's records. After Z, the letter of the oldest archived agent.
    pub fn next_letter(&self) -> String {
        ('A'..='Z')
            .map(|c| c.to_string())
            .find(|l| !self.agents.iter().any(|a| &a.letter == l))
            .or_else(|| self.agents.iter().filter(|a| a.archived).min_by(|a, b| a.created.total_cmp(&b.created)).map(|a| a.letter.clone()))
            .unwrap_or_else(|| "Z".into())
    }

    /// The palette slot used least by open agents, so two agents side by side never share a color
    pub fn next_color(&self, palette: usize) -> usize {
        (0..palette).min_by_key(|i| self.agents.iter().filter(|a| !a.archived && a.color == *i).count()).unwrap_or(0)
    }

    pub fn open_agents(&self) -> usize {
        self.agents.iter().filter(|a| !a.archived && a.task == 0).count()
    }
}

/// What a mode's new agents start with ("": what every mode's do)
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct ModeDefaults {
    pub model: String,
    pub variant: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct Settings {
    #[serde(default)]
    pub opencode: Launch,
    #[serde(default)]
    pub claude: ClaudeSettings,
    #[serde(default)]
    pub antigravity: AntigravitySettings,
    #[serde(default)]
    pub recent: Vec<String>,
    /// dark | light | system
    #[serde(default = "dark")]
    pub theme: String,
    /// the model a new agent starts with ("" = opencode's default)
    #[serde(default)]
    pub default_model: String,
    /// the effort a new agent starts with, one of its model's variants ("" = the model's default)
    #[serde(default)]
    pub default_variant: String,
    /// the modes' own, when they differ
    #[serde(default)]
    pub modes: BTreeMap<String, ModeDefaults>,
    /// the mode of each recent folder
    #[serde(default)]
    pub folder_modes: BTreeMap<String, String>,
    /// models listed first, as provider/model
    #[serde(default)]
    pub favorites: Vec<String>,
    /// MCP servers every engine gets
    #[serde(default)]
    pub connectors: Vec<crate::harness::Connector>,
    #[serde(default)]
    pub board: crate::board::BoardSettings,
    /// how the window looks (colors, fonts, sizes, density, diffs): the UI's to read and write
    #[serde(default, skip_serializing_if = "serde_json::Value::is_null")]
    pub appearance: serde_json::Value,
}

fn dark() -> String {
    "dark".into()
}

impl Settings {
    /// An engine's part of them
    pub fn engine(&self, e: Engine) -> EngineSettings {
        match e {
            Engine::Claude => EngineSettings { enabled: self.claude.enabled, command: self.claude.command.clone(), agents: self.claude.agents, mode: self.claude.mode.clone() },
            Engine::Antigravity => EngineSettings { enabled: self.antigravity.enabled, command: self.antigravity.command.clone(), agents: self.antigravity.agents, mode: self.antigravity.mode.clone() },
        }
    }
}

impl Default for Settings {
    fn default() -> Self {
        Settings { opencode: Launch::default(), claude: ClaudeSettings::default(), antigravity: AntigravitySettings::default(), recent: vec![], theme: dark(), default_model: String::new(), default_variant: String::new(), modes: BTreeMap::new(), folder_modes: BTreeMap::new(), favorites: vec![], connectors: vec![], board: Default::default(), appearance: serde_json::Value::Null }
    }
}

/// nebula's folder of settings: $NEBULA_CONFIG_DIR, else %APPDATA%\nebula on Windows, else $XDG_CONFIG_HOME/nebula or
/// ~/.config/nebula
pub fn config_dir() -> PathBuf {
    if let Some(d) = std::env::var_os("NEBULA_CONFIG_DIR").filter(|d| !d.is_empty()) {
        return PathBuf::from(d);
    }
    if cfg!(windows) {
        if let Some(a) = std::env::var_os("APPDATA") {
            return PathBuf::from(a).join("nebula");
        }
    }
    if let Some(x) = std::env::var_os("XDG_CONFIG_HOME").filter(|d| !d.is_empty()) {
        return PathBuf::from(x).join("nebula");
    }
    let home = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from).unwrap_or_default();
    home.join(".config/nebula")
}

impl Settings {
    pub fn path() -> PathBuf {
        config_dir().join("app.json")
    }

    pub fn load() -> Settings {
        let mut s: Settings = std::fs::read(Self::path()).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
        s.plain_folders(|d| dunce::simplified(Path::new(d)).to_string_lossy().into());
        s
    }

    /// Folders kept by nebula up to 0.7.0 on Windows are written as `\\?\C:\…`: the same ones, as people write them
    fn plain_folders(&mut self, plain: impl Fn(&str) -> String) {
        let mut seen = std::collections::HashSet::new();
        self.recent = std::mem::take(&mut self.recent).iter().map(|d| plain(d)).filter(|d| seen.insert(d.clone())).collect();
        self.folder_modes = std::mem::take(&mut self.folder_modes).into_iter().map(|(d, m)| (plain(&d), m)).collect();
    }

    pub fn save(&self) -> Result<()> {
        write_atomic(&Self::path(), &serde_json::to_vec_pretty(self)?)
    }

    pub fn remember(&mut self, dir: &Path, mode: &str) {
        let d = dir.to_string_lossy().to_string();
        self.folder_modes.insert(d.clone(), mode.to_string());
        self.recent.retain(|x| x != &d);
        self.recent.insert(0, d);
        self.recent.truncate(24);
        self.folder_modes.retain(|d, _| self.recent.contains(d));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn agent(letter: &str, color: usize, archived: bool) -> Agent {
        Agent { session: format!("ses_{letter}"), letter: letter.into(), name: letter.into(), color, archived, ..Default::default() }
    }

    #[test]
    fn letters_and_colors() {
        let mut s = WorkspaceState::default();
        assert_eq!(s.next_letter(), "A");
        s.agents.push(agent("A", 0, false));
        s.agents.push(agent("B", 1, false));
        assert_eq!(s.next_letter(), "C");
        assert_eq!(s.next_color(6), 2);
        s.agents[0].archived = true;
        assert_eq!(s.next_letter(), "C", "an archived agent's letter is not given again");
        assert_eq!(s.next_color(6), 0);
        assert_eq!(s.open_agents(), 1);
    }

    #[test]
    fn state_and_settings_round_trip() {
        let dir = tempfile::tempdir().unwrap();
        let mut s = WorkspaceState::default();
        s.agents.push(agent("A", 3, false));
        s.reviewed.entry("ses_A".into()).or_default().insert("a.rs".into(), "h".into());
        s.save(dir.path()).unwrap();
        let back = WorkspaceState::load(dir.path());
        assert_eq!(back.agents, s.agents);
        assert_eq!(back.reviewed["ses_A"]["a.rs"], "h");

        let mut st: Settings = serde_json::from_str("{}").unwrap();
        assert_eq!(st.opencode, Launch::default());
        for i in 0..30 {
            st.remember(Path::new(&format!("/w{i}")), "code");
        }
        st.remember(Path::new("/w3"), "investigation");
        assert_eq!(st.recent.len(), 24);
        assert_eq!(st.recent[0], "/w3");
        assert_eq!(st.folder_modes["/w3"], "investigation");
        assert_eq!(st.folder_modes.len(), 24, "a folder out of the list keeps its mode in itself");

        let mut st = Settings { recent: [r"\\?\C:\a", r"C:\b", r"C:\a"].map(String::from).to_vec(), ..Default::default() };
        st.folder_modes.insert(r"\\?\C:\a".into(), "code".into());
        st.plain_folders(|d| d.trim_start_matches(r"\\?\").into());
        assert_eq!((st.recent, st.folder_modes[r"C:\a"].as_str()), (vec![r"C:\a".to_string(), r"C:\b".into()], "code"));
    }
}
