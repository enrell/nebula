//! Command-line tools nebula asks for facts (gh, glab): run with a time limit, no window on Windows, their output kept.

use anyhow::{bail, Context, Result};
use std::path::Path;
use std::time::Duration;

pub struct Output {
    pub ok: bool,
    pub stdout: String,
    pub stderr: String,
}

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
        Err(_) => bail!("{program} did not answer within {secs} seconds"),
    };
    Ok(Output { ok: out.status.success(), stdout: String::from_utf8_lossy(&out.stdout).into(), stderr: String::from_utf8_lossy(&out.stderr).into() })
}
