//! The protocol's updates told in the events the core already reads (crate::timeline), with the tools and their fields
//! named as Claude Code names them: one window shows every engine's work the same way.

use serde_json::{json, Map, Value};
use std::collections::HashMap;

/// A tool call's name and input, as nebula knows them. `servers`: the MCP servers nebula gave the session.
pub fn tool(u: &Value, servers: &[String]) -> (String, Value) {
    let raw = u["name"].as_str().or_else(|| u["title"].as_str()).unwrap_or("tool");
    let args = if u["args"].is_object() { &u["args"] } else { &u["rawInput"] };
    let get = |k: &str| args[k].as_str().unwrap_or_default();
    let named = |pairs: &[(&str, &str)]| Value::Object(pairs.iter().filter(|(_, v)| !v.is_empty()).map(|(k, v)| (k.to_string(), json!(v))).collect::<Map<_, _>>());
    match raw {
        "run_command" => return ("Bash".into(), named(&[("command", get("CommandLine")), ("description", get("toolSummary"))])),
        "write_file" => return ("Write".into(), json!({"file_path": get("Path"), "content": get("Content")})),
        "read_file" => return ("Read".into(), named(&[("file_path", get("Path"))])),
        "edit_file" => {
            // as it asked for it, else as the change it made
            let made = u["content"].as_array().into_iter().flatten().find(|c| c["type"] == "diff");
            let (old, new) = match (args["Target"].as_str(), made) {
                (Some(t), _) => (t, get("Replacement")),
                (None, Some(d)) => (d["oldText"].as_str().unwrap_or_default(), d["newText"].as_str().unwrap_or_default()),
                _ => ("", get("Replacement")),
            };
            return ("Edit".into(), json!({"file_path": get("Path"), "old_string": old, "new_string": new}));
        }
        "invoke_subagent" => return ("Agent".into(), named(&[("description", get("Role")), ("subagent_type", get("TypeName")), ("prompt", get("Prompt"))])),
        _ => {}
    }
    let mut input = args.clone();
    if let Some(o) = input.as_object_mut() {
        o.remove("toolSummary");
    }
    for s in servers {
        for s2 in [s.clone(), s.replace('-', "_")] {
            if let Some(t) = raw.strip_prefix(&format!("mcp_{s2}_")) {
                return (format!("mcp__{s}__{t}"), input);
            }
        }
    }
    (raw.to_string(), input)
}

/// What a call gave back, as the core takes it. A command's output comes with a few words about it around.
fn content(u: &Value) -> Vec<Value> {
    if let Some(out) = u.pointer("/rawOutput/output").and_then(Value::as_str) {
        let code = u.pointer("/rawOutput/exit_code").and_then(Value::as_i64);
        let text = match out.split_once("Command output:\n") {
            Some((head, body)) if head.starts_with("Command exited with code") => match code {
                Some(0) | None => body.to_string(),
                Some(c) => format!("{}\n(exit code {c})", body.trim_end()),
            },
            _ => out.to_string(),
        };
        return vec![json!({"type": "text", "text": text.replace("\r\n", "\n")})];
    }
    u["content"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|c| match c.pointer("/content/type").and_then(Value::as_str) {
            Some("text") => Some(json!({"type": "text", "text": c.pointer("/content/text")})),
            Some(other) => Some(json!({"type": "file", "name": other})),
            None => None,
        })
        .collect()
}

fn failed(u: &Value) -> Value {
    let said = content(u).iter().filter_map(|c| c["text"].as_str()).collect::<Vec<_>>().join("\n");
    json!({"message": if said.trim().is_empty() { "It was refused, or it failed without saying why" } else { said.as_str() }})
}

struct Open {
    kind: &'static str,
    message: String,
    ordinal: usize,
    text: String,
}

/// Follows one session's updates
pub struct Translator {
    session: String,
    open: Option<Open>,
    /// numbers the blocks of text: a step may have several
    blocks: usize,
    /// calls told, and whether they ended
    calls: HashMap<String, bool>,
}

impl Translator {
    pub fn new(session: &str) -> Translator {
        Translator { session: session.into(), open: None, blocks: 0, calls: HashMap::new() }
    }

    fn close(&mut self, out: &mut Vec<Value>) {
        if let Some(o) = self.open.take() {
            out.push(json!({"type": format!("session.{}.ended", o.kind), "data": {"sessionID": self.session, "assistantMessageID": o.message, "ordinal": o.ordinal, "text": o.text}}));
        }
    }

    pub fn on(&mut self, u: &Value, servers: &[String]) -> Vec<Value> {
        let mut out = vec![];
        let kind = match u["sessionUpdate"].as_str().unwrap_or_default() {
            "agent_message_chunk" => "text",
            "agent_thought_chunk" => "reasoning",
            "tool_call" | "tool_call_update" => {
                self.close(&mut out);
                self.call(u, servers, &mut out);
                return out;
            }
            _ => return out,
        };
        let delta = u.pointer("/content/text").and_then(Value::as_str).unwrap_or_default();
        if delta.is_empty() {
            return out;
        }
        let message = u["messageId"].as_str().unwrap_or("turn");
        if !self.open.as_ref().is_some_and(|o| o.kind == kind && o.message == message) {
            self.close(&mut out);
            self.blocks += 1;
            self.open = Some(Open { kind, message: message.into(), ordinal: self.blocks, text: String::new() });
            if kind == "text" {
                out.push(json!({"type": "session.text.started", "data": {"sessionID": self.session, "assistantMessageID": message, "ordinal": self.blocks}}));
            }
        }
        if let Some(o) = &mut self.open {
            o.text.push_str(delta);
            out.push(json!({"type": format!("session.{kind}.delta"), "data": {"sessionID": self.session, "assistantMessageID": message, "ordinal": o.ordinal, "delta": delta}}));
        }
        out
    }

    fn call(&mut self, u: &Value, servers: &[String], out: &mut Vec<Value>) {
        let Some(id) = u["toolCallId"].as_str() else { return };
        let status = u["status"].as_str().unwrap_or_default();
        if self.calls.get(id) == Some(&true) {
            return;
        }
        // an update may name nothing: what it is was told before
        if !self.calls.contains_key(id) {
            let (name, input) = tool(u, servers);
            out.push(json!({"type": "session.tool.input.started", "data": {"sessionID": self.session, "id": id, "name": name}}));
            out.push(json!({"type": "session.tool.called", "data": {"sessionID": self.session, "id": id, "input": input}}));
            self.calls.insert(id.into(), false);
        }
        match status {
            "completed" => out.push(json!({"type": "session.tool.success", "data": {"sessionID": self.session, "id": id, "content": content(u)}})),
            "failed" => out.push(json!({"type": "session.tool.failed", "data": {"sessionID": self.session, "id": id, "content": content(u), "error": failed(u)}})),
            _ => return,
        }
        self.calls.insert(id.into(), true);
    }

    /// The turn is over: what was being said is said, and a call with no answer has none coming
    pub fn settle(&mut self) -> Vec<Value> {
        let mut out = vec![];
        self.close(&mut out);
        for (id, _) in std::mem::take(&mut self.calls).into_iter().filter(|(_, ended)| !ended) {
            out.push(json!({"type": "session.tool.failed", "data": {"sessionID": self.session, "id": id, "content": [], "error": {"message": "The turn ended first"}}}));
        }
        out
    }
}

/// The notes nebula put before a message are not what the person said
fn said(text: &str) -> String {
    let mut out = String::new();
    let mut rest = text;
    while let Some((before, after)) = rest.split_once("<context from=\"nebula\">") {
        out.push_str(before);
        rest = after.split_once("</context>").map(|(_, r)| r).unwrap_or_default();
    }
    out.push_str(rest);
    out.trim().to_string()
}

/// A conversation told again, in the shape of opencode's messages, for Timeline::from_messages
pub fn stored(past: &[Value]) -> Vec<Value> {
    let mut out: Vec<Value> = vec![];
    // which kind of update the last message came from: the parts of one message come one after the other
    let mut last = "";
    for u in past {
        let kind = u["sessionUpdate"].as_str().unwrap_or_default();
        let id = format!("ag-{}", out.len());
        let text = u.pointer("/content/text").and_then(Value::as_str).unwrap_or_default();
        match kind {
            "user_message_chunk" => {
                if last != kind {
                    out.push(json!({"id": id, "type": "user", "text": "", "files": [], "time": {}}));
                }
                let m = out.last_mut().expect("just pushed");
                if u.pointer("/content/type").is_some_and(|t| t == "image") {
                    let file = json!({"name": "image", "mime": u.pointer("/content/mimeType"), "data": u.pointer("/content/data")});
                    m["files"].as_array_mut().expect("a list").push(file);
                } else {
                    m["text"] = json!(format!("{}{text}", m["text"].as_str().unwrap_or_default()));
                }
            }
            "agent_message_chunk" | "agent_thought_chunk" => {
                let of = if kind == "agent_message_chunk" { "text" } else { "reasoning" };
                let joined = last == kind && out.last().is_some_and(|m| m["step"] == u["messageId"]);
                if joined {
                    let c = &mut out.last_mut().expect("there is one")["content"][0];
                    c["text"] = json!(format!("{}{text}", c["text"].as_str().unwrap_or_default()));
                } else {
                    out.push(json!({"id": id, "type": "assistant", "step": u["messageId"], "content": [{"type": of, "text": text}], "time": {}}));
                }
            }
            "tool_call" | "tool_call_update" => {
                let call = &u["toolCallId"];
                let done = u["status"] == "completed";
                let mut state = json!({"status": if done { "completed" } else { "error" }, "content": content(u)});
                if !done {
                    state["error"] = if u["status"] == "failed" { failed(u) } else { json!({"message": "It has no result: the session ended first"}) };
                }
                let known = out.iter_mut().rev().find(|m| m.pointer("/content/0/id") == Some(call));
                if let Some(m) = known {
                    state["input"] = m["content"][0]["state"]["input"].take();
                    m["content"][0]["state"] = state;
                } else {
                    // the servers of that time are not known: nebula's own is
                    let (name, input) = tool(u, &["nebula".into()]);
                    state["input"] = input;
                    out.push(json!({"id": id, "type": "assistant", "content": [{"type": "tool", "id": call, "name": name, "state": state, "time": {}}], "time": {}}));
                }
            }
            _ => continue,
        }
        last = kind;
    }
    for m in out.iter_mut().filter(|m| m["type"] == "user") {
        m["text"] = json!(said(m["text"].as_str().unwrap_or_default()));
    }
    out.retain(|m| m["type"] != "user" || m["text"] != "" || m["files"].as_array().is_some_and(|f| !f.is_empty()));
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::timeline::Timeline;

    fn run(status: &str, extra: Value) -> Value {
        let mut u = json!({"sessionUpdate": "tool_call_update", "toolCallId": "c1", "name": "run_command", "args": {"CommandLine": "ls", "WaitMsBeforeAsync": 5000, "toolSummary": "List"}, "status": status});
        u.as_object_mut().unwrap().extend(extra.as_object().unwrap().clone());
        u
    }

    #[test]
    fn a_turn_in_the_timeline() {
        let mut t = Translator::new("ag_1");
        let mut line = Timeline::default();
        let chunk = |k: &str, id: &str, s: &str| json!({"sessionUpdate": k, "messageId": id, "content": {"type": "text", "text": s}});
        let output = json!({"rawOutput": {"output": "Command exited with code 0.\n\nCommand output:\na.txt\r\n", "exit_code": 0}});
        let mut all = vec![];
        for u in [chunk("agent_thought_chunk", "step-1", "Hm"), run("in_progress", json!({})), run("pending", json!({})), run("completed", output.clone()), run("completed", output), chunk("agent_message_chunk", "step-2", "There is "), chunk("agent_message_chunk", "step-2", "a.txt")] {
            all.extend(t.on(&u, &[]));
        }
        all.extend(t.settle());
        assert_eq!(all.iter().filter(|e| e["type"] == "session.tool.success").count(), 1);
        for e in &all {
            line.apply(e);
        }
        let kinds: Vec<(&str, &str)> = line.items.iter().map(|i| (i.kind.as_str(), i.text.as_str())).collect();
        assert_eq!(kinds, [("reasoning", "Hm"), ("tool", ""), ("text", "There is a.txt")]);
        assert_eq!((line.items[1].name.as_deref(), line.items[1].output.as_deref().map(str::trim), line.items[1].status.as_deref()), (Some("Bash"), Some("a.txt"), Some("completed")));
    }

    #[test]
    fn a_call_left_open_is_closed() {
        let mut t = Translator::new("ag_1");
        t.on(&run("in_progress", json!({})), &[]);
        let e = t.settle();
        assert_eq!((e.len(), e[0]["type"].as_str()), (1, Some("session.tool.failed")));
        assert!(t.settle().is_empty());
    }

    #[test]
    fn names_nebula_knows() {
        let servers = ["nebula".to_string(), "my-docs".to_string()];
        let name = |n: &str| tool(&json!({"name": n, "args": {"a": 1, "toolSummary": "x"}}), &servers);
        assert_eq!(name("mcp_nebula_nebula_agents"), ("mcp__nebula__nebula_agents".into(), json!({"a": 1})));
        assert_eq!(name("mcp_my_docs_find").0, "mcp__my-docs__find");
        assert_eq!(name("search_web").0, "search_web");
        let (n, i) = tool(&json!({"name": "edit_file", "args": {"Path": "/a", "Target": "x", "Replacement": "y"}}), &[]);
        assert_eq!((n.as_str(), i), ("Edit", json!({"file_path": "/a", "old_string": "x", "new_string": "y"})));
    }

    #[test]
    fn a_conversation_told_again() {
        let user = |s: &str| json!({"sessionUpdate": "user_message_chunk", "content": {"type": "text", "text": s}});
        let mut done = run("completed", json!({"rawOutput": {"output": "Command exited with code 2.\n\nCommand output:\nno\n", "exit_code": 2}}));
        done["sessionUpdate"] = json!("tool_call");
        let past = [
            user("<context from=\"nebula\">\nthe case\n</context>\n"),
            user("Look at it"),
            done,
            json!({"sessionUpdate": "agent_message_chunk", "messageId": "step-3", "content": {"type": "text", "text": "It fails."}}),
            json!({"sessionUpdate": "usage_update", "used": 10, "size": 100}),
            user("<context from=\"nebula\">\nnebula refused x\n</context>"),
        ];
        let line = Timeline::from_messages(&stored(&past));
        let kinds: Vec<(&str, &str)> = line.items.iter().map(|i| (i.kind.as_str(), i.text.as_str())).collect();
        assert_eq!(kinds, [("user", "Look at it"), ("tool", ""), ("text", "It fails.")]);
        assert_eq!(line.items[1].output.as_deref(), Some("no\n(exit code 2)"));
    }
}
