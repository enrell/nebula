//! `nebula-core`: the harness without the window. `nebula-core serve --ui DIR` serves a built UI and its WebSocket for
//! a browser (development and end-to-end tests); `--workspace DIR` opens a workspace at once.

use nebula_core::state::Settings;
use nebula_core::{web, Hub};
use std::path::PathBuf;

#[tokio::main]
async fn main() -> anyhow::Result<()> {
    tracing_subscriber::fmt().with_env_filter(tracing_subscriber::EnvFilter::try_from_env("NEBULA_LOG").unwrap_or_else(|_| "nebula_core=info".into())).with_writer(std::io::stderr).init();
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
            if args.iter().any(|a| a == "--no-summaries") {
                settings.summaries = false;
            }
            let hub = Hub::new(settings);
            let served = web::serve(hub.clone(), port, true, ui).await?;
            // the line a script waits for
            println!("nebula-core listening on http://127.0.0.1:{}/?token={}", served.port, served.token);
            if let Some(ws) = flag("--workspace") {
                if let Err(e) = hub.open(std::path::Path::new(&ws)).await {
                    eprintln!("cannot open {ws}: {e:#}");
                }
            }
            tokio::signal::ctrl_c().await?;
            hub.close().await;
            Ok(())
        }
        _ => {
            eprintln!("usage: nebula-core serve [--port N] [--ui DIR] [--workspace DIR] [--opencode CMD | --attach URL] [--no-summaries]");
            std::process::exit(2);
        }
    }
}
