//! A workspace on another machine, over SSH: nebula-core runs there (with opencode, the agents, the Case and the
//! workspace's files) and this window is its UI. Two `ssh` processes, both with the system's own client and keys:
//! - the first starts `nebula-core serve --lifeline` on the host and holds its stdin, so nebula-core (and opencode)
//!   end when the connection does, and reports the port and token nebula-core listens on (127.0.0.1 on the host);
//! - the second forwards a local port to it (`ssh -N -L`).
//!
//! The UI then talks to that nebula-core over the tunnel, the WebSocket `nebula-core serve` always serves.

use parking_lot::Mutex;
use serde_json::{json, Value};
use std::process::Stdio;
use std::sync::Arc;
use std::time::{Duration, Instant};
use tauri::{AppHandle, Emitter};
use tokio::io::{AsyncBufReadExt, AsyncReadExt, BufReader};
use tokio::process::{Child, ChildStdin, Command};

/// nebula-core on the host: from its PATH, else ~/.local/bin, where `just app-remote-install` puts it. Fixed text: what
/// changes (the host) is an ssh argument, never part of the remote command line.
const REMOTE: &str = "sh -c 'if command -v nebula-core >/dev/null 2>&1; then exec nebula-core serve --port 0 --lifeline; \
                      else exec ~/.local/bin/nebula-core serve --port 0 --lifeline; fi'";

pub struct Connection {
    host: String,
    core: Child,
    /// the lifeline: dropped, nebula-core on the host reads the end of its input and ends
    stdin: Option<ChildStdin>,
    tunnel: Child,
    generation: u64,
}

#[derive(Default)]
pub struct Remote {
    now: Mutex<Option<Connection>>,
    generation: std::sync::atomic::AtomicU64,
}

/// `ssh [options] -- host`: options before the host, since what follows it is the remote command
fn ssh(host: &str, options: &[&str]) -> Command {
    let mut c = Command::new("ssh");
    c.args(["-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=15", "-o", "ServerAliveCountMax=3"]);
    c.args(options);
    // a host that starts with "-" would be read as an option
    c.arg("--").arg(host);
    #[cfg(windows)]
    {
        // ssh.exe is a console program: without this, every connection opens a console window
        c.creation_flags(0x0800_0000);
    }
    c.kill_on_drop(true);
    nebula_core::childguard::prepare(&mut c);
    c
}

/// a host as the user names it in ~/.ssh/config, or user@host[:port is not supported, use the config]
fn valid_host(host: &str) -> Result<(), String> {
    if host.is_empty() || host.starts_with('-') || host.chars().any(|c| c.is_whitespace() || c.is_control() || "'\"`$;&|<>\\".contains(c)) {
        return Err(format!("“{host}” is not a host name: use a name from your SSH config, or user@host"));
    }
    Ok(())
}

fn free_port() -> Result<u16, String> {
    std::net::TcpListener::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map(|a| a.port()).map_err(|e| e.to_string())
}

/// what ssh or nebula-core said on stderr, in a line the examiner can act on
fn explain(stderr: &str, host: &str) -> String {
    let last: Vec<&str> = stderr.lines().map(str::trim).filter(|l| !l.is_empty() && !l.starts_with("debug")).collect();
    let tail = last.iter().rev().take(3).rev().cloned().collect::<Vec<_>>().join(" · ");
    if stderr.contains("Permission denied") {
        format!("{host} refused the SSH key: nebula connects without a password, with the keys your SSH config names ({tail})")
    } else if stderr.contains("Could not resolve hostname") || stderr.contains("Connection refused") || stderr.contains("timed out") {
        format!("cannot reach {host} over SSH ({tail})")
    } else if stderr.contains("nebula-core: not found") || stderr.contains("No such file") || stderr.contains("command not found") {
        format!("nebula-core is not installed on {host}: put it on its PATH or in ~/.local/bin ({tail})")
    } else if tail.is_empty() {
        format!("the connection to {host} closed")
    } else {
        tail
    }
}

impl Remote {
    pub async fn connect(self: &Arc<Self>, app: &AppHandle, host: String) -> Result<Value, String> {
        let host = host.trim().to_string();
        valid_host(&host)?;
        self.disconnect().await;
        let generation = self.generation.fetch_add(1, std::sync::atomic::Ordering::SeqCst) + 1;

        // 1. nebula-core on the host, which says where it listens
        let mut core = ssh(&host, &["-T"])
            .arg(REMOTE)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("cannot run ssh: {e}. Install the OpenSSH client"))?;
        nebula_core::childguard::adopt(&core);
        let stdin = core.stdin.take();
        let stderr_text = Arc::new(Mutex::new(String::new()));
        if let Some(mut err) = core.stderr.take() {
            let keep = stderr_text.clone();
            tokio::spawn(async move {
                let mut buf = [0u8; 2048];
                while let Ok(n) = err.read(&mut buf).await {
                    if n == 0 {
                        break;
                    }
                    let mut k = keep.lock();
                    if k.len() < 16_000 {
                        k.push_str(&String::from_utf8_lossy(&buf[..n]));
                    }
                }
            });
        }
        let mut lines = BufReader::new(core.stdout.take().ok_or("no output from ssh")?).lines();
        let listening = tokio::time::timeout(Duration::from_secs(40), async {
            while let Ok(Some(line)) = lines.next_line().await {
                if let Some(rest) = line.split("listening on http://127.0.0.1:").nth(1) {
                    let (port, token) = rest.split_once("/?token=")?;
                    return Some((port.parse::<u16>().ok()?, token.trim().to_string()));
                }
            }
            None
        })
        .await;
        let (rport, token) = match listening {
            Ok(Some(found)) => found,
            other => {
                let _ = core.kill().await;
                tokio::time::sleep(Duration::from_millis(100)).await;
                let why = explain(&stderr_text.lock(), &host);
                return Err(if other.is_err() { format!("{host} did not start nebula-core within 40 seconds. {why}") } else { why });
            }
        };
        // keep reading what nebula-core prints, so it never blocks on a full pipe
        tokio::spawn(async move { while let Ok(Some(_)) = lines.next_line().await {} });

        // 2. the tunnel to it
        let lport = free_port()?;
        let forward = format!("127.0.0.1:{lport}:127.0.0.1:{rport}");
        let mut tunnel = ssh(&host, &["-N", "-o", "ExitOnForwardFailure=yes", "-L", &forward])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("cannot run ssh: {e}"))?;
        nebula_core::childguard::adopt(&tunnel);
        let start = Instant::now();
        loop {
            if tokio::net::TcpStream::connect(("127.0.0.1", lport)).await.is_ok() {
                break;
            }
            if let Ok(Some(_)) = tunnel.try_wait() {
                let mut err = String::new();
                if let Some(mut e) = tunnel.stderr.take() {
                    let _ = e.read_to_string(&mut err).await;
                }
                let _ = core.kill().await;
                return Err(format!("the SSH tunnel to {host} closed: {}", explain(&err, &host)));
            }
            if start.elapsed() > Duration::from_secs(20) {
                let _ = core.kill().await;
                let _ = tunnel.kill().await;
                return Err(format!("the SSH tunnel to {host} did not open within 20 seconds"));
            }
            tokio::time::sleep(Duration::from_millis(100)).await;
        }

        *self.now.lock() = Some(Connection { host: host.clone(), core, stdin, tunnel, generation });
        self.watch(app.clone(), generation, stderr_text);
        Ok(json!({ "host": host, "ws": format!("ws://127.0.0.1:{lport}/ui?token={token}") }))
    }

    /// tells the UI when either ssh ends without being asked to
    fn watch(self: &Arc<Self>, app: AppHandle, generation: u64, stderr: Arc<Mutex<String>>) {
        let remote = self.clone();
        tauri::async_runtime::spawn(async move {
            loop {
                tokio::time::sleep(Duration::from_millis(500)).await;
                let mut now = remote.now.lock();
                let Some(c) = now.as_mut().filter(|c| c.generation == generation) else { return };
                let core_ended = matches!(c.core.try_wait(), Ok(Some(_)));
                let tunnel_ended = matches!(c.tunnel.try_wait(), Ok(Some(_)));
                if core_ended || tunnel_ended {
                    let host = c.host.clone();
                    let taken = now.take();
                    drop(now);
                    drop(taken);
                    let _ = app.emit("remote", json!({ "state": "closed", "host": host, "error": explain(&stderr.lock(), &host) }));
                    return;
                }
            }
        });
    }

    pub async fn disconnect(&self) {
        let taken = self.now.lock().take();
        if let Some(mut c) = taken {
            // the end of its input ends nebula-core on the host, which closes opencode there
            drop(c.stdin.take());
            let _ = tokio::time::timeout(Duration::from_secs(5), c.core.wait()).await;
            let _ = c.core.kill().await;
            let _ = c.tunnel.kill().await;
        }
    }

    pub fn host(&self) -> Option<String> {
        self.now.lock().as_ref().map(|c| c.host.clone())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hosts() {
        assert!(valid_host("vostro").is_ok());
        assert!(valid_host("kokoro@192.168.0.188").is_ok());
        assert!(valid_host("-oProxyCommand=x").is_err());
        assert!(valid_host("a b").is_err());
        assert!(valid_host("x;rm").is_err());
        assert!(valid_host("").is_err());
    }

    #[test]
    fn options_come_before_the_host() {
        let c = ssh("vostro", &["-T"]);
        let args: Vec<String> = c.as_std().get_args().map(|a| a.to_string_lossy().into_owned()).collect();
        let host = args.iter().position(|a| a == "vostro").unwrap();
        assert_eq!(args[host - 1], "--");
        assert!(args.iter().position(|a| a == "-T").unwrap() < host);
    }

    #[test]
    fn errors() {
        assert!(explain("kokoro@vostro: Permission denied (publickey).", "vostro").contains("refused the SSH key"));
        assert!(explain("sh: 1: /home/k/.local/bin/nebula-core: not found", "vostro").contains("not installed on vostro"));
        assert!(explain("ssh: Could not resolve hostname nope: Name or service not known", "nope").contains("cannot reach nope"));
    }
}
