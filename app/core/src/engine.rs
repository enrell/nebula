//! The engines besides opencode: each runs a program the person installed and signed in to, through the way its maker
//! gives other apps to do so. opencode is a server of its own (crate::opencode); these are a bridge the harness calls
//! with the same methods and hears the same events from (crate::claude, crate::antigravity).

use anyhow::Result;
use parking_lot::Mutex;
use serde::Serialize;
use serde_json::Value;
use std::collections::HashSet;
use std::sync::Arc;
use tokio::sync::mpsc;

/// How an agent may work, in every engine and on the board: none that asks nothing is among them
pub const MODES: &[&str] = &["default", "acceptEdits", "plan", "auto"];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Engine {
    Claude,
    Antigravity,
}

/// An engine's own part of the settings
#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct EngineSettings {
    pub enabled: bool,
    pub command: String,
    pub agents: usize,
    pub mode: String,
}

/// Claude Code's own mode without questions, for an agent the person gives it to. The board's agents never have it, nor do
/// Antigravity's: its terms leave that to its own terminal.
pub const BYPASS: &str = "bypassPermissions";

impl Engine {
    pub const ALL: [Engine; 2] = [Engine::Claude, Engine::Antigravity];

    /// Its provider's name among the models, and how its events begin
    pub fn id(self) -> &'static str {
        match self {
            Engine::Claude => crate::claude::PROVIDER,
            Engine::Antigravity => crate::antigravity::PROVIDER,
        }
    }

    /// Whether its agents can work in this mode
    pub fn takes_mode(self, mode: &str) -> bool {
        MODES.contains(&mode) || (self == Engine::Claude && mode == BYPASS)
    }

    /// Its agents, as the window calls them
    pub fn label(self) -> &'static str {
        match self {
            Engine::Claude => "Claude",
            Engine::Antigravity => "Antigravity",
        }
    }

    /// The program that runs them
    pub fn program(self) -> &'static str {
        match self {
            Engine::Claude => "Claude Code",
            Engine::Antigravity => "Antigravity",
        }
    }

    fn prefix(self) -> &'static str {
        match self {
            Engine::Claude => "cc_",
            Engine::Antigravity => "ag_",
        }
    }

    /// The engine a session (an agent's, its side chat's, a subagent's) runs on; None for opencode's
    pub fn of(session: &str) -> Option<Engine> {
        Engine::ALL.into_iter().find(|e| session.starts_with(e.prefix()))
    }

    pub fn by_provider(provider: &str) -> Option<Engine> {
        Engine::ALL.into_iter().find(|e| e.id() == provider)
    }

    pub fn session_from(self, id: &str) -> String {
        format!("{}{id}", self.prefix())
    }

    pub fn new_session(self) -> String {
        use rand::RngCore;
        let mut b = [0u8; 16];
        rand::rng().fill_bytes(&mut b);
        b[6] = (b[6] & 0x0f) | 0x40;
        b[8] = (b[8] & 0x3f) | 0x80;
        let h: String = b.iter().map(|x| format!("{x:02x}")).collect();
        self.session_from(&format!("{}-{}-{}-{}-{}", &h[..8], &h[8..12], &h[12..16], &h[16..20], &h[20..]))
    }

    /// Whether its agents can be kept from writing files, which a reviewer, a planner and a side chat are. Antigravity
    /// writes them without asking, in every mode and outside its folder too.
    pub fn can_only_read(self) -> bool {
        self == Engine::Claude
    }

    pub fn start(self, settings: &EngineSettings, events: mpsc::UnboundedSender<Value>) -> Result<Bridge> {
        Ok(match self {
            Engine::Claude => Bridge::Claude(crate::claude::Bridge::start(settings, events)?),
            Engine::Antigravity => Bridge::Antigravity(crate::antigravity::Bridge::start(settings, events)?),
        })
    }
}

/// Whether a session runs on one of these engines, not on opencode
pub fn bridged(session: &str) -> bool {
    Engine::of(session).is_some()
}

/// The session as nebula numbered it, and the tool call that launched the subagent when it is one's
pub fn parts(session: &str) -> (&str, Option<&str>) {
    let s = Engine::of(session).and_then(|e| session.strip_prefix(e.prefix())).unwrap_or(session);
    match s.split_once('.') {
        Some((id, tool)) => (id, Some(tool)),
        None => (s, None),
    }
}

pub enum Bridge {
    Claude(crate::claude::Bridge),
    Antigravity(crate::antigravity::Bridge),
}

impl Bridge {
    pub fn alive(&self) -> bool {
        match self {
            Bridge::Claude(b) => b.alive(),
            // it starts its program again by itself
            Bridge::Antigravity(_) => true,
        }
    }

    /// the sessions it was told about
    pub fn opened(&self) -> &Mutex<HashSet<String>> {
        match self {
            Bridge::Claude(b) => &b.opened,
            Bridge::Antigravity(b) => &b.opened,
        }
    }

    pub async fn call(self: &Arc<Self>, method: &str, params: Value) -> Result<Value> {
        match &**self {
            Bridge::Claude(b) => b.call(method, params).await,
            Bridge::Antigravity(b) => b.call(method, params).await,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sessions() {
        let s = Engine::Claude.new_session();
        assert_eq!(Engine::of(&s), Some(Engine::Claude));
        assert!(bridged(&s) && !bridged("ses_1"));
        let (id, sub) = parts(&s);
        assert_eq!((id.len(), id.as_bytes()[14], sub), (36, b'4', None));
        assert_eq!(parts("cc_abc.toolu_1"), ("abc", Some("toolu_1")));
        assert_ne!(Engine::Claude.new_session(), s);
        let a = Engine::Antigravity.new_session();
        assert_eq!((Engine::of(&a), parts(&a).0.len()), (Some(Engine::Antigravity), 36));
        assert_eq!(Engine::by_provider("antigravity"), Some(Engine::Antigravity));
        assert_eq!(Engine::by_provider("anthropic"), None);
    }

    #[test]
    fn only_claude_can_ask_nothing() {
        assert!(!MODES.contains(&BYPASS));
        assert!(Engine::Claude.takes_mode(BYPASS) && Engine::Claude.takes_mode("plan"));
        assert!(!Engine::Antigravity.takes_mode(BYPASS) && !Engine::Claude.takes_mode("whatever"));
    }
}
