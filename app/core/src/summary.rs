//! The sidebar's text for an agent: what it is exploring or doing right now, and the attempts it made, written by the
//! agent's own model from the session's context (opencode's generate endpoint), after a step, at most once a minute.

use crate::state::Live;
use serde_json::Value;

pub const PROMPT: &str = r#"Write the status of this session for the examiner's sidebar. Answer with JSON only, no other text:
{"title": "...", "doing": "...", "live": [{"text": "...", "state": "trying|failed|ok|blocked"}]}
- title: two to four words naming what this session works on (like "Login refresh 401" or "APK signing key"), in the language the examiner writes in. No quotes, no trailing period.
- doing: two or three short sentences, in the language the examiner writes in, on what you are exploring or doing right now and what you found that matters. Concrete: name the endpoint, file, function, header or value. No preamble, no "I am an AI".
- live: up to four of your most recent attempts, newest first, each a short line in the same language, with its state.
If nothing happened yet, doing is one sentence on what you were asked to do."#;

pub struct Summary {
    pub doing: String,
    pub live: Vec<Live>,
    /// a short name for the session, for an agent opened without one
    pub title: Option<String>,
}

/// The summary in a model's answer: the JSON object in it, or, failing that, the text itself as `doing`
pub fn parse(answer: &str) -> Option<Summary> {
    let answer = answer.trim();
    if answer.is_empty() {
        return None;
    }
    let json = answer.find('{').zip(answer.rfind('}')).filter(|(a, b)| a < b).and_then(|(a, b)| serde_json::from_str::<Value>(&answer[a..=b]).ok());
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as f64).unwrap_or(0.0);
    match json {
        Some(v) => {
            let doing = v.get("doing").and_then(Value::as_str).unwrap_or_default().trim().to_string();
            if doing.is_empty() {
                return None;
            }
            let live = v
                .get("live")
                .and_then(Value::as_array)
                .map(|a| {
                    a.iter()
                        .take(4)
                        .filter_map(|x| {
                            let text = x.get("text").and_then(Value::as_str)?.trim();
                            let state = match x.get("state").and_then(Value::as_str).unwrap_or("trying") {
                                s @ ("trying" | "failed" | "ok" | "blocked") => s,
                                _ => "trying",
                            };
                            (!text.is_empty()).then(|| Live { text: text.to_string(), state: state.into(), time: now, source: "summary".into() })
                        })
                        .collect()
                })
                .unwrap_or_default();
            let title = v
                .get("title")
                .and_then(Value::as_str)
                .map(|t| t.trim().trim_matches(['"', '\'', '.', '`', '*']).trim().to_string())
                .filter(|t| !t.is_empty())
                .map(|t| clip(&t, 40));
            Some(Summary { doing: clip(&doing, 420), live, title })
        }
        None => {
            // a model that ignored the format: its first paragraph, as long as it is not JSON-looking noise
            let first = answer.split("\n\n").next().unwrap_or(answer).trim();
            (!first.starts_with('{') && !first.starts_with('[')).then(|| Summary { doing: clip(first, 420), live: vec![], title: None })
        }
    }
}

fn clip(s: &str, max: usize) -> String {
    if s.chars().count() <= max {
        s.to_string()
    } else {
        s.chars().take(max - 1).collect::<String>() + "…"
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn json_answer() {
        let Summary { doing, live, title } = parse("```json\n{\"title\": \"\\\"Refresh 401.\\\"\", \"doing\": \"Comparando o refresh.\", \"live\": [{\"text\": \"refresh sem header\", \"state\": \"failed\"}, {\"text\": \"x\", \"state\": \"weird\"}, {\"text\": \" \"}]}\n```").unwrap();
        assert_eq!(title.as_deref(), Some("Refresh 401"));
        assert_eq!(doing, "Comparando o refresh.");
        assert_eq!(live.len(), 2);
        assert_eq!(live[0].state, "failed");
        assert_eq!(live[1].state, "trying");
        assert_eq!(live[0].source, "summary");
    }

    #[test]
    fn plain_and_empty_answers() {
        assert_eq!(parse("Reading the manifest.\n\nMore.").unwrap().doing, "Reading the manifest.");
        assert!(parse("{\"doing\": \"x\"}").unwrap().title.is_none());
        assert!(parse("").is_none());
        assert!(parse("{\"doing\": \"\"}").is_none());
        assert!(parse("{not json").is_none());
        assert_eq!(parse(&"a".repeat(600)).unwrap().doing.chars().count(), 420);
    }
}
