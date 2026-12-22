//! nebula's desktop app: the window (the UI in dist/, through Tauri) around nebula-core's harness. The UI calls the
//! core through one command and receives its events as "core" events; the agents reach the core through its MCP server
//! on 127.0.0.1. `nebula mcp`, `nebula fx ...` and the other forensic subcommands run nebula-fx, beside this program.

use nebula_core::state::Settings;
use nebula_core::{web, Hub};
use serde_json::Value;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use tauri::{Emitter, Manager};

mod remote;

struct Core {
    hub: Hub,
}

/// A workspace on another machine over SSH: starts nebula-core there and a tunnel to it; the UI then talks to it
#[tauri::command]
async fn remote_connect(app: tauri::AppHandle, remote: tauri::State<'_, Arc<remote::Remote>>, host: String) -> Result<Value, String> {
    remote.inner().connect(&app, host).await
}

#[tauri::command]
async fn remote_disconnect(remote: tauri::State<'_, Arc<remote::Remote>>) -> Result<(), String> {
    remote.disconnect().await;
    Ok(())
}

#[tauri::command]
fn remote_host(remote: tauri::State<'_, Arc<remote::Remote>>) -> Option<String> {
    remote.host()
}

#[tauri::command]
async fn call(core: tauri::State<'_, Core>, method: String, params: Value) -> Result<Value, String> {
    core.hub.call(&method, params).await.map_err(|e| format!("{e:#}"))
}

/// The subcommands nebula-fx answers (the forensic layer, its MCP server, opencode's start helper)
const FX: &[&str] = &["mcp", "fx", "opencode-start", "methods", "call"];

/// nebula-fx: beside this program, else on PATH
fn fx_program() -> PathBuf {
    let name = if cfg!(windows) { "nebula-fx.exe" } else { "nebula-fx" };
    std::env::current_exe().ok().and_then(|p| p.parent().map(|d| d.join(name))).filter(|p| p.is_file()).unwrap_or_else(|| PathBuf::from(name))
}

/// `nebula <forensic subcommand> ...` runs nebula-fx with the same arguments; its exit code is this program's
fn delegate() -> Option<i32> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let first = args.first()?;
    if !FX.contains(&first.as_str()) {
        return None;
    }
    // `nebula fx <method>` is `nebula-fx <method>`
    let rest = if first == "fx" { &args[1..] } else { &args[..] };
    match std::process::Command::new(fx_program()).args(rest).status() {
        Ok(s) => Some(s.code().unwrap_or(1)),
        Err(e) => {
            eprintln!("nebula: cannot run nebula-fx ({}): {e}", fx_program().display());
            Some(127)
        }
    }
}

pub fn run() {
    if let Some(code) = delegate() {
        std::process::exit(code);
    }
    tracing_subscriber::fmt()
        .with_env_filter(tracing_subscriber::EnvFilter::try_from_env("NEBULA_LOG").unwrap_or_else(|_| "nebula_core=info".into()))
        .with_writer(std::io::stderr)
        .init();
    // a folder given on the command line opens at once: `nebula ~/cases/lume`
    let open_dir = std::env::args().nth(1).map(PathBuf::from).filter(|p| p.is_dir());

    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .plugin(tauri_plugin_opener::init())
        .plugin(tauri_plugin_notification::init())
        .setup(move |app| {
            let hub = Hub::new(Settings::load());
            {
                let h = hub.clone();
                tauri::async_runtime::spawn(async move { h.automation_loop().await });
                let h = hub.clone();
                tauri::async_runtime::spawn(async move { h.restart_loop().await });
                let h = hub.clone();
                tauri::async_runtime::spawn(async move { h.background_loop().await });
            }
            // the agents' MCP endpoint (the UI itself talks to the hub directly, not over the network)
            let served = tauri::async_runtime::block_on(web::serve(hub.clone(), 0, false, None))?;
            tracing::info!("nebula's MCP endpoint is on port {}", served.port);
            let handle = app.handle().clone();
            let mut rx = hub.subscribe();
            tauri::async_runtime::spawn(async move {
                use tokio::sync::broadcast::error::RecvError;
                loop {
                    match rx.recv().await {
                        Ok(ev) => {
                            let _ = handle.emit("core", ev);
                        }
                        Err(RecvError::Lagged(n)) => {
                            let _ = handle.emit("core", serde_json::json!({"type": "resync", "missed": n}));
                        }
                        Err(RecvError::Closed) => break,
                    }
                }
            });
            if let Some(dir) = open_dir.clone() {
                let h = hub.clone();
                tauri::async_runtime::spawn(async move {
                    if let Err(e) = h.open(Path::new(&dir)).await {
                        h.toast("error", format!("cannot open {}: {e:#}", dir.display()));
                    }
                });
            }
            // the window starts hidden (no white flash before the UI paints) and shows here; NEBULA_WINDOW_OFFSCREEN
            // keeps it off the screen and out of the taskbar, for tests that drive the app on someone's desktop
            if let Some(w) = app.get_webview_window("main") {
                if std::env::var_os("NEBULA_WINDOW_OFFSCREEN").is_some() {
                    let _ = w.set_position(tauri::PhysicalPosition::new(-6000, -6000));
                    let _ = w.set_skip_taskbar(true);
                    let _ = w.show();
                } else {
                    let _ = w.show();
                    let _ = w.set_focus();
                }
            }
            app.manage(Core { hub });
            app.manage(Arc::new(remote::Remote::default()));
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![call, remote_connect, remote_disconnect, remote_host])
        .build(tauri::generate_context!())
        .expect("nebula's window could not start")
        .run(|app, event| {
            if let tauri::RunEvent::Exit = event {
                // the opencode server nebula started stops with it
                let hub = app.state::<Core>().hub.clone();
                let remote = app.state::<Arc<remote::Remote>>().inner().clone();
                tauri::async_runtime::block_on(async move {
                    remote.disconnect().await;
                    hub.close().await;
                });
            }
        });
}
