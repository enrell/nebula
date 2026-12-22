//! The four kinds of work a workspace is for: each has its own instructions for the agents, its own tools of nebula's,
//! its connectors and its default model. A folder keeps the mode it was opened in until the person changes it.

use super::*;
use crate::state::MODES;

/// Every mode's agents may need a key, and none asks for it in the conversation
const KEYS: &str = " When you need an API key, a token or another secret, ask with nebula_env_request: never ask the user to write one in the conversation, and never print one.";

const INVESTIGATION: &str = "You are one of the agents of nebula, the examiner's workspace; several agents may work in it at once, each on its own goal. Keep the examiner informed without being asked: call nebula_live when you start an attempt (state trying) and when it ends (ok, failed or blocked), one short concrete line each. Record what stays true for the case with nebula_catalog_put: credentials and cookies the tests use, tokens, protections, cryptography, routes in the app's order, requests worth keeping, hypotheses and their state, measurements. Before you start on something, read nebula_catalog and nebula_agents so you do not repeat another agent's work.";

const CODE: &str = "You are one of the coding agents of nebula, the user's workspace; several agents may work in this project at once, each on its own task. Read the project's own instructions (AGENTS.md, CLAUDE.md, CONTRIBUTING.md) before you change anything, and follow its conventions. Keep the user informed without being asked: call nebula_live when you start a step (state trying) and when it ends (ok, failed or blocked), one short concrete line each. Read nebula_agents before you start, so you do not edit what another agent is editing. Before you say something works, run the project's own checks (build, lint, types, tests) and say which ones you ran and how they ended. Do not commit, push, merge or open a pull request unless the user asks.";

const GENERAL: &str = "You are an assistant in nebula, the user's workspace: they study, research, write and make things here, not only code. Answer in their language, and match the length of the answer to the question. When you look something up, name your sources with their links and say what you could not confirm. The folder you are in is a place for what you make, shared with other conversations: put the files of this one in a subfolder named after its subject, and tell the user their paths. An image, a video, a sound or a 3D model you save there shows in the conversation. Ask before anything that costs money.";

const GAMES: &str = "You are one of the agents making a game in nebula, the user's workspace; several agents may work in it at once, each on its own part. Read the project's own instructions and its design notes before you change anything. Keep the user informed without being asked: call nebula_live when you start a step (state trying) and when it ends (ok, failed or blocked), one short concrete line each. Keep the game running at every step: run it, look at what it draws and at its errors, before you say something works. Keep art, sound and scenes consistent with what is there. Ask before generating anything that costs money, and do not commit or push unless the user asks.";

pub fn instructions(mode: &str) -> String {
    let own = match mode {
        "code" => CODE,
        "general" => GENERAL,
        "games" => GAMES,
        _ => INVESTIGATION,
    };
    format!("{own}{KEYS}")
}

/// How many agents may be open at once: conversations are cheaper to leave open than agents that work side by side
pub fn max_agents(mode: &str) -> usize {
    if mode == "general" {
        24
    } else {
        crate::state::MAX_AGENTS
    }
}

/// What nebula keeps on this machine besides its settings: that folder, and the worktrees of the boards' tasks
pub fn data_dir() -> PathBuf {
    if std::env::var_os("NEBULA_CONFIG_DIR").is_some_and(|d| !d.is_empty()) {
        return crate::state::config_dir();
    }
    let var = |k: &str| std::env::var_os(k).filter(|v| !v.is_empty()).map(PathBuf::from);
    if cfg!(windows) {
        if let Some(d) = var("LOCALAPPDATA") {
            return d.join("nebula");
        }
    }
    var("XDG_DATA_HOME").unwrap_or_else(|| var("HOME").or_else(|| var("USERPROFILE")).unwrap_or_default().join(".local/share")).join("nebula")
}

/// Where conversations that are about no folder keep what they make
pub fn general_dir() -> PathBuf {
    data_dir().join("general")
}

impl Project {
    pub fn mode(&self) -> String {
        self.0.mode.lock().clone()
    }

    /// The mode a folder opens in: its own; when it never had one, the one it is opened from or was last open in, unless
    /// a case is kept there
    pub(super) fn settle_mode(&self, state: &mut WorkspaceState, case: bool, from: &str) {
        if state.mode.is_empty() && !case {
            let last = self.0.sh.settings.lock().folder_modes.get(&*self.0.dir.to_string_lossy()).cloned().unwrap_or_default();
            state.mode = if MODES.contains(&from) { from.to_string() } else { last };
        }
        *self.0.mode.lock() = state.mode().to_string();
    }

    /// nebula's tools for this workspace's agents: which ones depends on the mode, which the address says
    pub(super) fn mcp_url(&self) -> String {
        let url = self.0.sh.mcp_url.lock().clone();
        if url.is_empty() { url } else { format!("{url}?mode={}", self.mode()) }
    }

    /// The folder is for something else from now on: its agents are told, and get that mode's tools and connectors
    pub(super) async fn set_mode(&self, mode: &str) -> Result<()> {
        if !MODES.contains(&mode) {
            bail!("unknown mode {mode:?}");
        }
        if self.mode() == mode {
            return Ok(());
        }
        let sessions = self.with_ws(|ws| {
            ws.state.mode = mode.to_string();
            Self::save_state(ws);
            Ok(ws.state.agents.iter().filter(|a| !a.archived).map(|a| a.session.clone()).collect::<Vec<_>>())
        })?;
        *self.0.mode.lock() = mode.to_string();
        if let Ok(c) = self.client() {
            let config = json!({"config": {"type": "remote", "url": self.mcp_url(), "timeout": {"execution": MCP_TIMEOUT}}});
            if let Err(e) = c.put(&format!("/api/experimental/mcp/nebula?{}", crate::opencode::at(&self.0.dir)), &config).await {
                self.toast("warn", format!("opencode keeps the tools of the mode before until it starts again: {e:#}"));
            }
        }
        for s in sessions {
            let _ = self.instruct(&s, "nebula", &instructions(mode), "nebula").await;
        }
        self.sync_connectors().await;
        self.sync_claude_connectors().await;
        Ok(())
    }

    /// The model and effort a new agent of this mode starts with: the mode's own, else the general ones
    pub(super) fn default_model(&self) -> (String, String) {
        let s = self.0.sh.settings.lock();
        match s.modes.get(&*self.0.mode.lock()).filter(|d| !d.model.is_empty()) {
            Some(d) => (d.model.clone(), d.variant.clone()),
            None => (s.default_model.clone(), s.default_variant.clone()),
        }
    }
}
