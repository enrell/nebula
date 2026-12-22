//! The harness against a real opencode server, in a throw-away home and with no model configured (nothing leaves this
//! machine). Runs when NEBULA_TEST_OPENCODE names an opencode binary; skipped otherwise.
//!   NEBULA_TEST_OPENCODE=~/.local/share/mise/installs/opencode/2.6.4/opencode cargo test --test opencode_live

use nebula_core::opencode::Launch;
use nebula_core::claude::ClaudeSettings;
use nebula_core::state::Settings;
use nebula_core::{web, Hub};
use serde_json::{json, Value};
use std::time::Duration;

fn opencode() -> Option<String> {
    std::env::var("NEBULA_TEST_OPENCODE").ok().filter(|s| !s.is_empty())
}

/// opencode's folders inside `root`, and no network for models
fn isolated_env(root: &std::path::Path) -> Vec<(String, String)> {
    let mut env = vec![];
    for (k, d) in [("HOME", "home"), ("XDG_CONFIG_HOME", "cfg"), ("XDG_DATA_HOME", "data"), ("XDG_STATE_HOME", "state"), ("XDG_CACHE_HOME", "cache")] {
        let p = root.join(d);
        std::fs::create_dir_all(&p).unwrap();
        env.push((k.to_string(), p.to_string_lossy().to_string()));
    }
    env.push(("OPENCODE_DISABLE_MODELS_FETCH".into(), "1".into()));
    env.push(("OPENCODE_DISABLE_AUTOUPDATE".into(), "1".into()));
    env.push(("HTTPS_PROXY".into(), "http://127.0.0.1:9".into()));
    env.push(("HTTP_PROXY".into(), "http://127.0.0.1:9".into()));
    env.push(("NO_PROXY".into(), "127.0.0.1,localhost".into()));
    env
}

async fn next_event(rx: &mut tokio::sync::broadcast::Receiver<Value>, want: impl Fn(&Value) -> bool) -> Value {
    tokio::time::timeout(Duration::from_secs(20), async {
        loop {
            let v = rx.recv().await.unwrap();
            if want(&v) {
                return v;
            }
        }
    })
    .await
    .expect("event did not arrive")
}

#[tokio::test(flavor = "multi_thread")]
async fn harness_against_real_opencode() {
    let Some(oc) = opencode() else {
        eprintln!("skipped: set NEBULA_TEST_OPENCODE to an opencode binary");
        return;
    };
    let root = tempfile::tempdir().unwrap();
    std::env::set_var("NEBULA_CONFIG_DIR", root.path().join("nebula-config"));
    let ws = root.path().join("case");
    std::fs::create_dir_all(ws.join(".opencode/skills/probe-skill")).unwrap();
    std::fs::write(ws.join(".opencode/skills/probe-skill/SKILL.md"), "---\nname: probe-skill\ndescription: A skill for the test\n---\nSay PROBE.\n").unwrap();
    let settings = Settings { opencode: Launch::Spawn { command: vec![oc], env: isolated_env(root.path()) }, summaries: false, claude: ClaudeSettings { enabled: false, ..Default::default() }, ..Default::default() };
    let hub = Hub::new(settings);
    let served = web::serve(hub.clone(), 0, true, None).await.unwrap();
    let mut rx = hub.subscribe();

    hub.open(&ws).await.expect("the workspace opens");
    // skills load in the background: the snapshot has them once the list arrives
    let mut snap = hub.call("app.snapshot", json!({})).await.unwrap();
    for _ in 0..40 {
        if snap["workspace"]["skills"].as_array().is_some_and(|s| !s.is_empty()) {
            break;
        }
        tokio::time::sleep(Duration::from_millis(250)).await;
        snap = hub.call("app.snapshot", json!({})).await.unwrap();
    }
    let w = &snap["workspace"];
    assert_eq!(w["server"]["status"], "running");
    assert!(w["server"]["version"].as_str().unwrap().starts_with('2'));
    assert_eq!(w["playbooks"].as_array().unwrap().len(), 4);
    let skills: Vec<&str> = w["skills"].as_array().unwrap().iter().filter_map(|s| s["name"].as_str()).collect();
    assert!(skills.contains(&"probe-skill"), "skills: {skills:?}");

    // an agent: a session with nebula's title and instructions
    let made = hub.call("agent.create", json!({"name": "Login", "goal": "find why refresh fails"})).await.unwrap();
    let session = made["session"].as_str().unwrap().to_string();
    let ev = next_event(&mut rx, |v| v["type"] == "agent").await;
    assert_eq!(ev["agent"]["letter"], "A");
    assert_eq!(ev["agent"]["goal"], "find why refresh fails");
    let client = nebula_core::opencode::Client::new(w["server"]["url"].as_str().unwrap(), "").ok();
    drop(client);

    // context from another agent arrives as a synthetic message
    hub.call("agent.create", json!({"name": "Native"})).await.unwrap();
    let snap = hub.call("app.snapshot", json!({})).await.unwrap();
    let agents = snap["workspace"]["agents"].as_array().unwrap().clone();
    assert_eq!(agents.len(), 2);
    let b = agents.iter().find(|a| a["letter"] == "B").unwrap()["session"].as_str().unwrap().to_string();

    // the examiner's message: shown at once in the timeline (the model is missing, so the run itself fails)
    let r = hub.call("agent.prompt", json!({"session": session, "text": "hello there", "share": [b], "catalog": true})).await;
    assert!(r.is_ok(), "prompt: {r:?}");
    let t = hub.call("agent.timeline", json!({"session": session})).await.unwrap();
    let kinds: Vec<String> = t["items"].as_array().unwrap().iter().map(|i| i["kind"].as_str().unwrap().to_string()).collect();
    assert!(kinds.contains(&"user".to_string()), "timeline: {t}");
    assert!(kinds.iter().filter(|k| *k == "context").count() >= 2, "timeline: {t}");

    // the skill activates in the session
    hub.call("agent.skill", json!({"session": session, "skill": "probe-skill"})).await.expect("skill activation");

    // MCP: an agent's tools, as opencode would call them
    let http = reqwest::Client::new();
    let mcp = |body: Value| http.post(&served.mcp_url).json(&body).send();
    let init = mcp(json!({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})).await.unwrap().json::<Value>().await.unwrap();
    assert_eq!(init["result"]["serverInfo"]["name"], "nebula");
    let call = |name: &str, args: Value| json!({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": name, "arguments": args, "_meta": {"ai.opencode/sessionID": session}}});
    let r = mcp(call("nebula_live", json!({"text": "refresh without the header", "state": "failed"}))).await.unwrap().json::<Value>().await.unwrap();
    assert!(r["result"].get("isError").is_none(), "{r}");
    let r = mcp(call("nebula_catalog_put", json!({"kind": "route", "key": "refresh", "fields": {"method": "POST", "path": "/auth/refresh"}}))).await.unwrap().json::<Value>().await.unwrap();
    assert!(r["result"]["content"][0]["text"].as_str().unwrap().contains("recorded route/refresh"));
    let cat = next_event(&mut rx, |v| v["type"] == "catalog").await;
    assert_eq!(cat["entries"][0]["by"], "A");
    let r = mcp(call("nebula_agents", json!({}))).await.unwrap().json::<Value>().await.unwrap();
    assert!(r["result"]["content"][0]["text"].as_str().unwrap().contains("B · Native"));
    assert_eq!(http.post(served.mcp_url.replace(&served.token, "wrong")).json(&json!({})).send().await.unwrap().status(), 404);

    // a playbook: steps the agent marks
    hub.call("playbook.start", json!({"session": session, "id": "review"})).await.expect("playbook");
    let r = mcp(call("nebula_playbook_step", json!({"step": 2, "state": "now"}))).await.unwrap().json::<Value>().await.unwrap();
    assert!(r["result"].get("isError").is_none(), "{r}");
    let snap = hub.call("app.snapshot", json!({})).await.unwrap();
    let a = snap["workspace"]["agents"].as_array().unwrap().iter().find(|a| a["letter"] == "A").unwrap().clone();
    assert_eq!(a["playbook"]["steps"][1]["state"], "now");
    assert_eq!(a["live"][0]["text"], "refresh without the header");

    // the diff of a session with no changes, and state that survives a restart
    let d = hub.call("agent.diff", json!({"session": session})).await.unwrap();
    assert!(d["files"].as_array().unwrap().is_empty());
    hub.close().await;
    let hub2 = Hub::new(Settings { opencode: Launch::Spawn { command: vec![opencode().unwrap()], env: isolated_env(root.path()) }, summaries: false, claude: ClaudeSettings { enabled: false, ..Default::default() }, ..Default::default() });
    hub2.open(&ws).await.unwrap();
    let snap = hub2.call("app.snapshot", json!({})).await.unwrap();
    assert_eq!(snap["workspace"]["agents"].as_array().unwrap().len(), 2);
    assert_eq!(snap["workspace"]["catalog"].as_array().unwrap().len(), 1);
    let t = hub2.call("agent.timeline", json!({"session": session})).await.unwrap();
    assert!(t["items"].as_array().unwrap().iter().any(|i| i["kind"] == "user" && i["text"] == "hello there"), "stored timeline: {t}");
    hub2.close().await;
}
