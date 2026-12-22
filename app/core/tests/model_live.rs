//! The harness with a real model: an agent that calls nebula's MCP tools by itself, its answer streamed back, the
//! summary its model writes, and how long all of it takes (one agent, then three at once). Runs when
//! NEBULA_TEST_OPENCODE names an opencode binary and NEBULA_TEST_MODEL a model ("opencode/deepseek-v4.1-flash-free");
//! opencode runs in a throw-away home, so the user's own configuration and plugins stay out of it.
//! Prints one JSON line per measurement, prefixed with "bench ".

use nebula_core::opencode::Launch;
use nebula_core::claude::ClaudeSettings;
use nebula_core::state::Settings;
use nebula_core::{web, Hub};
use serde_json::{json, Value};
use std::time::{Duration, Instant};

fn env(k: &str) -> Option<String> {
    std::env::var(k).ok().filter(|s| !s.is_empty())
}

fn home_env(root: &std::path::Path) -> Vec<(String, String)> {
    let mut out = vec![];
    for (k, d) in [("HOME", "home"), ("XDG_CONFIG_HOME", "cfg"), ("XDG_DATA_HOME", "data"), ("XDG_STATE_HOME", "state"), ("XDG_CACHE_HOME", "cache")] {
        let p = root.join(d);
        std::fs::create_dir_all(&p).unwrap();
        out.push((k.to_string(), p.to_string_lossy().to_string()));
    }
    out.push(("OPENCODE_DISABLE_AUTOUPDATE".into(), "1".into()));
    out
}

async fn agent(hub: &Hub, session: &str) -> Value {
    let snap = hub.call("app.snapshot", json!({})).await.unwrap();
    snap["workspace"]["agents"].as_array().unwrap().iter().find(|a| a["session"] == session).cloned().unwrap()
}

/// Waits until the agent's turn ended (it worked, then stopped working); the agent's view at that point
async fn turn(hub: &Hub, session: &str, timeout: Duration) -> Value {
    let start = Instant::now();
    let mut worked = false;
    loop {
        let a = agent(hub, session).await;
        let st = a["activity"]["state"].as_str().unwrap_or_default().to_string();
        if st == "working" {
            worked = true;
        }
        if worked && st != "working" {
            return a;
        }
        if a["activity"]["steps"].as_u64().unwrap_or(0) > 0 && st != "working" {
            return a;
        }
        assert!(start.elapsed() < timeout, "the turn did not end within {timeout:?}: {a}");
        tokio::time::sleep(Duration::from_millis(250)).await;
    }
}

#[tokio::test(flavor = "multi_thread")]
async fn a_real_model() {
    let (Some(oc), Some(model)) = (env("NEBULA_TEST_OPENCODE"), env("NEBULA_TEST_MODEL")) else {
        eprintln!("skipped: set NEBULA_TEST_OPENCODE and NEBULA_TEST_MODEL");
        return;
    };
    let (provider, id) = model.split_once('/').expect("provider/model");
    let root = tempfile::tempdir().unwrap();
    std::env::set_var("NEBULA_CONFIG_DIR", root.path().join("nebula"));
    let ws = root.path().join("case");
    std::fs::create_dir_all(&ws).unwrap();
    let hub = Hub::new(Settings { opencode: Launch::Spawn { command: vec![oc], env: home_env(root.path()) }, summaries: true, claude: ClaudeSettings { enabled: false, ..Default::default() }, ..Default::default() });
    web::serve(hub.clone(), 0, false, None).await.unwrap();
    let t0 = Instant::now();
    hub.open(&ws).await.expect("opencode starts");
    let started_ms = t0.elapsed().as_millis();

    // --- one agent: it calls nebula's tools by itself and answers
    let made = hub
        .call("agent.create", json!({"name": "Smoke", "goal": "check that nebula's tools work", "model": {"providerID": provider, "id": id}}))
        .await
        .unwrap();
    let s = made["session"].as_str().unwrap().to_string();
    let t1 = Instant::now();
    hub.call(
        "agent.prompt",
        json!({"session": s, "text": "This is a test of the workspace tools. Do exactly this and nothing else: 1) call the tool nebula_live with text \"checking the workspace\" and state \"trying\"; 2) call the tool nebula_catalog_put with kind \"note\", key \"smoke\" and fields {\"text\": \"tools work\"}; 3) reply with the single word DONE."}),
    )
    .await
    .unwrap();
    let a = turn(&hub, &s, Duration::from_secs(240)).await;
    let turn_ms = t1.elapsed().as_millis();
    let t = hub.call("agent.timeline", json!({"session": s})).await.unwrap();
    let items = t["items"].as_array().unwrap().clone();
    let tools: Vec<String> = items.iter().filter(|i| i["kind"] == "tool").map(|i| i["name"].as_str().unwrap_or_default().to_string()).collect();
    let text: String = items.iter().filter(|i| i["kind"] == "text").map(|i| i["text"].as_str().unwrap_or_default().to_string()).collect::<Vec<_>>().join("\n");
    eprintln!("tools called: {tools:?}\nanswer: {text}");
    // the tools are called by name, or from code (opencode's Code Mode runs them inside "execute"): what counts is
    // that the live entry and the catalog entry arrived
    assert!(tools.iter().any(|t| t.contains("nebula_live") || t == "execute"), "the agent called no tool: {tools:?}");
    assert!(a["live"].as_array().unwrap().iter().any(|l| l["text"].as_str().unwrap_or_default().contains("checking the workspace") && l["source"] == "agent"), "live: {}", a["live"]);
    let snap = hub.call("app.snapshot", json!({})).await.unwrap();
    assert!(snap["workspace"]["catalog"].as_array().unwrap().iter().any(|e| e["kind"] == "note" && e["key"] == "smoke"), "catalog: {}", snap["workspace"]["catalog"]);
    assert!(text.to_uppercase().contains("DONE"), "answer: {text}");
    println!(
        "bench {}",
        json!({"what": "one agent, tools and answer", "model": model, "server_start_ms": started_ms, "turn_ms": turn_ms, "first_token_ms": a["activity"]["firstTokenMs"], "steps": a["activity"]["steps"], "tokens": a["activity"]["tokens"]})
    );

    // --- its summary, written by its model
    let t2 = Instant::now();
    hub.call("agent.summarize", json!({"session": s})).await.expect("summary");
    let a = agent(&hub, &s).await;
    assert!(!a["summary"].as_str().unwrap_or_default().is_empty(), "no summary: {a}");
    println!("bench {}", json!({"what": "summary", "ms": t2.elapsed().as_millis(), "summary": a["summary"]}));

    // --- three agents at once
    let mut sessions = vec![];
    for n in ["One", "Two", "Three"] {
        let m = hub.call("agent.create", json!({"name": n, "model": {"providerID": provider, "id": id}})).await.unwrap();
        sessions.push(m["session"].as_str().unwrap().to_string());
    }
    let t3 = Instant::now();
    for (i, s) in sessions.iter().enumerate() {
        hub.call("agent.prompt", json!({"session": s, "text": format!("Reply with the number {} and nothing else.", i + 1)})).await.unwrap();
    }
    let mut each = vec![];
    for s in &sessions {
        let a = turn(&hub, s, Duration::from_secs(240)).await;
        each.push(json!({"first_token_ms": a["activity"]["firstTokenMs"], "tokens": a["activity"]["tokens"]}));
    }
    println!("bench {}", json!({"what": "three agents at once", "total_ms": t3.elapsed().as_millis(), "agents": each}));
    hub.close().await;
}
