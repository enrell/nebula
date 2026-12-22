//! `nebula-core`: the harness without the window. `nebula-core serve --ui DIR` serves a built UI and its WebSocket for
//! a browser (development and end-to-end tests); `--workspace DIR` opens a workspace at once. The desktop app runs
//! `nebula-core serve --lifeline` on another machine over SSH and reaches it through a tunnel.

use nebula_core::state::Settings;
use nebula_core::{web, Hub};
use std::path::PathBuf;

#[tokio::main]
async fn main() -> anyhow::Result<()> {
    tracing_subscriber::fmt().with_env_filter(tracing_subscriber::EnvFilter::try_from_env("NEBULA_LOG").unwrap_or_else(|_| "nebula_core=info".into())).with_ansi(std::io::IsTerminal::is_terminal(&std::io::stderr())).with_writer(std::io::stderr).init();
    let args: Vec<String> = std::env::args().skip(1).collect();
    let flag = |name: &str| args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned();
    match args.first().map(String::as_str) {
        Some("serve") => {
            let port: u16 = flag("--port").and_then(|p| p.parse().ok()).unwrap_or(0);
            let ui = flag("--ui").map(PathBuf::from);
            let mut settings = Settings::load();
            if let Some(cmd) = flag("--opencode") {
                settings.opencode = nebula_core::opencode::Launch::Spawn { command: cmd.split_whitespace().map(str::to_string).collect(), env: vec![] };
            }
            if let Some(url) = flag("--attach") {
                settings.opencode = nebula_core::opencode::Launch::Attach { url, password: std::env::var("NEBULA_OPENCODE_PASSWORD").unwrap_or_default() };
            }
            if let Some(cmd) = flag("--claude") {
                settings.claude.command = cmd;
            }
            if args.iter().any(|a| a == "--no-claude") {
                settings.claude.enabled = false;
            }
            if let Some(cmd) = flag("--antigravity") {
                settings.antigravity.command = cmd;
            }
            if args.iter().any(|a| a == "--no-antigravity") {
                settings.antigravity.enabled = false;
            }
            let hub = Hub::new(settings);
            {
                let h = hub.clone();
                tokio::spawn(async move { h.automation_loop().await });
                let h = hub.clone();
                tokio::spawn(async move { h.restart_loop().await });
                let h = hub.clone();
                tokio::spawn(async move { h.background_loop().await });
            }
            let served = web::serve(hub.clone(), port, true, ui).await?;
            // the line a script waits for
            println!("nebula-core listening on http://127.0.0.1:{}/?token={}", served.port, served.token);
            if let Some(ws) = flag("--workspace") {
                if let Err(e) = hub.open(std::path::Path::new(&ws)).await {
                    eprintln!("cannot open {ws}: {e:#}");
                }
            }
            // --lifeline: whoever started nebula-core (the desktop app, over SSH) holds its stdin; when that closes, the
            // connection is gone and nebula-core ends, closing the opencode server it started
            let lifeline = args.iter().any(|a| a == "--lifeline");
            let stdin_closed = async {
                if !lifeline {
                    return std::future::pending::<()>().await;
                }
                let mut buf = [0u8; 256];
                let mut stdin = tokio::io::stdin();
                while let Ok(n) = tokio::io::AsyncReadExt::read(&mut stdin, &mut buf).await {
                    if n == 0 {
                        break;
                    }
                }
            };
            tokio::select! {
                _ = tokio::signal::ctrl_c() => {}
                _ = terminated() => {}
                _ = stdin_closed => tracing::info!("the connection that started nebula-core closed"),
            }
            hub.close().await;
            Ok(())
        }
        Some("--version") | Some("version") => {
            println!("nebula-core {}", env!("CARGO_PKG_VERSION"));
            Ok(())
        }
        _ => {
            eprintln!("usage: nebula-core serve [--port N] [--ui DIR] [--workspace DIR] [--opencode CMD | --attach URL] [--claude PROGRAM | --no-claude] [--antigravity PROGRAM | --no-antigravity] [--lifeline]");
            std::process::exit(2);
        }
    }
}

/// SIGTERM or SIGHUP (a closed terminal, a stopped service), where there are such signals
async fn terminated() {
    #[cfg(unix)]
    {
        use tokio::signal::unix::{signal, SignalKind};
        let (Ok(mut term), Ok(mut hup)) = (signal(SignalKind::terminate()), signal(SignalKind::hangup())) else {
            return std::future::pending().await;
        };
        tokio::select! {
            _ = term.recv() => {}
            _ = hup.recv() => {}
        }
    }
    #[cfg(not(unix))]
    std::future::pending::<()>().await
}
