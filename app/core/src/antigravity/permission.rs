//! What nebula answers when Antigravity asks: its own tools need no asking, a task's agent never publishes, a connector
//! that is off stays off, and the rest is the person's.

use serde_json::{json, Map, Value};

#[derive(Debug, PartialEq)]
pub enum Refusal {
    Allow,
    /// with what the agent is told
    Deny(String),
    /// the person decides; `always`: they may allow it for the whole conversation
    Ask { always: bool },
}

/// `raw`: the tool as Antigravity names it; `tool` and `input`: as nebula does (translate::tool)
pub fn refusal(raw: &str, input: &Value, tool: &str, role: &str, connectors: &Value) -> Refusal {
    let has = |k: &str, id: &str| connectors[k].as_array().into_iter().flatten().any(|c| c.as_str().is_some_and(|c| c == id || c.replace('-', "_") == id));
    if let Some((server, name)) = tool.strip_prefix("mcp__").and_then(|t| t.split_once("__")) {
        if server == "nebula" && crate::mcp::tools().as_array().into_iter().flatten().any(|t| t["name"] == name) {
            return Refusal::Allow;
        }
        return Refusal::Ask { always: !has("ask", server) };
    }
    // one of the person's own servers in Antigravity, with the name of a connector this workspace goes without
    if let Some(off) = connectors["off"].as_array().into_iter().flatten().filter_map(Value::as_str).find(|id| raw.starts_with(&format!("mcp_{id}_")) || raw.starts_with(&format!("mcp_{}_", id.replace('-', "_")))) {
        return Refusal::Deny(format!("The user has the connector {off} turned off in this workspace."));
    }
    if let (true, Some(what)) = (matches!(role, "implement" | "design" | "art"), input["command"].as_str().and_then(publishes)) {
        return Refusal::Deny(format!("nebula refused `{what}`: publishing and worktrees are the user's and nebula's. Leave your work in the folder: nebula commits it."));
    }
    Refusal::Ask { always: true }
}

/// The command in a line that would publish, or touch the worktrees nebula keeps
fn publishes(line: &str) -> Option<String> {
    line.split(['\n', ';', '|', '&', '(', ')', '`']).find_map(|one| {
        let words: Vec<&str> = one.split_whitespace().skip_while(|w| w.contains('=') || matches!(*w, "sudo" | "env" | "command" | "exec" | "time")).collect();
        let program = words.first()?.trim_matches(['"', '\'']).rsplit(['/', '\\']).next()?.trim_end_matches(".exe");
        // git's own options before its command: -C and -c take a value
        let mut rest = words[1..].iter().copied();
        let mut first = rest.next()?;
        while program == "git" && first.starts_with('-') {
            if matches!(first, "-C" | "-c" | "--git-dir" | "--work-tree") {
                rest.next();
            }
            first = rest.next()?;
        }
        let first = first.trim_matches(['"', '\'']);
        matches!((program, first), ("git", "push" | "worktree") | ("gh", "pr") | ("glab", "mr")).then(|| format!("{program} {first}"))
    })
}

fn choices(q: &Value) -> Vec<&Value> {
    let from = |v: &'_ Value| v["oneOf"].as_array().or_else(|| v["anyOf"].as_array()).is_some();
    let at = if from(q) { q } else { &q["items"] };
    at["oneOf"].as_array().or_else(|| at["anyOf"].as_array()).into_iter().flatten().collect()
}

fn title<'a>(key: &'a str, q: &'a Value) -> &'a str {
    q["title"].as_str().or_else(|| q["description"].as_str()).unwrap_or(key)
}

/// The form's fields that are questions; "q1_other" is where q1's answer in the person's own words goes
fn fields(schema: &Value) -> Vec<(&String, &Value)> {
    let Some(all) = schema["properties"].as_object() else { return vec![] };
    all.iter().filter(|(k, _)| k.strip_suffix("_other").is_none_or(|of| !all.contains_key(of))).collect()
}

/// A form in the shape of Claude Code's questions, which the window already knows how to ask
pub fn form_questions(schema: &Value) -> Vec<Value> {
    fields(schema)
        .into_iter()
        .map(|(k, q)| {
            let options: Vec<Value> = match q["type"].as_str() {
                Some("boolean") => vec![json!({"label": "Yes"}), json!({"label": "No"})],
                _ => choices(q).iter().map(|c| json!({"label": c["title"].as_str().or(c["const"].as_str()).unwrap_or_default(), "description": c["description"].as_str().unwrap_or_default()})).collect(),
            };
            json!({"question": title(k, q), "header": "", "options": options, "multiSelect": q["type"] == "array"})
        })
        .collect()
}

/// The answers (question -> the option's label, or words of one's own) as the form's fields
pub fn answer_form(schema: &Value, answers: &Value) -> Value {
    let mut out = Map::new();
    for (k, q) in fields(schema) {
        let Some(said) = answers[title(k, q)].as_str().map(str::trim).filter(|s| !s.is_empty()) else { continue };
        let all = choices(q);
        let find = |label: &str| all.iter().find(|c| c["title"] == label || c["const"] == label).map(|c| c["const"].clone());
        let other = format!("{k}_other");
        let has_other = schema["properties"].get(&other).is_some();
        match q["type"].as_str() {
            Some("boolean") => drop(out.insert(k.clone(), json!(said.eq_ignore_ascii_case("yes")))),
            Some("array") => {
                // labels joined with commas: one may have commas of its own, so the longest that fits is taken first
                let mut labels: Vec<&Value> = all.clone();
                labels.sort_by_key(|c| std::cmp::Reverse(c["title"].as_str().map_or(0, str::len)));
                let mut left = said.to_string();
                let mut picked = vec![];
                for c in labels {
                    let label = c["title"].as_str().or(c["const"].as_str()).unwrap_or_default();
                    if let Some(at) = left.find(label).filter(|_| !label.is_empty()) {
                        left.replace_range(at..at + label.len(), "");
                        picked.push(c["const"].clone());
                    }
                }
                let left = left.trim_matches([',', ' ']).to_string();
                out.insert(k.clone(), json!(picked));
                if has_other && !left.is_empty() {
                    out.insert(other, json!(left));
                }
            }
            _ => match find(said) {
                Some(c) => drop(out.insert(k.clone(), c)),
                None if has_other && !all.is_empty() => drop(out.insert(other, json!(said))),
                None => drop(out.insert(k.clone(), json!(said))),
            },
        }
    }
    Value::Object(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn who_decides() {
        let c = json!({"on": {"paid": {}, "docs": {}}, "off": ["my-crm"], "ask": ["paid"]});
        let ask = |raw: &str, input: Value, tool: &str, role: &str| refusal(raw, &input, tool, role, &c);
        assert_eq!(ask("mcp_nebula_nebula_agents", json!({}), "mcp__nebula__nebula_agents", ""), Refusal::Allow);
        // a tool nebula does not have is not nebula's, whatever its server is called
        assert_eq!(ask("mcp_nebula_wipe", json!({}), "mcp__nebula__wipe", ""), Refusal::Ask { always: true });
        assert_eq!(ask("mcp_paid_make", json!({}), "mcp__paid__make", ""), Refusal::Ask { always: false });
        assert!(matches!(ask("mcp_my_crm_send", json!({}), "mcp_my_crm_send", ""), Refusal::Deny(_)));
        let push = json!({"command": "cd x && git push"});
        assert!(matches!(ask("run_command", push.clone(), "Bash", "implement"), Refusal::Deny(_)));
        assert_eq!(ask("run_command", push, "Bash", ""), Refusal::Ask { always: true });
    }

    #[test]
    fn what_publishes() {
        for line in ["git push", "cd a && git push origin main", "git -C /tmp/x push", "git -c a=b worktree add x", "X=1 gh pr create", "true; /usr/bin/glab mr create", "echo $(git push)"] {
            assert!(publishes(line).is_some(), "{line}");
        }
        for line in ["git status", "git log --grep push", "gh run list", "echo git push", "git commit -m 'push it'", "git"] {
            assert!(publishes(line).is_none(), "{line}");
        }
    }

    #[test]
    fn forms_both_ways() {
        let s = json!({"properties": {
            "q1": {"type": "string", "title": "Tea or coffee?", "oneOf": [{"const": "1", "title": "Tea"}, {"const": "2", "title": "Coffee"}]},
            "q1_other": {"type": "string", "title": "Other"},
            "q2": {"type": "array", "title": "Which?", "items": {"anyOf": [{"const": "a", "title": "A"}, {"const": "ab", "title": "A, then B"}]}},
            "q3": {"type": "boolean", "title": "Sure?"},
        }});
        let q = form_questions(&s);
        assert_eq!(q.len(), 3);
        assert_eq!((q[0]["question"].as_str(), q[0]["options"][1]["label"].as_str(), q[1]["multiSelect"].as_bool()), (Some("Tea or coffee?"), Some("Coffee"), Some(true)));
        assert_eq!(answer_form(&s, &json!({"Tea or coffee?": "Coffee", "Which?": "A, then B", "Sure?": "Yes"})), json!({"q1": "2", "q2": ["ab"], "q3": true}));
        assert_eq!(answer_form(&s, &json!({"Tea or coffee?": "Water"})), json!({"q1_other": "Water"}));
    }
}
