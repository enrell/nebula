//! An agent's conversation as the UI shows it: the examiner's messages, the agent's text and reasoning, each tool call
//! with what it was given and what came back, context added from elsewhere. Built from a session's stored messages,
//! then kept current from the server's events, which arrive in small pieces (text deltas, tool input, tool results).

use serde::Serialize;
use serde_json::{json, Value};
use std::collections::HashMap;

/// The most of a tool's output the timeline keeps; the rest is a click away in opencode's own session
pub const OUTPUT_LIMIT: usize = 12_000;

#[derive(Debug, Clone, Serialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct Item {
    pub id: String,
    /// user | text | reasoning | tool | context | skill | shell | error | notice
    pub kind: String,
    pub time: f64,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub text: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    /// for a tool or a shell command: streaming | running | completed | error
    #[serde(skip_serializing_if = "Option::is_none")]
    pub status: Option<String>,
    /// a tool's one-line description: the command, the file, the pattern, the URL
    #[serde(skip_serializing_if = "Option::is_none")]
    pub title: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub input: Option<Value>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub output: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
    #[serde(skip_serializing_if = "is_false")]
    pub streaming: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub ended: Option<f64>,
    /// for a subagent call: the session it started
    #[serde(skip_serializing_if = "Option::is_none")]
    pub child: Option<String>,
    /// what came with a message: files, folders, images (see `attachment`)
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub files: Vec<Value>,
}

/// The largest image kept in the timeline to show it (base64): bigger ones show by name only
const IMAGE_SHOWN: usize = 3_000_000;

/// A file sent with a message, as the timeline shows it: its name and type, where it came from, and a small image itself
pub fn attachment(f: &Value) -> Value {
    let mime = f.get("mime").and_then(Value::as_str).unwrap_or_default();
    let uri = f.pointer("/source/uri").or_else(|| f.get("uri")).and_then(Value::as_str).unwrap_or_default();
    let name = f.get("name").and_then(Value::as_str).map(str::to_string).unwrap_or_else(|| uri.rsplit(['/', '\\']).next().unwrap_or("file").to_string());
    let mut out = json!({ "name": name, "mime": mime });
    if uri.starts_with("file:") {
        out["uri"] = json!(uri);
    }
    let data = f.get("data").and_then(Value::as_str).unwrap_or_default();
    if mime.starts_with("image/") && !data.is_empty() && data.len() <= IMAGE_SHOWN {
        out["image"] = json!(format!("data:{mime};base64,{data}"));
    } else if uri.starts_with("data:image/") && uri.len() <= IMAGE_SHOWN {
        out["image"] = json!(uri);
        out["mime"] = json!(uri[5..].split(';').next().unwrap_or_default());
    }
    out
}

fn attachments(v: &Value) -> Vec<Value> {
    v.get("files").and_then(Value::as_array).map(|a| a.iter().map(attachment).collect()).unwrap_or_default()
}

/// What the person wrote about the images of a message, for the agent to read after its text: one block for each,
/// numbered as the images go (`notes`: the image's number from 1, its name, the comment)
pub fn with_comments(text: &str, notes: &[(usize, String, String)]) -> String {
    let mut out = text.to_string();
    for (n, name, note) in notes {
        let name: String = name.chars().filter(|c| !matches!(c, '"' | '<' | '>' | '\n')).collect();
        out.push_str(&format!("\n\n<image-comment image=\"{n}\" name=\"{name}\">\n{}\n</image-comment>", note.trim().replace("</image-comment>", "")));
    }
    out.trim_start().to_string()
}

/// The way back, for the conversation: the text as it was written, and each comment with its image
fn take_comments(it: &mut Item) {
    while let Some(at) = it.text.rfind("<image-comment image=\"") {
        let block = &it.text[at..];
        let Some((head, rest)) = block.split_once(">\n") else { break };
        let Some(note) = rest.trim_end().strip_suffix("</image-comment>") else { break };
        let n: usize = head["<image-comment image=\"".len()..].split('"').next().and_then(|n| n.parse().ok()).unwrap_or(0);
        let Some(f) = it.files.iter_mut().filter(|f| f["mime"].as_str().is_some_and(|m| m.starts_with("image/"))).nth(n.wrapping_sub(1)) else { break };
        f["comment"] = json!(note.trim_end());
        it.text = it.text[..at].trim_end().to_string();
    }
}

/// The child session a subagent call started or spoke to: its input's sessionID, or the one its output names
pub fn subagent_child(name: &str, input: Option<&Value>, output: Option<&str>) -> Option<String> {
    if !matches!(name, "subagent" | "task") {
        return None;
    }
    if let Some(id) = input.and_then(|i| i.get("sessionID").or_else(|| i.get("session_id"))).and_then(Value::as_str) {
        return Some(id.to_string());
    }
    let out = output?;
    let at = out.find("ses_")?;
    let id: String = out[at..].chars().take_while(|c| c.is_ascii_alphanumeric() || *c == '_').collect();
    (id.len() > 8).then_some(id)
}

fn is_false(b: &bool) -> bool {
    !*b
}

/// A change the UI applies: a whole item (new or changed), or text appended to one
#[derive(Debug, Clone, Serialize, PartialEq)]
#[serde(tag = "op", rename_all = "camelCase")]
pub enum Change {
    Upsert { item: Item },
    Append { id: String, text: String },
}

#[derive(Debug, Default, Clone)]
pub struct Timeline {
    pub items: Vec<Item>,
    index: HashMap<String, usize>,
}

fn s(v: &Value, k: &str) -> String {
    v.get(k).and_then(Value::as_str).unwrap_or_default().to_string()
}

fn now_ms() -> f64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as f64).unwrap_or(0.0)
}

fn created(v: &Value) -> f64 {
    v.pointer("/time/created").and_then(Value::as_f64).unwrap_or_else(now_ms)
}

fn clip(mut t: String) -> String {
    if t.len() > OUTPUT_LIMIT {
        let mut cut = OUTPUT_LIMIT;
        while !t.is_char_boundary(cut) {
            cut -= 1;
        }
        let rest = t.len() - cut;
        t.truncate(cut);
        t.push_str(&format!("\n… {rest} more bytes"));
    }
    t
}

/// A tool result's content (a list of text and file parts) as text
fn content_text(v: Option<&Value>) -> Option<String> {
    let parts = v?.as_array()?;
    let text: Vec<String> = parts
        .iter()
        .map(|p| match p.get("type").and_then(Value::as_str) {
            Some("text") => s(p, "text"),
            _ => format!("[{}]", p.get("name").or_else(|| p.get("uri")).and_then(Value::as_str).unwrap_or("file")),
        })
        .collect();
    Some(clip(text.join("\n")))
}

/// What a tool call is about, in one line, from its input
pub fn tool_title(name: &str, input: &Value) -> String {
    let pick = |keys: &[&str]| keys.iter().find_map(|k| input.get(*k).and_then(Value::as_str)).map(str::to_string);
    let base = name.rsplit(['_', '.']).next().unwrap_or(name).to_lowercase();
    let t = match base.as_str() {
        "bash" | "shell" | "exec" => pick(&["command", "cmd"]),
        "read" | "write" | "edit" | "patch" | "view" | "multiedit" => pick(&["filePath", "file_path", "path", "file"]),
        "grep" | "glob" | "search" | "find" => pick(&["pattern", "query", "glob"]).map(|p| match pick(&["path", "include"]) {
            Some(w) => format!("{p}  in {w}"),
            None => p,
        }),
        "webfetch" | "fetch" => pick(&["url"]),
        "websearch" => pick(&["query"]),
        "task" | "agent" => pick(&["description", "prompt"]),
        // opencode's Code Mode: the code that calls the tools; its first line that does something
        "execute" | "code" => input.get("code").or_else(|| input.get("script")).and_then(Value::as_str).map(|c| {
            c.lines().map(str::trim).find(|l| !l.is_empty() && !l.starts_with("//") && !l.starts_with('#')).unwrap_or_default().to_string()
        }),
        "todowrite" | "todo" => Some("to-do list".into()),
        // a server that offers its tools through one: which of them it is
        "tool" if input.get("tool_name").is_some() => pick(&["tool_name"]).map(|t| match pick(&["toolset_name"]) {
            Some(set) => format!("{}.{t}", set.rsplit('.').next().unwrap_or(&set)),
            None => t,
        }),
        _ => None,
    };
    let t = t.or_else(|| pick(&["command", "filePath", "path", "url", "query", "pattern", "description", "text", "method"])).unwrap_or_default();
    let line = t.lines().next().unwrap_or_default().trim().to_string();
    if line.chars().count() > 160 {
        line.chars().take(159).collect::<String>() + "…"
    } else {
        line
    }
}

impl Timeline {
    fn put(&mut self, item: Item) -> Change {
        match self.index.get(&item.id) {
            Some(&i) => self.items[i] = item.clone(),
            None => {
                self.index.insert(item.id.clone(), self.items.len());
                self.items.push(item.clone());
            }
        }
        Change::Upsert { item }
    }

    fn get_mut(&mut self, id: &str) -> Option<&mut Item> {
        self.index.get(id).copied().map(move |i| &mut self.items[i])
    }

    fn upsert_with(&mut self, id: &str, make: impl FnOnce() -> Item, edit: impl FnOnce(&mut Item)) -> Change {
        if self.get_mut(id).is_none() {
            let it = make();
            self.index.insert(it.id.clone(), self.items.len());
            self.items.push(it);
        }
        let it = self.get_mut(id).expect("just inserted");
        edit(it);
        Change::Upsert { item: it.clone() }
    }

    /// A message that was not sent after all
    pub fn remove(&mut self, id: &str) {
        self.items.retain(|i| i.id != id);
        self.index = self.items.iter().enumerate().map(|(n, i)| (i.id.clone(), n)).collect();
    }

    /// Marks a message as waiting for the agent to take it
    pub fn queue(&mut self, id: &str) -> Option<Change> {
        let it = self.get_mut(id)?;
        it.status = Some("queued".into());
        Some(Change::Upsert { item: it.clone() })
    }

    /// The agent took everything that waited for it
    pub fn deliver_all(&mut self) -> Vec<Change> {
        let waiting = self.items.iter_mut().filter(|i| i.kind == "user" && i.status.as_deref() == Some("queued"));
        waiting
            .map(|it| {
                it.status = None;
                Change::Upsert { item: it.clone() }
            })
            .collect()
    }

    /// The timeline of a session's stored messages
    pub fn from_messages(messages: &[Value]) -> Timeline {
        let mut t = Timeline::default();
        for m in messages {
            t.add_message(m);
        }
        for it in t.items.iter_mut().filter(|i| i.kind == "tool" && i.child.is_none()) {
            it.child = subagent_child(it.name.as_deref().unwrap_or_default(), it.input.as_ref(), it.output.as_deref());
        }
        t
    }

    /// Calls stored as running that nothing waits for any more. opencode goes on with one step at a time, so only the
    /// last one's can still run, and only while the session works; an opencode that closed in the middle of a command
    /// leaves it stored as running for good.
    pub fn settle_stored(&mut self, messages: &[Value], working: bool) {
        let last = messages.iter().rev().find(|m| m.get("type").and_then(Value::as_str) == Some("assistant")).filter(|_| working);
        let content = last.and_then(|m| m.get("content")).and_then(Value::as_array);
        let live: Vec<String> = content.map(|c| c.iter().map(|x| s(x, "id")).collect()).unwrap_or_default();
        self.settle(&live, None);
    }

    /// The calls still running, but for these, were interrupted
    fn settle(&mut self, live: &[String], ended: Option<f64>) -> Vec<Change> {
        let over = |i: &&mut Item| i.kind == "tool" && matches!(i.status.as_deref(), Some("running" | "streaming" | "pending")) && !live.contains(&i.id);
        self.items
            .iter_mut()
            .filter(over)
            .map(|it| {
                it.status = Some("error".into());
                it.error = Some("Interrupted before it ended".into());
                it.ended = ended;
                Change::Upsert { item: it.clone() }
            })
            .collect()
    }

    fn add_message(&mut self, m: &Value) {
        let id = s(m, "id");
        let time = created(m);
        let base = |kind: &str| Item { id: id.clone(), kind: kind.into(), time, ..Default::default() };
        match m.get("type").and_then(Value::as_str).unwrap_or_default() {
            "user" => {
                let mut it = base("user");
                it.text = s(m, "text");
                it.files = attachments(m);
                let skills: Vec<String> = m.get("skills").and_then(Value::as_array).map(|a| a.iter().map(|x| s(x, "name")).filter(|x| !x.is_empty()).collect()).unwrap_or_default();
                if !skills.is_empty() {
                    it.name = Some(skills.join(", "));
                }
                take_comments(&mut it);
                self.put(it);
            }
            "synthetic" | "system" => {
                let mut it = base("context");
                it.text = s(m, "text");
                it.name = m.get("description").and_then(Value::as_str).map(str::to_string);
                self.put(it);
            }
            // the session was moved to another folder: its tools work there from then on
            "location-switched" => {
                let mut it = base("context");
                let to = m.pointer("/location/directory").and_then(Value::as_str).unwrap_or_default();
                let from = m.pointer("/previous/location/directory").and_then(Value::as_str).unwrap_or_default();
                it.text = if from.is_empty() { format!("Moved to {to}") } else { format!("Moved from {from} to {to}") };
                it.name = Some("moved to another folder".into());
                self.put(it);
            }
            "skill" => {
                let mut it = base("skill");
                it.name = Some(s(m, "name"));
                self.put(it);
            }
            "shell" => {
                let mut it = base("shell");
                it.title = Some(s(m, "command"));
                it.status = Some(s(m, "status"));
                it.output = m.pointer("/output/output").and_then(Value::as_str).map(|o| clip(o.to_string()));
                self.put(it);
            }
            "assistant" => {
                for (n, c) in m.get("content").and_then(Value::as_array).cloned().unwrap_or_default().iter().enumerate() {
                    match c.get("type").and_then(Value::as_str).unwrap_or_default() {
                        "text" => {
                            let mut it = base("text");
                            it.id = format!("{id}:t{n}");
                            it.text = s(c, "text");
                            self.put(it);
                        }
                        "reasoning" => {
                            let mut it = base("reasoning");
                            it.id = format!("{id}:r{n}");
                            it.text = s(c, "text");
                            self.put(it);
                        }
                        "tool" => {
                            let state = c.get("state").cloned().unwrap_or_default();
                            let input = state.get("input").cloned().unwrap_or(Value::Null);
                            let name = s(c, "name");
                            let mut it = base("tool");
                            it.id = s(c, "id");
                            it.time = c.pointer("/time/created").and_then(Value::as_f64).unwrap_or(time);
                            it.ended = c.pointer("/time/completed").and_then(Value::as_f64);
                            it.title = Some(tool_title(&name, &input));
                            it.name = Some(name);
                            it.status = Some(s(&state, "status"));
                            it.output = content_text(state.get("content"));
                            it.child = c.get("child").and_then(Value::as_str).map(str::to_string);
                            it.error = state.pointer("/error/message").and_then(Value::as_str).map(str::to_string);
                            it.input = Some(input);
                            self.put(it);
                        }
                        _ => {}
                    }
                }
                if let Some(e) = m.pointer("/error/message").and_then(Value::as_str) {
                    let mut it = base("error");
                    it.id = format!("{id}:error");
                    it.text = e.to_string();
                    self.put(it);
                }
            }
            "compaction" => {
                let mut it = base("notice");
                it.text = "The conversation was compacted to fit the model's context".into();
                self.put(it);
            }
            "agent-switched" => {
                let mut it = base("notice");
                it.text = format!("Agent switched to {}", s(m, "agent"));
                self.put(it);
            }
            "model-switched" => {
                let mut it = base("notice");
                it.text = format!("Model switched to {}", m.pointer("/model/id").and_then(Value::as_str).unwrap_or_default());
                self.put(it);
            }
            _ => {}
        }
    }

    /// Applies one server event (already known to be this session's); returns what changed
    pub fn apply(&mut self, ev: &Value) -> Vec<Change> {
        let ty = ev.get("type").and_then(Value::as_str).unwrap_or_default();
        let d = ev.get("data").cloned().unwrap_or(Value::Null);
        let msg = s(&d, "assistantMessageID");
        let ord = d.get("ordinal").and_then(Value::as_i64).unwrap_or(0);
        let now = now_ms();
        // when it says so: thinking can take long before its first word comes
        let started = d.get("started").and_then(Value::as_f64).unwrap_or(now);
        let mut out = Vec::new();
        match ty {
            "session.inbox.enqueued" => {
                let item = d.get("item").cloned().unwrap_or_default();
                let p = item.get("payload").cloned().unwrap_or_default();
                let text = p.get("text").and_then(Value::as_str).map(str::to_string);
                if let Some(text) = text {
                    // opencode 2.5 puts the id in the item, 2.6 only in the event (inboxID)
                    let id = Some(s(&item, "id")).filter(|i| !i.is_empty()).unwrap_or_else(|| s(&d, "inboxID"));
                    if id.is_empty() || self.index.contains_key(&id) {
                        return out; // already shown (stored, or added when it was sent)
                    }
                    let kind = if item.get("type").and_then(Value::as_str) == Some("synthetic") || p.get("type").and_then(Value::as_str) == Some("synthetic") { "context" } else { "user" };
                    let name = p.get("description").and_then(Value::as_str).map(str::to_string);
                    let queued = item.get("delivery").is_some() && ev.pointer("/data/inboxID").is_none();
                    let mut it = Item { id, kind: kind.into(), time: created(&item), text, name, status: queued.then(|| "queued".to_string()), files: attachments(&p), ..Default::default() };
                    take_comments(&mut it);
                    out.push(self.put(it));
                }
            }
            "session.inbox.delivered" => {
                let id = s(&d, "inboxID");
                if let Some(it) = self.get_mut(&id) {
                    if it.status.is_some() {
                        it.status = None;
                        out.push(Change::Upsert { item: it.clone() });
                    }
                }
            }
            "session.synthetic" => {
                let id = format!("syn:{}", out.len() + self.items.len());
                out.push(self.put(Item { id, kind: "context".into(), time: now, text: s(&d, "text"), name: d.get("description").and_then(Value::as_str).map(str::to_string), ..Default::default() }));
            }
            "session.text.started" | "session.reasoning.started" => {
                let r = ty.contains("reasoning");
                let id = format!("{msg}:{}{ord}", if r { "r" } else { "t" });
                out.push(self.put(Item { id, kind: if r { "reasoning" } else { "text" }.into(), time: started, streaming: true, ..Default::default() }));
            }
            "session.text.delta" | "session.reasoning.delta" => {
                let r = ty.contains("reasoning");
                let id = format!("{msg}:{}{ord}", if r { "r" } else { "t" });
                let delta = s(&d, "delta");
                if self.get_mut(&id).is_none() {
                    out.push(self.put(Item { id: id.clone(), kind: if r { "reasoning" } else { "text" }.into(), time: now, streaming: true, ..Default::default() }));
                }
                if let Some(it) = self.get_mut(&id) {
                    it.text.push_str(&delta);
                }
                out.push(Change::Append { id, text: delta });
            }
            "session.text.ended" | "session.reasoning.ended" => {
                let r = ty.contains("reasoning");
                let id = format!("{msg}:{}{ord}", if r { "r" } else { "t" });
                let text = s(&d, "text");
                out.push(self.upsert_with(&id, || Item { id: id.clone(), kind: if r { "reasoning" } else { "text" }.into(), time: started, ..Default::default() }, |it| {
                    if !text.is_empty() {
                        it.text = text;
                    }
                    it.streaming = false;
                    it.ended = Some(now);
                }));
            }
            "session.tool.input.started" => {
                let id = s(&d, "id");
                let name = s(&d, "name");
                out.push(self.upsert_with(&id, || Item { id: id.clone(), kind: "tool".into(), time: now, ..Default::default() }, |it| {
                    it.name = Some(name);
                    it.status = Some("streaming".into());
                }));
            }
            // its input is still being written: what it is for so far, and how much of it there is
            "session.tool.input.progress" => {
                let (title, size) = (s(&d, "title"), d.get("size").and_then(Value::as_u64).unwrap_or(0));
                if let Some(it) = self.get_mut(&s(&d, "id")).filter(|i| i.status.as_deref() == Some("streaming")) {
                    it.title = Some(title).filter(|t| !t.is_empty()).or(it.title.take());
                    it.text = if size < 1000 { String::new() } else { format!("{:.1} KB", size as f64 / 1000.0) };
                    out.push(Change::Upsert { item: it.clone() });
                }
            }
            "session.tool.called" => {
                let id = s(&d, "id");
                let input = d.get("input").cloned().unwrap_or(Value::Null);
                let child = d.get("child").and_then(Value::as_str).map(str::to_string);
                out.push(self.upsert_with(&id, || Item { id: id.clone(), kind: "tool".into(), time: now, ..Default::default() }, |it| {
                    it.child = child.or(it.child.take());
                    let name = it.name.clone().unwrap_or_default();
                    it.title = Some(tool_title(&name, &input));
                    it.text.clear();
                    it.input = Some(input);
                    it.status = Some("running".into());
                }));
            }
            "session.tool.success" | "session.tool.failed" => {
                let id = s(&d, "id");
                let failed = ty.ends_with("failed");
                let output = content_text(d.get("content"));
                let error = d.pointer("/error/message").and_then(Value::as_str).map(str::to_string);
                out.push(self.upsert_with(&id, || Item { id: id.clone(), kind: "tool".into(), time: now, ..Default::default() }, |it| {
                    it.status = Some(if failed { "error" } else { "completed" }.into());
                    it.output = output;
                    it.error = error;
                    it.ended = Some(now);
                    it.child = it.child.take().or_else(|| subagent_child(it.name.as_deref().unwrap_or_default(), it.input.as_ref(), it.output.as_deref()));
                }));
            }
            "session.skill.activated" => {
                let id = format!("skill:{}:{}", s(&d, "id"), self.items.len());
                out.push(self.put(Item { id, kind: "skill".into(), time: now, name: Some(s(&d, "name")), ..Default::default() }));
            }
            "session.shell.started" | "session.shell.ended" => {
                let sh = d.get("shell").cloned().unwrap_or_default();
                let id = format!("shell:{}", sh.get("id").and_then(Value::as_str).unwrap_or_default());
                let ended = ty.ends_with("ended");
                let command = s(&sh, "command");
                let output = d.get("output").and_then(|o| o.get("output").or(Some(o))).and_then(Value::as_str).map(|o| clip(o.to_string()));
                out.push(self.upsert_with(&id, || Item { id: id.clone(), kind: "shell".into(), time: now, ..Default::default() }, |it| {
                    if !command.is_empty() {
                        it.title = Some(command);
                    }
                    it.status = Some(if ended { "completed" } else { "running" }.into());
                    if ended {
                        it.output = output;
                        it.ended = Some(now);
                    }
                }));
            }
            "session.execution.failed" | "session.step.failed" => {
                let message = d.pointer("/error/message").and_then(Value::as_str).or_else(|| d.get("error").and_then(Value::as_str)).unwrap_or("the step failed").to_string();
                let id = format!("error:{}:{}", if msg.is_empty() { "exec".into() } else { msg.clone() }, self.items.len());
                out.push(self.put(Item { id, kind: "error".into(), time: now, text: message, ..Default::default() }));
                // whatever was streaming stops
                for it in self.items.iter_mut().filter(|i| i.streaming) {
                    it.streaming = false;
                    out.push(Change::Upsert { item: it.clone() });
                }
                out.extend(self.settle(&[], Some(now)));
            }
            // the next step begins once every call of the one before ended, and a turn ends after all of its calls
            "session.step.started" | "session.execution.succeeded" | "session.execution.interrupted" => out.extend(self.settle(&[], Some(now))),
            "session.compaction.ended" => {
                let id = format!("compaction:{}", self.items.len());
                out.push(self.put(Item { id, kind: "notice".into(), time: now, text: "The conversation was compacted to fit the model's context".into(), ..Default::default() }));
            }
            _ => {}
        }
        out
    }
}

/// What an agent is doing, from the server's events: idle | working | waiting (for the examiner) | error
#[derive(Debug, Clone, Serialize, PartialEq, Default)]
#[serde(rename_all = "camelCase")]
pub struct Activity {
    pub state: String,
    pub since: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub permission: Option<Value>,
    /// what else it asked at the same time, in order: each takes its place when the one before is answered
    #[serde(skip)]
    asks: Vec<Value>,
    /// waiting because its last answer asked the examiner something
    #[serde(skip_serializing_if = "is_false")]
    pub question: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
    /// the last thing it set out to do in this turn: a tool's one-line title
    #[serde(skip_serializing_if = "Option::is_none")]
    pub doing: Option<String>,
    pub cost: f64,
    pub tokens: u64,
    pub steps: u64,
    /// when the run began, and how long until the first thing the agent wrote or did (text, reasoning or a tool)
    #[serde(skip_serializing_if = "Option::is_none")]
    pub step_started: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub first_token_ms: Option<f64>,
    #[serde(skip)]
    awaiting_first: bool,
}

impl Activity {
    pub fn idle() -> Activity {
        Activity { state: "idle".into(), since: now_ms(), ..Default::default() }
    }

    /// An agent that calls several tools at once can ask for each: the one on screen stays, the others wait behind it
    fn ask(&mut self, ask: Value) {
        let id = s(&ask, "id");
        match &mut self.permission {
            Some(p) if s(p, "id") != id => {
                self.asks.retain(|a| s(a, "id") != id);
                self.asks.push(ask);
            }
            p => *p = Some(ask),
        }
    }

    /// Applies an event; true when something the UI shows changed
    pub fn apply(&mut self, ev: &Value) -> bool {
        let ty = ev.get("type").and_then(Value::as_str).unwrap_or_default();
        let d = ev.get("data").cloned().unwrap_or(Value::Null);
        let now = now_ms();
        let set = |a: &mut Activity, state: &str| {
            if a.state != state {
                a.state = state.into();
                a.since = now;
            }
        };
        match ty {
            "session.execution.started" => {
                set(self, "working");
                self.error = None;
                self.question = false;
                self.doing = None;
                self.step_started = Some(now);
                self.awaiting_first = true;
            }
            "session.text.delta" | "session.reasoning.delta" | "session.tool.input.started" => {
                if self.awaiting_first {
                    self.awaiting_first = false;
                    self.first_token_ms = self.step_started.map(|s0| now - s0);
                    return true;
                }
                return false;
            }
            "session.execution.succeeded" | "session.idle" | "session.execution.interrupted" => {
                set(self, "idle");
                self.permission = None;
                self.asks.clear();
            }
            "session.execution.failed" => {
                set(self, "error");
                self.permission = None;
                self.asks.clear();
                self.error = d.pointer("/error/message").and_then(Value::as_str).or_else(|| d.get("error").and_then(Value::as_str)).map(str::to_string);
            }
            "permission.asked" => {
                set(self, "waiting");
                self.ask(d);
            }
            "form.created" => {
                set(self, "waiting");
                self.ask(form_questions(d.get("form").unwrap_or(&d)));
            }
            "permission.replied" | "form.replied" | "form.cancelled" => {
                let id = [s(&d, "requestID"), s(&d, "id")].into_iter().find(|i| !i.is_empty()).unwrap_or_default();
                self.asks.retain(|a| s(a, "id") != id);
                if id.is_empty() || self.permission.as_ref().is_some_and(|p| s(p, "id") == id) {
                    self.permission = if self.asks.is_empty() { None } else { Some(self.asks.remove(0)) };
                }
                if self.permission.is_none() {
                    set(self, "working");
                }
            }
            "session.step.started" => {
                if self.step_started.is_none() {
                    self.step_started = Some(now);
                    self.awaiting_first = true;
                }
                set(self, "working");
            }
            "session.step.ended" => {
                self.steps += 1;
                self.cost += d.get("cost").and_then(Value::as_f64).unwrap_or(0.0);
                let t = d.get("tokens").cloned().unwrap_or_default();
                self.tokens += ["input", "output", "reasoning"].iter().filter_map(|k| t.get(*k).and_then(Value::as_f64)).sum::<f64>() as u64;
            }
            "session.usage.updated" => {
                if let Some(c) = d.get("cost").and_then(Value::as_f64) {
                    self.cost = c;
                }
            }
            _ => return false,
        }
        true
    }
}

/// A form of opencode's in the shape Claude Code's questions have, so the window shows both the same way. `key` says
/// which field an answer is for; one with a `url` is answered elsewhere.
fn form_questions(form: &Value) -> Value {
    let fields = form.get("fields").and_then(Value::as_array).cloned().unwrap_or_default();
    let questions: Vec<Value> = fields
        .iter()
        .filter(|f| f.get("hidden").and_then(Value::as_bool) != Some(true))
        .map(|f| {
            let ty = s(f, "type");
            let title = Some(s(f, "title")).filter(|t| !t.is_empty()).unwrap_or_else(|| s(f, "key"));
            let options = if ty == "boolean" { json!([{"label": "Yes", "value": true}, {"label": "No", "value": false}]) } else { f.get("options").cloned().unwrap_or(json!([])) };
            let free = options.as_array().is_none_or(|o| o.is_empty()) || f.get("custom").and_then(Value::as_bool).unwrap_or(false);
            json!({"key": s(f, "key"), "type": ty, "question": title, "header": "", "description": f.get("description"), "options": options, "multiSelect": ty == "multiselect", "custom": free, "url": f.get("url")})
        })
        .collect();
    json!({"id": form.get("id"), "sessionID": form.get("sessionID"), "action": "question", "message": form.get("title"), "form": true, "questions": questions})
}

/// The session an event belongs to, if any
pub fn session_of(ev: &Value) -> Option<String> {
    ev.pointer("/data/sessionID").or_else(|| ev.pointer("/data/form/sessionID")).and_then(Value::as_str).map(str::to_string)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn comments_go_with_their_images() {
        let img = json!({"name": "a.png", "uri": "data:image/png;base64,AQID"});
        let files = json!([img, {"name": "x.txt", "mime": "text/plain"}, img]);
        let text = with_comments("Look\nhere", &[(1, "a\".png".into(), " the button\n\nis cut ".into()), (2, "b.png".into(), "this one".into())]);
        let t = Timeline::from_messages(&[json!({"id": "1", "type": "user", "text": text, "files": files})]);
        let it = &t.items[0];
        assert_eq!(it.text, "Look\nhere");
        assert_eq!((it.files[0]["comment"].as_str(), it.files[1].get("comment"), it.files[2]["comment"].as_str()), (Some("the button\n\nis cut"), None, Some("this one")));
        // with no image to go to, it stays in the text
        let t = Timeline::from_messages(&[json!({"id": "1", "type": "user", "text": text})]);
        assert!(t.items[0].text.contains("this one"));
        assert_eq!(with_comments("", &[(1, "a.png".into(), "x".into())]), "<image-comment image=\"1\" name=\"a.png\">\nx\n</image-comment>");
    }
    use serde_json::json;

    fn ev(ty: &str, data: Value) -> Value {
        json!({ "type": ty, "data": data })
    }

    #[test]
    fn streamed_text_becomes_one_item() {
        let mut t = Timeline::default();
        t.apply(&ev("session.text.started", json!({"sessionID": "s", "assistantMessageID": "m1", "ordinal": 0})));
        let c = t.apply(&ev("session.text.delta", json!({"sessionID": "s", "assistantMessageID": "m1", "ordinal": 0, "delta": "Hel"})));
        assert_eq!(c, vec![Change::Append { id: "m1:t0".into(), text: "Hel".into() }]);
        t.apply(&ev("session.text.delta", json!({"sessionID": "s", "assistantMessageID": "m1", "ordinal": 0, "delta": "lo"})));
        assert_eq!(t.items[0].text, "Hello");
        assert!(t.items[0].streaming);
        t.apply(&ev("session.text.ended", json!({"sessionID": "s", "assistantMessageID": "m1", "ordinal": 0, "text": "Hello."})));
        assert_eq!(t.items.len(), 1);
        assert_eq!(t.items[0].text, "Hello.");
        assert!(!t.items[0].streaming);
    }

    #[test]
    fn calls_left_running_are_over() {
        let call = |id: &str| json!({"type": "tool", "id": id, "name": "shell", "state": {"status": "running", "input": {"command": "sleep 9"}}, "time": {"created": 1}});
        let msgs = [
            json!({"id": "m1", "type": "assistant", "content": [call("a")]}),
            json!({"id": "u", "type": "user", "text": "and?"}),
            json!({"id": "m2", "type": "assistant", "content": [call("b"), call("c")]}),
            json!({"id": "u2", "type": "user", "text": "hm"}),
        ];
        let states = |t: &Timeline| t.items.iter().filter(|i| i.kind == "tool").map(|i| i.status.clone().unwrap()).collect::<Vec<_>>();
        let mut t = Timeline::from_messages(&msgs);
        t.settle_stored(&msgs, true);
        assert_eq!(states(&t), ["error", "running", "running"]);
        let mut idle = Timeline::from_messages(&msgs);
        idle.settle_stored(&msgs, false);
        assert_eq!(states(&idle), ["error", "error", "error"]);
        // one that ends after all says how
        assert_eq!(t.apply(&ev("session.step.started", json!({"assistantMessageID": "m3"}))).len(), 2);
        t.apply(&ev("session.tool.success", json!({"id": "b", "content": [{"type": "text", "text": "ok"}]})));
        assert_eq!(states(&t), ["error", "completed", "error"]);
        assert_eq!(t.items.iter().find(|i| i.id == "b").unwrap().error, None);
    }

    #[test]
    fn a_form_becomes_questions() {
        let e = ev("form.created", json!({"form": {"id": "frm_1", "sessionID": "s", "title": "Before I start", "fields": [
            {"key": "db", "type": "string", "title": "Which database?", "options": [{"value": "pg", "label": "Postgres"}]},
            {"key": "ok", "type": "boolean"}, {"key": "x", "type": "string", "hidden": true}
        ]}}));
        assert_eq!(session_of(&e).as_deref(), Some("s"));
        let mut a = Activity::idle();
        assert!(a.apply(&e));
        assert_eq!(a.state, "waiting");
        let q = a.permission.unwrap()["questions"].clone();
        assert_eq!(q.as_array().unwrap().len(), 2);
        assert_eq!((q[0]["custom"].clone(), q[1]["options"][1]["value"].clone()), (json!(false), json!(false)));
    }

    #[test]
    fn delta_without_start_still_lands() {
        let mut t = Timeline::default();
        let c = t.apply(&ev("session.text.delta", json!({"assistantMessageID": "m", "ordinal": 2, "delta": "x"})));
        assert_eq!(c.len(), 2);
        assert_eq!(t.items[0].id, "m:t2");
        assert_eq!(t.items[0].text, "x");
    }

    #[test]
    fn tool_lifecycle() {
        let mut t = Timeline::default();
        t.apply(&ev("session.tool.input.started", json!({"assistantMessageID": "m", "id": "call_1", "name": "bash"})));
        assert_eq!(t.items[0].status.as_deref(), Some("streaming"));
        t.apply(&ev("session.tool.called", json!({"assistantMessageID": "m", "id": "call_1", "input": {"command": "rg token src\nsecond line"}})));
        assert_eq!(t.items[0].title.as_deref(), Some("rg token src"));
        assert_eq!(t.items[0].status.as_deref(), Some("running"));
        t.apply(&ev("session.tool.success", json!({"assistantMessageID": "m", "id": "call_1", "content": [{"type": "text", "text": "src/a.rs:1"}]})));
        assert_eq!(t.items[0].status.as_deref(), Some("completed"));
        assert_eq!(t.items[0].output.as_deref(), Some("src/a.rs:1"));
        t.apply(&ev("session.tool.failed", json!({"id": "call_2", "error": {"type": "x", "message": "denied"}})));
        assert_eq!(t.items[1].status.as_deref(), Some("error"));
        assert_eq!(t.items[1].error.as_deref(), Some("denied"));
    }

    #[test]
    fn stored_messages() {
        let msgs = vec![
            json!({"id": "u1", "type": "user", "time": {"created": 1.0}, "text": "look at the APK", "skills": [{"id": "s", "name": "frida"}]}),
            json!({"id": "a1", "type": "assistant", "time": {"created": 2.0}, "agent": "build", "model": {}, "content": [
                {"type": "reasoning", "text": "think"},
                {"type": "text", "text": "Done."},
                {"type": "tool", "id": "c1", "name": "read", "state": {"status": "completed", "input": {"filePath": "/x/AndroidManifest.xml"}, "content": [{"type": "text", "text": "<manifest/>"}]}, "time": {"created": 3.0, "completed": 4.0}}
            ]}),
            json!({"id": "s1", "type": "synthetic", "time": {"created": 5.0}, "text": "B found HMAC", "description": "from B"}),
        ];
        let t = Timeline::from_messages(&msgs);
        let kinds: Vec<&str> = t.items.iter().map(|i| i.kind.as_str()).collect();
        assert_eq!(kinds, ["user", "reasoning", "text", "tool", "context"]);
        assert_eq!(t.items[0].name.as_deref(), Some("frida"));
        assert_eq!(t.items[3].title.as_deref(), Some("/x/AndroidManifest.xml"));
        assert_eq!(t.items[3].output.as_deref(), Some("<manifest/>"));
        assert_eq!(t.items[4].name.as_deref(), Some("from B"));
    }

    #[test]
    fn long_output_is_clipped() {
        let big = "x".repeat(OUTPUT_LIMIT + 50);
        let out = content_text(Some(&json!([{"type": "text", "text": big}]))).unwrap();
        assert!(out.ends_with("… 50 more bytes"));
        let multibyte = "é".repeat(OUTPUT_LIMIT);
        assert!(content_text(Some(&json!([{"type": "text", "text": multibyte}]))).is_some());
    }

    #[test]
    fn titles() {
        assert_eq!(tool_title("grep", &json!({"pattern": "jwt", "path": "src"})), "jwt  in src");
        assert_eq!(tool_title("nebula_catalog_put", &json!({"text": "x"})), "x");
        assert_eq!(tool_title("webfetch", &json!({"url": "https://a.b/c"})), "https://a.b/c");
        assert_eq!(tool_title("whatever", &json!({})), "");
        assert_eq!(tool_title("mcp__unreal__call_tool", &json!({"toolset_name": "EditorToolset.LevelToolset", "tool_name": "CreateLevel"})), "LevelToolset.CreateLevel");
        assert_eq!(tool_title("execute", &json!({"code": "// call the tools\n\nawait nebula.nebula_agents({})\nreturn 1"})), "await nebula.nebula_agents({})");
        assert_eq!(tool_title("bash", &json!({"command": "a".repeat(300)})).chars().count(), 160);
    }

    #[test]
    fn activity() {
        let mut a = Activity::idle();
        assert!(a.apply(&ev("session.execution.started", json!({"sessionID": "s"}))));
        assert_eq!(a.state, "working");
        a.apply(&ev("permission.asked", json!({"id": "p1", "sessionID": "s", "action": "bash", "resources": ["rm -rf x"]})));
        assert_eq!(a.state, "waiting");
        assert!(a.permission.is_some());
        // two at once: both are answered, the first first, and an answer to one is not an answer to the other
        a.apply(&ev("permission.asked", json!({"id": "p2", "sessionID": "s", "action": "read"})));
        a.apply(&ev("permission.asked", json!({"id": "p3", "sessionID": "s", "action": "read"})));
        assert_eq!(a.permission.as_ref().unwrap()["id"], "p1");
        a.apply(&ev("permission.replied", json!({"sessionID": "s", "requestID": "p2", "reply": "once"})));
        assert_eq!((a.state.as_str(), &a.permission.as_ref().unwrap()["id"]), ("waiting", &json!("p1")));
        a.apply(&ev("permission.replied", json!({"sessionID": "s", "requestID": "p1", "reply": "once"})));
        assert_eq!((a.state.as_str(), &a.permission.as_ref().unwrap()["id"]), ("waiting", &json!("p3")));
        a.apply(&ev("permission.replied", json!({"sessionID": "s", "requestID": "p3", "reply": "once"})));
        assert_eq!(a.state, "working");
        a.apply(&ev("session.step.ended", json!({"cost": 0.25, "tokens": {"input": 100, "output": 20, "reasoning": 5, "cache": {"read": 0, "write": 0}}})));
        assert_eq!(a.tokens, 125);
        assert_eq!(a.steps, 1);
        a.apply(&ev("session.execution.failed", json!({"error": {"message": "rate limited"}})));
        assert_eq!(a.state, "error");
        assert_eq!(a.error.as_deref(), Some("rate limited"));
        assert!(!a.apply(&ev("session.renamed", json!({}))));
    }

    #[test]
    fn files_and_images_sent_with_a_message() {
        let m = json!({"id": "m1", "type": "user", "time": {"created": 1.0}, "text": "look at @src/a.ts", "files": [
            {"data": "ZXhw", "mime": "text/plain", "source": {"type": "uri", "uri": "file:///w/src/a.ts"}, "name": "src/a.ts", "mention": {"start": 8, "end": 17, "text": "@src/a.ts"}},
            {"data": "iVBO", "mime": "image/png", "source": {"type": "inline"}, "name": "shot.png"}
        ]});
        let t = Timeline::from_messages(&[m]);
        let f = &t.items[0].files;
        assert_eq!(f.len(), 2);
        assert_eq!(f[0], json!({"name": "src/a.ts", "mime": "text/plain", "uri": "file:///w/src/a.ts"}));
        assert_eq!(f[1]["image"], "data:image/png;base64,iVBO");
        // the file's text itself never comes along
        assert!(f[0].get("data").is_none());
    }

    #[test]
    fn a_move_to_another_folder_is_shown() {
        let t = Timeline::from_messages(&[json!({"id": "m1", "type": "location-switched", "time": {"created": 1.0}, "location": {"directory": "/work/y"}, "previous": {"location": {"directory": "/work/x"}}})]);
        assert_eq!(t.items.len(), 1);
        assert_eq!(t.items[0].kind, "context");
        assert_eq!(t.items[0].text, "Moved from /work/x to /work/y");
    }

    #[test]
    fn a_sent_message_is_shown_once() {
        let mut t = Timeline::default();
        // shown when it is sent (the prompt's answer, as nebula adds it), then the server's own events, in 2.5's shape
        // (the id in the item) and in 2.6's (only inboxID)
        let sent = json!({"type": "session.inbox.enqueued", "data": {"sessionID": "s", "inboxID": "m1", "item": {"id": "m1", "type": "user", "payload": {"text": "ola"}}}});
        assert_eq!(t.apply(&sent).len(), 1);
        let v26 = json!({"type": "session.inbox.enqueued", "data": {"sessionID": "s", "inboxID": "m1", "item": {"type": "user", "payload": {"text": "ola"}, "delivery": "steer"}}});
        assert!(t.apply(&v26).is_empty(), "the 2.6 event names the same message");
        assert!(t.apply(&sent).is_empty());
        assert_eq!(t.items.iter().filter(|i| i.kind == "user").count(), 1);
        // a message sent from elsewhere (opencode's own UI) still shows, under its inbox id
        let other = json!({"type": "session.inbox.enqueued", "data": {"sessionID": "s", "inboxID": "m2", "item": {"type": "user", "payload": {"text": "from the TUI"}}}});
        assert_eq!(t.apply(&other).len(), 1);
        assert_eq!(t.items.last().unwrap().id, "m2");
    }

    #[test]
    fn a_subagent_call_names_its_session() {
        let mut t = Timeline::default();
        t.apply(&ev("session.tool.input.started", json!({"assistantMessageID": "m", "id": "c1", "name": "subagent"})));
        t.apply(&ev("session.tool.called", json!({"assistantMessageID": "m", "id": "c1", "input": {"agent": "general", "description": "Reply only Olá", "prompt": "x"}})));
        t.apply(&ev("session.tool.success", json!({"assistantMessageID": "m", "id": "c1", "content": [{"type": "text", "text": "The subagent is working in the background (sessionID: ses_d66602bbdffetEwPCxeOsUpZfj). You will receive"}]})));
        assert_eq!(t.items[0].child.as_deref(), Some("ses_d66602bbdffetEwPCxeOsUpZfj"));
        assert_eq!(subagent_child("subagent", Some(&json!({"sessionID": "ses_abcdefghij"})), None).as_deref(), Some("ses_abcdefghij"));
        assert!(subagent_child("bash", None, Some("ses_abcdefghij")).is_none());
    }
}
