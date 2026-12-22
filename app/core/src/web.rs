//! nebula's local HTTP server, on 127.0.0.1 and behind a random token: the MCP endpoint the agents' opencode reaches,
//! and, for a browser (development, end-to-end tests), the UI's calls and events over a WebSocket, plus the built UI.
//! The desktop app talks to the harness directly and uses only the MCP endpoint.

use crate::harness::Hub;
use axum::extract::ws::{Message, WebSocket};
use axum::extract::{Path as UrlPath, Query, State, WebSocketUpgrade};
use axum::http::{header, StatusCode};
use axum::response::{IntoResponse, Response};
use axum::routing::{any, get};
use axum::{Json, Router};
use futures_util::{SinkExt, StreamExt};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::path::PathBuf;

#[derive(Clone)]
struct Ctx {
    hub: Hub,
    /// the UI's
    token: String,
    /// the agents': it opens their tools and nothing else
    mcp: String,
    ui: Option<PathBuf>,
    bridge: bool,
}

pub struct Served {
    pub port: u16,
    pub token: String,
    pub mcp_url: String,
}

/// Starts the server. `bridge`: the UI may connect over the WebSocket (`/ui?token=`); `ui`: a built UI to serve at `/`.
pub async fn serve(hub: Hub, port: u16, bridge: bool, ui: Option<PathBuf>) -> anyhow::Result<Served> {
    let random = || {
        use rand::RngCore;
        let mut b = [0u8; 18];
        rand::rng().fill_bytes(&mut b);
        b.iter().map(|x| format!("{x:02x}")).collect::<String>()
    };
    let token = std::env::var("NEBULA_UI_TOKEN").ok().filter(|t| t.len() >= 16).unwrap_or_else(random);
    // an agent can read the address of its tools; with it, it must not be able to press the person's buttons
    let mcp_token = random();
    let ctx = Ctx { hub: hub.clone(), token: token.clone(), mcp: mcp_token.clone(), ui, bridge };
    let app = Router::new()
        .route("/mcp/{token}", any(mcp))
        .route("/ui", get(ws))
        .route("/", get(index))
        .route("/{*path}", get(asset))
        .with_state(ctx);
    let listener = tokio::net::TcpListener::bind(("127.0.0.1", port)).await?;
    let port = listener.local_addr()?.port();
    tokio::spawn(async move {
        if let Err(e) = axum::serve(listener, app).await {
            tracing::error!("nebula's local server stopped: {e}");
        }
    });
    let mcp_url = format!("http://127.0.0.1:{port}/mcp/{mcp_token}");
    hub.set_mcp_url(mcp_url.clone());
    Ok(Served { port, token, mcp_url })
}

async fn mcp(State(c): State<Ctx>, UrlPath(token): UrlPath<String>, Query(q): Query<HashMap<String, String>>, method: axum::http::Method, body: axum::body::Bytes) -> Response {
    if token != c.mcp {
        return StatusCode::NOT_FOUND.into_response();
    }
    if method != axum::http::Method::POST {
        // no server-initiated stream: every answer comes with its request
        return (StatusCode::METHOD_NOT_ALLOWED, [(header::ALLOW, "POST")]).into_response();
    }
    let Ok(msg) = serde_json::from_slice::<Value>(&body) else {
        return (StatusCode::BAD_REQUEST, Json(json!({"jsonrpc": "2.0", "id": null, "error": {"code": -32700, "message": "parse error"}}))).into_response();
    };
    let hub = c.hub.clone();
    let caller = q.get("session").cloned().unwrap_or_default();
    let mode = q.get("mode").cloned().unwrap_or_default();
    let reply = tokio::task::spawn_blocking(move || match &msg {
        Value::Array(batch) => {
            let out: Vec<Value> = batch.iter().filter_map(|m| crate::mcp::handle(&hub, m, &caller, &mode)).collect();
            (!out.is_empty()).then_some(Value::Array(out))
        }
        m => crate::mcp::handle(&hub, m, &caller, &mode),
    })
    .await
    .unwrap_or(None);
    match reply {
        Some(v) => Json(v).into_response(),
        None => StatusCode::ACCEPTED.into_response(),
    }
}

async fn ws(State(c): State<Ctx>, Query(q): Query<HashMap<String, String>>, up: WebSocketUpgrade) -> Response {
    if !c.bridge || q.get("token") != Some(&c.token) {
        return StatusCode::NOT_FOUND.into_response();
    }
    up.max_message_size(16 << 20).on_upgrade(move |socket| bridge(socket, c.hub))
}

/// The UI over a WebSocket: {id, method, params} in, {id, result} or {id, error} out, and {event} pushed
async fn bridge(socket: WebSocket, hub: Hub) {
    let (mut tx, mut rx) = socket.split();
    let (out_tx, mut out_rx) = tokio::sync::mpsc::channel::<String>(4096);
    let mut events = hub.subscribe();
    let ev_tx = out_tx.clone();
    let forward = tokio::spawn(async move {
        loop {
            match events.recv().await {
                Ok(ev) => {
                    if ev_tx.send(json!({"event": ev}).to_string()).await.is_err() {
                        return;
                    }
                }
                Err(tokio::sync::broadcast::error::RecvError::Lagged(n)) => {
                    // the UI fell behind: it reloads from a snapshot
                    let _ = ev_tx.send(json!({"event": {"type": "resync", "missed": n}}).to_string()).await;
                }
                Err(_) => return,
            }
        }
    });
    let writer = tokio::spawn(async move {
        while let Some(m) = out_rx.recv().await {
            if tx.send(Message::Text(m.into())).await.is_err() {
                return;
            }
        }
    });
    while let Some(Ok(msg)) = rx.next().await {
        let Message::Text(text) = msg else { continue };
        let Ok(req) = serde_json::from_str::<Value>(&text) else { continue };
        let hub = hub.clone();
        let out = out_tx.clone();
        tokio::spawn(async move {
            let id = req.get("id").cloned().unwrap_or(Value::Null);
            let method = req.get("method").and_then(Value::as_str).unwrap_or_default().to_string();
            let params = req.get("params").cloned().unwrap_or(json!({}));
            let started = std::time::Instant::now();
            tracing::debug!("call {method} {id}");
            let reply = match hub.call(&method, params).await {
                Ok(r) => json!({"id": id, "result": r}),
                Err(e) => {
                    tracing::warn!("{method} failed: {e:#}");
                    json!({"id": id, "error": format!("{e:#}")})
                }
            };
            tracing::debug!("call {method} {id} answered in {:?}", started.elapsed());
            let _ = out.send(reply.to_string()).await;
        });
    }
    forward.abort();
    writer.abort();
}

fn content_type(path: &str) -> &'static str {
    match path.rsplit('.').next().unwrap_or_default() {
        "html" => "text/html; charset=utf-8",
        "js" | "mjs" => "text/javascript; charset=utf-8",
        "css" => "text/css; charset=utf-8",
        "svg" => "image/svg+xml",
        "woff2" => "font/woff2",
        "woff" => "font/woff",
        "png" => "image/png",
        "json" => "application/json",
        _ => "application/octet-stream",
    }
}

async fn index(State(c): State<Ctx>) -> Response {
    asset(State(c), UrlPath("index.html".into())).await
}

async fn asset(State(c): State<Ctx>, UrlPath(path): UrlPath<String>) -> Response {
    let Some(root) = c.ui.as_ref() else { return StatusCode::NOT_FOUND.into_response() };
    if path.split('/').any(|p| p == ".." || p.starts_with('.')) {
        return StatusCode::NOT_FOUND.into_response();
    }
    let file = root.join(&path);
    match tokio::fs::read(&file).await {
        Ok(bytes) => ([(header::CONTENT_TYPE, content_type(&path))], bytes).into_response(),
        Err(_) => StatusCode::NOT_FOUND.into_response(),
    }
}
