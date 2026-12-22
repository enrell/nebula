//! Command-line tools nebula asks for facts (gh, glab): run with a time limit, no window on Windows, their output kept.

use anyhow::{Context, Result};
use std::path::Path;
use std::time::Duration;

pub struct Output {
    pub ok: bool,
    pub stdout: String,
    pub stderr: String,
}

/// It runs, and took longer than it was given
#[derive(Debug)]
pub struct Late(String);
impl std::fmt::Display for Late {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}
impl std::error::Error for Late {}

/// Runs `program args` in `dir` for at most `secs` seconds
pub async fn run(program: &str, args: &[&str], dir: Option<&Path>, secs: u64) -> Result<Output> {
    let mut c = tokio::process::Command::new(program);
    c.args(args).stdin(std::process::Stdio::null()).kill_on_drop(true);
    if let Some(d) = dir {
        c.current_dir(d);
    }
    // a console program started from the desktop app would open a console window
    #[cfg(windows)]
    c.creation_flags(0x0800_0000);
    let out = match tokio::time::timeout(Duration::from_secs(secs), c.output()).await {
        Ok(r) => r.with_context(|| format!("{program} is not installed or cannot run"))?,
        Err(_) => return Err(Late(format!("{program} did not answer within {secs} seconds")).into()),
    };
    Ok(Output { ok: out.status.success(), stdout: String::from_utf8_lossy(&out.stdout).into(), stderr: String::from_utf8_lossy(&out.stderr).into() })
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;

    #[tokio::test]
    async fn slow_is_not_missing() {
        let slow = run("sleep", &["5"], None, 1).await.err().unwrap();
        assert!(slow.is::<Late>(), "{slow}");
        let missing = run("nebula-no-such-program", &[], None, 1).await.err().unwrap();
        assert!(!missing.is::<Late>(), "{missing}");
    }
}
