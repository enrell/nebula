//! nebula's MCP server, which the agents' opencode reaches over HTTP (a JSON-RPC POST per call, answered with JSON). Its
//! tools are how an agent keeps the examiner informed: the live panel, the case catalog, the playbook's progress, and
//! what the other agents of the workspace are doing. opencode names the calling session in `_meta`.

use serde_json::{json, Map, Value};

pub const SESSION_META: &str = "ai.opencode/sessionID";

/// What the tools act on (the harness)
pub trait Host: Send + Sync {
    fn live(&self, session: &str, text: &str, state: &str) -> Result<String, String>;
    fn catalog_put(&self, session: &str, kind: &str, key: &str, fields: Map<String, Value>) -> Result<String, String>;
    fn catalog_text(&self, session: &str, kind: Option<&str>) -> String;
    fn playbook_step(&self, session: &str, step: usize, state: &str, note: &str) -> Result<String, String>;
    fn agents_text(&self, session: &str) -> String;
    /// an automation the agent sets up for the examiner: a task that runs on a schedule in this workspace
    fn automation_put(&self, session: &str, name: &str, prompt: &str, schedule: &Value) -> Result<String, String>;
    /// the task board: what is on it, and what a planner, an implementer and a reviewer say
    fn board_text(&self, session: &str) -> String;
    fn task_put(&self, session: &str, card: &Value) -> Result<String, String>;
    fn task_report(&self, session: &str, report: &Value) -> Result<String, String>;
    fn task_verdict(&self, session: &str, verdict: &Value) -> Result<String, String>;
    /// asks the person for an environment variable's value, and waits a while for the answer
    fn env_request(&self, session: &str, name: &str, reason: &str, link: &str, replace: bool) -> Result<String, String>;
}

pub fn tools() -> Value {
    let kinds: Vec<Value> = crate::catalog::KINDS.iter().map(|(k, _)| json!(k)).collect();
    let kind_help: Vec<String> = crate::catalog::KINDS.iter().map(|(k, h)| format!("{k}: {h}")).collect();
    json!([
        {
            "name": "nebula_live",
            "description": "Tell the examiner, on nebula's live panel, what you are trying right now and how it went. Call it when you start an attempt (state trying) and when it ends (ok, failed or blocked), in one short concrete line in the examiner's language: name the endpoint, file, function or value. It is how the examiner follows several agents at once without reading every conversation.",
            "inputSchema": {"type": "object", "properties": {
                "text": {"type": "string", "description": "one line, at most 200 characters"},
                "state": {"type": "string", "enum": ["trying", "ok", "failed", "blocked", "note"]}
            }, "required": ["text", "state"]}
        },
        {
            "name": "nebula_catalog_put",
            "description": format!("Record in the case catalog something that stays true and that the investigation keeps using: the source of truth every agent of this workspace and the examiner read. Add or update an entry by kind and key (the same key updates it; a field set to null removes it). Record values as they are (the examiner's own workspace). Kinds:\n{}", kind_help.join("\n")),
            "inputSchema": {"type": "object", "properties": {
                "kind": {"type": "string", "enum": kinds},
                "key": {"type": "string", "description": "a short name that stays the same across updates: \"refresh\", \"access_token\", \"x-device-sig\""},
                "fields": {"type": "object", "description": "the entry's fields, as the kind describes"}
            }, "required": ["kind", "key", "fields"]}
        },
        {
            "name": "nebula_catalog",
            "description": "Read the case catalog (what the agents recorded): credentials, tokens, protections, cryptography, routes, requests, hypotheses, measurements and notes. Read it before you look for something another agent may already have found.",
            "inputSchema": {"type": "object", "properties": {"kind": {"type": "string", "enum": kinds}}}
        },
        {
            "name": "nebula_playbook_step",
            "description": "Mark a step of the playbook the examiner started with you: its number (from 1) and its state. now when you start it, done when it is finished, blocked when you need the examiner.",
            "inputSchema": {"type": "object", "properties": {
                "step": {"type": "integer", "minimum": 1},
                "state": {"type": "string", "enum": ["now", "done", "blocked"]},
                "note": {"type": "string"}
            }, "required": ["step", "state"]}
        },
        {
            "name": "nebula_automation",
            "description": "Set up an automation the examiner asked for: a task an agent runs on its own, on a schedule, in this workspace (every N minutes, every day at a time, or on weekdays at a time). Each run opens a new agent with the task as its first message, so write the task so that it stands alone. Only when the examiner asks for one.",
            "inputSchema": {"type": "object", "properties": {
                "name": {"type": "string", "description": "a short name: \"Morning recap\", \"Nightly load test\""},
                "prompt": {"type": "string", "description": "the task, complete in itself"},
                "schedule": {"type": "object", "description": "{\"kind\": \"interval\", \"minutes\": 60} (at least 5), {\"kind\": \"daily\", \"time\": \"09:30\"} or {\"kind\": \"weekdays\", \"time\": \"09:30\"}, in the examiner's local time"}
            }, "required": ["name", "prompt", "schedule"]}
        },
        {
            "name": "nebula_env_request",
            "description": "Ask the examiner for an API key, a token or another value you need as an environment variable. nebula shows them the variable's name, your reason and a box to paste the value; it is saved in their own environment and you are told only that it was saved, never the value. Use it instead of asking for a secret in the conversation. The call waits up to a minute for the answer.",
            "inputSchema": {"type": "object", "properties": {
                "name": {"type": "string", "description": "the variable: HIGGSFIELD_API_KEY"},
                "reason": {"type": "string", "description": "one or two sentences, in the examiner's language: what it is for, and what permissions it needs"},
                "link": {"type": "string", "description": "the https page where they get it"},
                "replace": {"type": "boolean", "description": "the one that is set does not work: ask for a new one"}
            }, "required": ["name", "reason"]}
        },
        {
            "name": "nebula_agents",
            "description": "What the other agents of this workspace are working on: each one's goal and what it is doing now. Read it before starting on something another agent may own.",
            "inputSchema": {"type": "object", "properties": {}}
        },
        {
            "name": "nebula_board",
            "description": "Read the project's task board: each task's number, title, state and goal.",
            "inputSchema": {"type": "object", "properties": {}}
        },
        {
            "name": "nebula_task",
            "description": "Write a task on the project's board, or update a draft. A planner writes its own card with it: without a number it updates that card, and with another title it adds a card for another part of the work. Other agents add a draft with it when the user asks for a task. Fields left out stay as they are. The user approves the card on the board; nothing starts before that.",
            "inputSchema": {"type": "object", "properties": {
                "number": {"type": "integer", "description": "the draft to update"},
                "title": {"type": "string", "description": "short and concrete, in the user's language"},
                "goal": {"type": "string", "description": "what is wrong or missing, and what is true when it is done"},
                "plan": {"type": "string", "description": "Markdown: how, file by file, with the decisions and their reasons"},
                "criteria": {"type": "array", "items": {"type": "string"}, "description": "acceptance criteria, each checkable on its own"},
                "files": {"type": "array", "items": {"type": "string"}, "description": "paths it is expected to touch"},
                "risks": {"type": "string", "description": "what could break, and what to look at with care"},
                "kind": {"type": "string", "enum": ["code", "design", "art"], "description": "in a game, who makes it: code; design (levels, rules, numbers, texts); art (images, models, sounds and how they are used)"}
            }}
        },
        {
            "name": "nebula_report",
            "description": "For the agent that implements a task of the board: say that the work is done. Then end your turn: nebula runs the project's checks and another agent reviews.",
            "inputSchema": {"type": "object", "properties": {
                "summary": {"type": "string", "description": "what changed and why, in the user's language: a few short sentences or lines, with anything you did differently from the plan"},
                "verify": {"type": "string", "description": "how the user can see it for themselves"},
                "commit": {"type": "string", "description": "the message the commit should have, in the project's own style and language: a subject line, then the reason"}
            }, "required": ["summary"]}
        },
        {
            "name": "nebula_review",
            "description": "For the agent that reviews a task of the board: your verdict. approve only when every criterion is met and there is no `must` finding.",
            "inputSchema": {"type": "object", "properties": {
                "verdict": {"type": "string", "enum": ["approve", "changes"]},
                "summary": {"type": "string", "description": "one to three sentences, in the user's language"},
                "criteria": {"type": "array", "description": "one entry for each acceptance criterion, in order", "items": {"type": "object", "properties": {
                    "met": {"type": "boolean"},
                    "note": {"type": "string", "description": "what in the code shows it, or what is missing"}
                }, "required": ["met"]}},
                "findings": {"type": "array", "items": {"type": "object", "properties": {
                    "severity": {"type": "string", "enum": ["must", "should", "nit"]},
                    "file": {"type": "string"},
                    "line": {"type": "integer"},
                    "text": {"type": "string", "description": "what is wrong and what would fix it"}
                }, "required": ["severity", "text"]}}
            }, "required": ["verdict", "summary", "criteria", "findings"]}
        }
    ])
}

fn text(t: impl Into<String>, error: bool) -> Value {
    let mut v = json!({"content": [{"type": "text", "text": t.into()}]});
    if error {
        v["isError"] = json!(true);
    }
    v
}

fn call(host: &dyn Host, name: &str, args: &Value, session: &str) -> Value {
    let s = |k: &str| args.get(k).and_then(Value::as_str).unwrap_or_default();
    let needs_session = name != "nebula_catalog";
    if needs_session && session.is_empty() {
        return text("nebula cannot tell which session is calling: this tool works only for agents nebula started", true);
    }
    let r = match name {
        "nebula_live" => {
            let t = s("text").trim();
            if t.is_empty() {
                Err("text is empty".to_string())
            } else {
                host.live(session, &t.chars().take(240).collect::<String>(), s("state"))
            }
        }
        "nebula_catalog_put" => match args.get("fields") {
            Some(Value::Object(f)) => host.catalog_put(session, s("kind"), s("key"), f.clone()),
            _ => Err("fields must be an object".to_string()),
        },
        "nebula_catalog" => Ok(host.catalog_text(session, args.get("kind").and_then(Value::as_str))),
        "nebula_playbook_step" => {
            let step = args.get("step").and_then(Value::as_u64).unwrap_or(0) as usize;
            host.playbook_step(session, step, s("state"), s("note"))
        }
        "nebula_agents" => Ok(host.agents_text(session)),
        "nebula_board" => Ok(host.board_text(session)),
        "nebula_task" => host.task_put(session, args),
        "nebula_report" => host.task_report(session, args),
        "nebula_review" => host.task_verdict(session, args),
        "nebula_automation" => host.automation_put(session, s("name"), s("prompt"), args.get("schedule").unwrap_or(&Value::Null)),
        "nebula_env_request" => host.env_request(session, s("name"), s("reason"), s("link"), args.get("replace") == Some(&json!(true))),
        _ => Err(format!("no tool {name}")),
    };
    match r {
        Ok(t) => text(t, false),
        Err(e) => text(e, true),
    }
}

/// Which of the tools a mode's agents get ("": all of them)
fn tools_of(mode: &str) -> Value {
    let mut all = tools();
    if !matches!(mode, "" | "investigation") {
        // the Case is an investigation's
        all.as_array_mut().unwrap().retain(|t| !matches!(t["name"].as_str(), Some("nebula_catalog" | "nebula_catalog_put")));
    }
    if !matches!(mode, "" | "code" | "games") {
        all.as_array_mut().unwrap().retain(|t| !matches!(t["name"].as_str(), Some("nebula_board" | "nebula_task" | "nebula_report" | "nebula_review")));
    }
    all
}

/// Answers one JSON-RPC message; None for a notification (no id). `caller`: the session the address names, for an engine
/// that does not say in each call which session makes it (Claude Code)
pub fn handle(host: &dyn Host, msg: &Value, caller: &str, mode: &str) -> Option<Value> {
    let id = msg.get("id").cloned()?;
    let method = msg.get("method").and_then(Value::as_str).unwrap_or_default();
    let params = msg.get("params").cloned().unwrap_or_default();
    let result = match method {
        "initialize" => Ok(json!({
            "protocolVersion": params.get("protocolVersion").and_then(Value::as_str).unwrap_or("2025-06-18"),
            "capabilities": {"tools": {"listChanged": false}},
            "serverInfo": {"name": "nebula", "version": env!("CARGO_PKG_VERSION")},
            "instructions": "nebula is the examiner's workspace. Keep the examiner informed with nebula_live, record what stays true in the case catalog with nebula_catalog_put, and read the catalog and the other agents before duplicating their work."
        })),
        "ping" => Ok(json!({})),
        "tools/list" => Ok(json!({"tools": tools_of(mode)})),
        "tools/call" => {
            let name = params.get("name").and_then(Value::as_str).unwrap_or_default();
            let args = params.get("arguments").cloned().unwrap_or(json!({}));
            let session = params.pointer("/_meta").and_then(|m| m.get(SESSION_META)).and_then(Value::as_str).unwrap_or(caller);
            Ok(call(host, name, &args, session))
        }
        _ => Err(json!({"code": -32601, "message": format!("method not found: {method}")})),
    };
    Some(match result {
        Ok(r) => json!({"jsonrpc": "2.0", "id": id, "result": r}),
        Err(e) => json!({"jsonrpc": "2.0", "id": id, "error": e}),
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use parking_lot::Mutex;

    #[derive(Default)]
    struct Fake {
        calls: Mutex<Vec<String>>,
    }

    impl Host for Fake {
        fn live(&self, session: &str, text: &str, state: &str) -> Result<String, String> {
            self.calls.lock().push(format!("live {session} {text} {state}"));
            Ok("shown".into())
        }
        fn catalog_put(&self, session: &str, kind: &str, key: &str, fields: Map<String, Value>) -> Result<String, String> {
            self.calls.lock().push(format!("put {session} {kind} {key} {}", Value::Object(fields)));
            Ok("recorded".into())
        }
        fn catalog_text(&self, _session: &str, kind: Option<&str>) -> String {
            format!("catalog {kind:?}")
        }
        fn playbook_step(&self, _: &str, step: usize, state: &str, _: &str) -> Result<String, String> {
            if step == 0 {
                Err("no step 0".into())
            } else {
                Ok(format!("step {step} {state}"))
            }
        }
        fn agents_text(&self, session: &str) -> String {
            format!("agents but {session}")
        }
        fn automation_put(&self, session: &str, name: &str, _: &str, schedule: &Value) -> Result<String, String> {
            self.calls.lock().push(format!("automation {session} {name} {schedule}"));
            Ok("set up".into())
        }
        fn board_text(&self, _: &str) -> String {
            "empty".into()
        }
        fn task_put(&self, session: &str, card: &Value) -> Result<String, String> {
            Ok(format!("{session} {card}"))
        }
        fn task_report(&self, _: &str, _: &Value) -> Result<String, String> {
            Ok("reported".into())
        }
        fn task_verdict(&self, _: &str, _: &Value) -> Result<String, String> {
            Ok("recorded".into())
        }
        fn env_request(&self, session: &str, name: &str, reason: &str, _: &str, replace: bool) -> Result<String, String> {
            self.calls.lock().push(format!("env {session} {name} {reason} {replace}"));
            Ok("saved".into())
        }
    }

    fn call_tool(h: &Fake, name: &str, args: Value, session: Option<&str>) -> Value {
        let mut p = json!({"name": name, "arguments": args});
        if let Some(s) = session {
            p["_meta"] = json!({SESSION_META: s});
        }
        handle(h, &json!({"jsonrpc": "2.0", "id": 7, "method": "tools/call", "params": p}), "", "").unwrap()["result"].clone()
    }

    #[test]
    fn protocol() {
        let h = Fake::default();
        let init = handle(&h, &json!({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-03-26"}}), "", "").unwrap();
        assert_eq!(init["result"]["protocolVersion"], "2025-03-26");
        assert!(handle(&h, &json!({"jsonrpc": "2.0", "method": "notifications/initialized"}), "", "").is_none());
        let list = handle(&h, &json!({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}), "", "").unwrap();
        assert_eq!(list["result"]["tools"].as_array().unwrap().len(), 11, "live, catalog put, catalog, playbook step, automation, env request, agents, and the board's four");
        let code = handle(&h, &json!({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}), "", "code").unwrap();
        assert!(!code.to_string().contains("nebula_catalog") && code.to_string().contains("nebula_live") && code.to_string().contains("nebula_review"));
        let general = handle(&h, &json!({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}), "", "general").unwrap();
        assert!(!general.to_string().contains("nebula_review"));
        let bad = handle(&h, &json!({"jsonrpc": "2.0", "id": 3, "method": "nope"}), "", "").unwrap();
        assert_eq!(bad["error"]["code"], -32601);
    }

    #[test]
    fn the_address_names_the_caller() {
        let h = Fake::default();
        let msg = |meta: Value| json!({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "nebula_live", "arguments": {"text": "t", "state": "ok"}, "_meta": meta}});
        handle(&h, &msg(json!({})), "cc_1", "");
        handle(&h, &msg(json!({SESSION_META: "ses_2"})), "cc_1", "");
        assert_eq!(*h.calls.lock(), ["live cc_1 t ok", "live ses_2 t ok"]);
    }

    #[test]
    fn tools_need_the_session() {
        let h = Fake::default();
        let r = call_tool(&h, "nebula_live", json!({"text": "x", "state": "trying"}), None);
        assert_eq!(r["isError"], true);
        assert_eq!(call_tool(&h, "nebula_catalog", json!({"kind": "route"}), None)["content"][0]["text"], "catalog Some(\"route\")");
        let r = call_tool(&h, "nebula_live", json!({"text": "  refresh sem header ", "state": "failed"}), Some("ses_1"));
        assert_eq!(r["content"][0]["text"], "shown");
        assert_eq!(h.calls.lock()[0], "live ses_1 refresh sem header failed");
        assert_eq!(call_tool(&h, "nebula_catalog_put", json!({"kind": "route", "key": "k", "fields": "nope"}), Some("s"))["isError"], true);
        call_tool(&h, "nebula_catalog_put", json!({"kind": "route", "key": "k", "fields": {"path": "/a"}}), Some("s"));
        assert!(h.calls.lock()[1].starts_with("put s route k"));
        assert_eq!(call_tool(&h, "nebula_playbook_step", json!({"step": 0, "state": "done"}), Some("s"))["isError"], true);
        assert_eq!(call_tool(&h, "nebula_agents", json!({}), Some("s"))["content"][0]["text"], "agents but s");
        assert_eq!(call_tool(&h, "nope", json!({}), Some("s"))["isError"], true);
    }
}
