//! How fast the core's own work is: reducing the server's events into timelines, catalog writes, snapshots. Ignored by
//! default; `cargo test --release --test bench -- --ignored --nocapture` prints one "bench {json}" line per measurement.

use nebula_core::catalog::Catalog;
use nebula_core::timeline::{Activity, Timeline};
use serde_json::{json, Map, Value};
use std::time::Instant;

fn report(what: &str, n: usize, started: Instant) {
    let secs = started.elapsed().as_secs_f64();
    println!("bench {}", json!({"what": what, "n": n, "ms": (secs * 1000.0).round(), "per_second": (n as f64 / secs).round(), "us_each": (secs * 1e6 / n as f64 * 100.0).round() / 100.0}));
}

#[test]
#[ignore]
fn reduce_events() {
    // a long session: for each step, reasoning and text streamed in small deltas and a tool call
    let mut events: Vec<Value> = vec![];
    for step in 0..2000 {
        let m = format!("msg_{step}");
        events.push(json!({"type": "session.step.started", "data": {"sessionID": "s", "assistantMessageID": m}}));
        for k in 0..20 {
            events.push(json!({"type": "session.text.delta", "data": {"sessionID": "s", "assistantMessageID": m, "ordinal": 0, "delta": format!("word{k} ")}}));
        }
        let id = format!("call_{step}");
        events.push(json!({"type": "session.tool.input.started", "data": {"assistantMessageID": m, "id": id, "name": "bash"}}));
        events.push(json!({"type": "session.tool.called", "data": {"assistantMessageID": m, "id": id, "input": {"command": "rg -n token src"}}}));
        events.push(json!({"type": "session.tool.success", "data": {"assistantMessageID": m, "id": id, "content": [{"type": "text", "text": "src/a.rs:1: token\n".repeat(20)}]}}));
        events.push(json!({"type": "session.step.ended", "data": {"sessionID": "s", "assistantMessageID": m, "tokens": {"input": 100, "output": 20, "reasoning": 0}}}));
    }
    let mut t = Timeline::default();
    let mut a = Activity::idle();
    let started = Instant::now();
    let mut changes = 0;
    for e in &events {
        changes += t.apply(e).len();
        a.apply(e);
    }
    report("timeline: events reduced", events.len(), started);
    assert_eq!(t.items.len(), 4000);
    assert!(changes > events.len() / 2);

    // and the serialization the UI receives for every change
    let started = Instant::now();
    let mut bytes = 0;
    for it in &t.items {
        bytes += serde_json::to_vec(it).unwrap().len();
    }
    report("timeline: items serialized", t.items.len(), started);
    assert!(bytes > 0);
}

#[test]
#[ignore]
fn catalog_writes() {
    let mut c = Catalog::default();
    let started = Instant::now();
    for i in 0..5000 {
        let mut f = Map::new();
        f.insert("method".into(), json!("GET"));
        f.insert("path".into(), json!(format!("/v2/item/{i}")));
        f.insert("status".into(), json!(200));
        c.put("request", &format!("r{}", i % 2500), f, "A").unwrap();
    }
    report("catalog: entries put (half updates)", 5000, started);
    let dir = tempfile::tempdir().unwrap();
    let started = Instant::now();
    for _ in 0..50 {
        c.save(dir.path()).unwrap();
    }
    report("catalog: 2500 entries saved to disk", 50, started);
    let started = Instant::now();
    for _ in 0..50 {
        let _ = Catalog::load(dir.path());
    }
    report("catalog: 2500 entries loaded", 50, started);
}
