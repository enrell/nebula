//! Terminals in the workspace, on the machine nebula-core runs on (over SSH, that machine): a pty per terminal, its
//! output sent to the UI as it comes, its input and size from the UI. They end with the workspace.

use anyhow::{anyhow, Context, Result};
use parking_lot::Mutex;
use portable_pty::{native_pty_system, Child, CommandBuilder, MasterPty, PtySize};
use std::collections::HashMap;
use std::io::{Read, Write};
use std::path::Path;
use std::sync::Arc;

struct Term {
    writer: Box<dyn Write + Send>,
    master: Box<dyn MasterPty + Send>,
    child: Box<dyn Child + Send + Sync>,
}

#[derive(Default)]
pub struct Terms {
    open: Mutex<HashMap<String, Term>>,
    next: std::sync::atomic::AtomicU64,
}

/// What a terminal says: some output, or that it ended (None)
pub type Sink = Arc<dyn Fn(&str, Option<&[u8]>) + Send + Sync>;

impl Terms {
    pub fn open(&self, cwd: &Path, cols: u16, rows: u16, sink: Sink) -> Result<String> {
        let pair = native_pty_system().openpty(PtySize { rows: rows.max(2), cols: cols.max(10), pixel_width: 0, pixel_height: 0 }).context("cannot open a terminal")?;
        let mut cmd = if cfg!(windows) {
            let mut c = CommandBuilder::new("powershell.exe");
            c.arg("-NoLogo");
            c
        } else {
            CommandBuilder::new_default_prog()
        };
        cmd.cwd(cwd);
        for (k, v) in crate::env::for_children() {
            cmd.env(k, v);
        }
        cmd.env("TERM", "xterm-256color");
        cmd.env("COLORTERM", "truecolor");
        let child = pair.slave.spawn_command(cmd).context("cannot start the shell")?;
        drop(pair.slave);
        let id = format!("t{}", self.next.fetch_add(1, std::sync::atomic::Ordering::SeqCst) + 1);
        let mut reader = pair.master.try_clone_reader()?;
        let writer = pair.master.take_writer()?;
        let rid = id.clone();
        std::thread::Builder::new().name(format!("term-{id}")).spawn(move || {
            let mut buf = [0u8; 32 * 1024];
            loop {
                match reader.read(&mut buf) {
                    Ok(0) | Err(_) => break,
                    Ok(n) => sink(&rid, Some(&buf[..n])),
                }
            }
            sink(&rid, None);
        })?;
        self.open.lock().insert(id.clone(), Term { writer, master: pair.master, child });
        Ok(id)
    }

    pub fn write(&self, id: &str, data: &[u8]) -> Result<()> {
        let mut g = self.open.lock();
        let t = g.get_mut(id).ok_or_else(|| anyhow!("no terminal {id}"))?;
        t.writer.write_all(data)?;
        t.writer.flush()?;
        Ok(())
    }

    pub fn resize(&self, id: &str, cols: u16, rows: u16) -> Result<()> {
        let g = self.open.lock();
        let t = g.get(id).ok_or_else(|| anyhow!("no terminal {id}"))?;
        t.master.resize(PtySize { rows: rows.max(2), cols: cols.max(10), pixel_width: 0, pixel_height: 0 })?;
        Ok(())
    }

    pub fn close(&self, id: &str) {
        if let Some(mut t) = self.open.lock().remove(id) {
            let _ = t.child.kill();
        }
    }

    pub fn close_all(&self) {
        let all: Vec<Term> = self.open.lock().drain().map(|(_, t)| t).collect();
        for mut t in all {
            let _ = t.child.kill();
        }
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use std::time::{Duration, Instant};

    #[test]
    fn a_shell_runs_and_ends() {
        let terms = Terms::default();
        let out = Arc::new(Mutex::new(Vec::<u8>::new()));
        let ended = Arc::new(Mutex::new(false));
        let (o, e) = (out.clone(), ended.clone());
        let dir = tempfile::tempdir().unwrap();
        let id = terms.open(dir.path(), 80, 24, Arc::new(move |_, d| match d {
            Some(b) => o.lock().extend_from_slice(b),
            None => *e.lock() = true,
        })).unwrap();
        terms.write(&id, b"echo nebula-$((40+2)); exit\n").unwrap();
        let start = Instant::now();
        while !*ended.lock() && start.elapsed() < Duration::from_secs(10) {
            std::thread::sleep(Duration::from_millis(50));
        }
        let text = String::from_utf8_lossy(&out.lock()).to_string();
        assert!(text.contains("nebula-42"), "{text}");
        assert!(*ended.lock(), "the terminal reported its end");
        terms.close(&id);
    }
}
