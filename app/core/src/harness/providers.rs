//! opencode's providers, set up from nebula: a key or a sign-in opencode stores itself (for every program that uses
//! this opencode, not only nebula), and custom ones, written into the person's own global configuration after they saw
//! what changes, with a copy of the file kept. And the connectors: MCP servers set up once for every engine.

use crate::catalog::write_atomic_as;
use super::*;
use serde::Deserialize;
use jsonc_parser::cst::{CstInputValue, CstRootNode};

/// An MCP server the agents get, on both engines, in the modes it is on for
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
#[serde(rename_all = "camelCase", default)]
pub struct Connector {
    /// its name in the tools' names: higgsfield_generate_image
    pub id: String,
    pub name: String,
    /// a server reached over HTTP…
    #[serde(skip_serializing_if = "String::is_empty")]
    pub url: String,
    /// …or a program run on the workspace's machine
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub command: Vec<String>,
    /// the variables that program gets, by name: their values are the person's (Settings, Variables)
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub env: Vec<String>,
    pub modes: Vec<String>,
    /// every use asks first: it spends money, or acts outside this machine
    pub ask: bool,
}

impl Connector {
    pub fn check(&self) -> Result<()> {
        let ok = !self.id.is_empty() && self.id.len() <= 40 && self.id.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-');
        if !ok || self.id == "nebula" {
            bail!("a connector's id has lowercase letters, digits and -");
        }
        if self.url.is_empty() == self.command.is_empty() {
            bail!("{}: a connector has an address or a command", self.id);
        }
        if !self.url.is_empty() {
            let local = ["http://127.0.0.1", "http://localhost", "http://[::1]"].iter().any(|p| self.url.strip_prefix(p).is_some_and(|r| r.is_empty() || r.starts_with([':', '/'])));
            if !self.url.starts_with("https://") && !local {
                bail!("{}: the address starts with https:// (or http:// on this machine)", self.id);
            }
        }
        Ok(())
    }

    fn environment(&self, vars: &std::collections::BTreeMap<String, String>) -> Value {
        json!(self.env.iter().filter_map(|n| Some((n.clone(), vars.get(n).cloned().or_else(|| std::env::var(n).ok())?))).collect::<HashMap<_, _>>())
    }

    fn for_opencode(&self, vars: &std::collections::BTreeMap<String, String>) -> Value {
        if self.url.is_empty() {
            json!({"type": "local", "command": self.command, "environment": self.environment(vars)})
        } else {
            json!({"type": "remote", "url": self.url})
        }
    }

    pub(super) fn for_engines(&self, vars: &std::collections::BTreeMap<String, String>) -> Value {
        if self.url.is_empty() {
            json!({"type": "stdio", "command": self.command[0], "args": self.command[1..], "env": self.environment(vars)})
        } else {
            json!({"type": "http", "url": self.url})
        }
    }
}

/// A provider opencode does not know, as the form describes it
#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Custom {
    id: String,
    #[serde(default)]
    name: String,
    #[serde(rename = "baseURL")]
    base_url: String,
    /// openai | responses | anthropic: what its API looks like
    #[serde(default)]
    api: String,
    /// opencode asks the server which models it has
    #[serde(default)]
    discover: bool,
    #[serde(default)]
    models: Vec<CustomModel>,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
struct CustomModel {
    id: String,
    #[serde(default)]
    name: String,
    #[serde(default)]
    context: Option<u64>,
    #[serde(default)]
    output: Option<u64>,
    #[serde(default)]
    image: bool,
}

impl Custom {
    fn config(&self) -> Result<Value> {
        let id_ok = !self.id.is_empty() && self.id.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || matches!(b, b'-' | b'_' | b'.'));
        if !id_ok || Engine::by_provider(&self.id).is_some() {
            bail!("the id has lowercase letters, digits and -");
        }
        if !self.base_url.starts_with("http://") && !self.base_url.starts_with("https://") {
            bail!("the address starts with http:// or https://");
        }
        if !self.discover && self.models.is_empty() {
            bail!("add a model, or let opencode ask the server for them");
        }
        let package = match self.api.as_str() {
            "" | "openai" => "openai-compatible",
            "responses" => "openai-compatible/responses",
            "anthropic" => "anthropic-compatible",
            other => bail!("unknown API {other:?}"),
        };
        let mut v = json!({
            "name": if self.name.trim().is_empty() { &self.id } else { self.name.trim() },
            "package": format!("@opencode/ai/providers/{package}"),
            "settings": {"baseURL": self.base_url.trim().trim_end_matches('/')},
        });
        if self.discover {
            v["discovery"] = json!({"format": "openai"});
        }
        if !self.models.is_empty() {
            let mut models = Map::new();
            for m in &self.models {
                let id = m.id.trim();
                if id.is_empty() {
                    bail!("a model has no id");
                }
                let input: &[&str] = if m.image { &["text", "image"] } else { &["text"] };
                let mut x = json!({"name": if m.name.trim().is_empty() { id } else { m.name.trim() }, "capabilities": {"tools": true, "input": input, "output": ["text"]}});
                let limit: Map<String, Value> = [("context", m.context), ("output", m.output)].into_iter().filter_map(|(k, v)| Some((k.to_string(), json!(v?)))).collect();
                if !limit.is_empty() {
                    x["limit"] = Value::Object(limit);
                }
                models.insert(id.to_string(), x);
            }
            v["models"] = Value::Object(models);
        }
        Ok(v)
    }
}

fn input(v: &Value) -> CstInputValue {
    match v {
        Value::Null => CstInputValue::Null,
        Value::Bool(b) => CstInputValue::Bool(*b),
        Value::Number(n) => CstInputValue::Number(n.to_string()),
        Value::String(s) => CstInputValue::String(s.clone()),
        Value::Array(a) => CstInputValue::Array(a.iter().map(input).collect()),
        Value::Object(o) => CstInputValue::Object(o.iter().map(|(k, v)| (k.clone(), input(v))).collect()),
    }
}

/// The configuration's text with `providers.<id>` set or taken out, and everything else, comments included, as it was
fn with_provider(text: &str, id: &str, value: Option<&Value>) -> Result<String> {
    let text = if text.trim().is_empty() { "{\n  \"$schema\": \"https://opencode.ai/config.json\"\n}\n" } else { text };
    let root = CstRootNode::parse(text, &Default::default()).map_err(|e| anyhow!("opencode's configuration cannot be read: {e}"))?;
    let top = root.object_value().ok_or_else(|| anyhow!("opencode's configuration is not an object"))?;
    if top.get("providers").is_some() && top.object_value("providers").is_none() {
        bail!("\"providers\" in opencode's configuration is not an object");
    }
    match value {
        Some(v) => {
            let all = top.object_value_or_set("providers");
            match all.get(id) {
                Some(p) => p.set_value(input(v)),
                None => {
                    all.append(id, input(v));
                }
            }
        }
        None => top.object_value("providers").and_then(|p| p.get(id)).ok_or_else(|| anyhow!("{id} is not in this file"))?.remove(),
    }
    Ok(root.to_string())
}

impl Project {
    /// The person's own opencode configuration: the file it reads last, or where it would be
    async fn global_config(&self) -> Result<PathBuf> {
        let c = self.client()?;
        let entries = c.get(&format!("/api/config?{}", crate::opencode::at(&self.0.dir))).await?;
        let entries = entries.as_array().cloned().or_else(|| entries["data"].as_array().cloned()).unwrap_or_default();
        let dir = entries
            .iter()
            .filter(|e| e["type"] == "directory")
            .filter_map(|e| e["path"].as_str().map(PathBuf::from))
            .find(|p| p.file_name().is_some_and(|n| n == "opencode") && !p.starts_with(&self.0.dir))
            .ok_or_else(|| anyhow!("opencode does not say where its global configuration is"))?;
        Ok(["opencode.jsonc", "opencode.json", "config.json"].iter().map(|f| dir.join(f)).find(|p| p.is_file()).unwrap_or_else(|| dir.join("opencode.json")))
    }

    /// Providers and connectors: None when the method is not one of these
    pub(super) async fn provider_call(&self, method: &str, p: &Value) -> Option<Result<Value>> {
        let s = |k: &str| p.get(k).and_then(Value::as_str).unwrap_or_default();
        if !method.starts_with("providers.") {
            return None;
        }
        Some(
            async {
                let c = self.client()?;
                let q = crate::opencode::at(&self.0.dir);
                let id = crate::opencode::enc(s("id"));
                let attempt = crate::opencode::enc(s("attempt"));
                let form = |mut body: Value| {
                    if let Some(a) = p.get("answer").filter(|a| a.is_object()) {
                        body["answer"] = a.clone();
                    }
                    body
                };
                let data = |mut v: Value| v.get_mut("data").map(Value::take).unwrap_or(Value::Null);
                match method {
                    "providers.list" => {
                        let all = data(c.get(&format!("/api/integration?{q}")).await?);
                        let active = data(c.get(&format!("/api/provider?{q}")).await?);
                        let file = self.global_config().await.ok();
                        let own: HashSet<String> = file.as_ref().and_then(|f| std::fs::read_to_string(f).ok()).map(|t| own_providers(&t)).unwrap_or_default();
                        let of = |i: &Value| active.as_array().and_then(|a| a.iter().find(|p| p["integrationID"] == i["id"] || p["id"] == i["id"])).cloned();
                        let mut rows: Vec<Value> = all
                            .as_array()
                            .into_iter()
                            .flatten()
                            // an MCP server's sign-in is the connector's
                            .filter(|i| !i["id"].as_str().unwrap_or_default().starts_with("mcp_"))
                            .map(|i| json!({"id": i["id"], "name": i["name"], "methods": i["methods"], "connections": i["connections"], "active": of(i).is_some(), "custom": i["id"].as_str().is_some_and(|x| own.contains(x))}))
                            .collect();
                        // one of the person's own that needs no key has no integration
                        for p in active.as_array().into_iter().flatten().filter(|p| !rows.iter().any(|r| r["id"] == p["id"] || r["id"] == p["integrationID"])).collect::<Vec<_>>() {
                            rows.push(json!({"id": p["id"], "name": p["name"], "methods": [], "connections": [], "active": true, "custom": p["id"].as_str().is_some_and(|x| own.contains(x))}));
                        }
                        Ok(json!({"providers": rows, "file": file}))
                    }
                    "providers.key" => {
                        let key = s("key").trim();
                        if key.is_empty() {
                            bail!("the key is empty");
                        }
                        c.post(&format!("/api/integration/{id}/connect/key?{q}"), &form(json!({"key": key}))).await?;
                        self.relist().await;
                        Ok(Value::Null)
                    }
                    "providers.external" => {
                        c.post(&format!("/api/integration/{id}/connect/external?{q}"), &form(json!({"methodID": s("method")}))).await?;
                        self.relist().await;
                        Ok(Value::Null)
                    }
                    "providers.signin" => Ok(data(c.post(&format!("/api/integration/{id}/connect/oauth?{q}"), &form(json!({"methodID": s("method")}))).await?)),
                    "providers.signin.status" => {
                        let r = data(c.get(&format!("/api/integration/{id}/connect/oauth/{attempt}?{q}")).await?);
                        if r["status"] == "complete" {
                            self.relist().await;
                        }
                        Ok(r)
                    }
                    "providers.signin.code" => {
                        c.post(&format!("/api/integration/{id}/connect/oauth/{attempt}/complete?{q}"), &json!({"code": s("code").trim()})).await?;
                        Ok(Value::Null)
                    }
                    "providers.signin.cancel" => {
                        c.delete(&format!("/api/integration/{id}/connect/oauth/{attempt}?{q}")).await?;
                        Ok(Value::Null)
                    }
                    "providers.disconnect" => {
                        c.delete(&format!("/api/credential/{}", crate::opencode::enc(s("credential")))).await?;
                        self.relist().await;
                        Ok(Value::Null)
                    }
                    // what the file would become; saved, only if it is still what the person saw
                    "providers.custom" => {
                        let file = self.global_config().await?;
                        let before = std::fs::read_to_string(&file).unwrap_or_default();
                        let after = match p.get("remove").and_then(Value::as_str) {
                            Some(id) => with_provider(&before, id, None)?,
                            None => {
                                let x: Custom = serde_json::from_value(p.get("provider").cloned().unwrap_or_default()).context("the provider")?;
                                with_provider(&before, &x.id, Some(&x.config()?))?
                            }
                        };
                        if p["save"] != json!(true) {
                            return Ok(json!({"file": file, "before": before, "after": after}));
                        }
                        if p.get("before").and_then(Value::as_str) != Some(before.as_str()) {
                            bail!("{} changed meanwhile: look at the change again", file.display());
                        }
                        let backup = (!before.is_empty()).then(|| file.with_file_name(format!("{}.before-nebula-{}", file.file_name().unwrap_or_default().to_string_lossy(), chrono::Local::now().format("%Y%m%d-%H%M%S"))));
                        // a link to the real file (dotfiles) stays one
                        let real = std::fs::canonicalize(&file).unwrap_or(file.clone());
                        if let Some(b) = &backup {
                            std::fs::copy(&real, b).context("keeping a copy of the file")?;
                        }
                        // it may hold keys: who can read it stays as it was
                        write_atomic_as(&real, after.as_bytes())?;
                        // opencode reads its configuration again by itself; the models follow
                        tokio::time::sleep(Duration::from_millis(800)).await;
                        self.relist().await;
                        Ok(json!({"file": file, "backup": backup}))
                    }
                    _ => Err(anyhow!("unknown method {method}")),
                }
            }
            .await,
        )
    }

    /// The models again, and what the UI shows of them
    pub(super) async fn relist(&self) {
        self.refresh_lists().await;
        self.emit("lists", json!({"snapshot": self.snapshot()}));
    }

    /// The connectors that are on in this workspace's mode
    pub(super) fn mcp_on(&self) -> Vec<Connector> {
        let mode = self.mode();
        self.0.sh.settings.lock().connectors.iter().filter(|c| c.modes.contains(&mode)).cloned().collect()
    }

    /// opencode's connectors as they should be: the ones that are on added, the others taken out
    pub(super) async fn sync_connectors(&self) {
        let Ok(c) = self.client() else { return };
        let q = crate::opencode::at(&self.0.dir);
        let want = self.mcp_on();
        let vars = crate::env::for_children();
        let before = std::mem::take(&mut *self.0.connected.lock());
        let mut now = HashMap::new();
        for x in &want {
            let config = x.for_opencode(&vars);
            if before.get(&x.id) != Some(&config) {
                if let Err(e) = c.put(&format!("/api/experimental/mcp/{}?{q}", x.id), &json!({"config": config})).await {
                    self.toast("error", format!("{} was not connected to opencode: {e:#}", x.name));
                    continue;
                }
            }
            now.insert(x.id.clone(), config);
        }
        for id in before.keys().filter(|id| !want.iter().any(|x| &x.id == *id)) {
            let _ = c.delete(&format!("/api/experimental/mcp/{id}?{q}")).await;
        }
        *self.0.connected.lock() = now;
    }

    /// How each connector is doing, on each engine
    pub(super) async fn connector_status(&self) -> Result<Value> {
        let on = self.mcp_on();
        let mut out = Map::new();
        if let Ok(c) = self.client() {
            let q = crate::opencode::at(&self.0.dir);
            let list = c.get(&format!("/api/mcp?{q}")).await?;
            for m in list["data"].as_array().into_iter().flatten() {
                let Some(name) = m["name"].as_str().filter(|n| on.iter().any(|x| x.id == *n)) else { continue };
                let mut row = json!({"status": m["status"]["status"], "error": m["status"]["error"], "integration": m["integrationID"]});
                if let (Some(i), true) = (m["integrationID"].as_str(), m["status"]["status"] != "connected") {
                    // how to sign in, when it can be
                    if let Ok(x) = c.get(&format!("/api/integration/{}?{q}", crate::opencode::enc(i))).await {
                        row["methods"] = x["data"]["methods"].clone();
                    }
                }
                out.insert(name.to_string(), row);
            }
        }
        let mut claude = Value::Null;
        if let Some(b) = self.0.sh.running(Engine::Claude).await {
            let sessions: Vec<String> = self.with_ws(|ws| Ok(ws.state.agents.iter().filter(|a| Engine::of(&a.session) == Some(Engine::Claude)).map(|a| a.session.clone()).collect()))?;
            claude = b.call("mcp.status", json!({"sessions": sessions})).await.unwrap_or_default();
        }
        Ok(json!({"claude": claude, "opencode": out, "on": on.iter().map(|x| &x.id).collect::<Vec<_>>()}))
    }
}

/// The ids under `providers` in a configuration's text
fn own_providers(text: &str) -> HashSet<String> {
    let v = CstRootNode::parse(text, &Default::default()).ok().and_then(|r| r.to_serde_value()).unwrap_or_default();
    v["providers"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_provider_goes_into_the_configuration_and_the_rest_stays() {
        let text = "{\n  // mine\n  \"model\": \"a/b\", // the one I like\n  \"providers\": {\n    \"local\": { \"name\": \"Local\" }, /* old */\n  },\n}\n";
        let p: Custom = serde_json::from_value(json!({"id": "studio", "baseURL": "http://127.0.0.1:1234/v1/", "models": [{"id": "qwen", "context": 32000, "image": true}]})).unwrap();
        let out = with_provider(text, "studio", Some(&p.config().unwrap())).unwrap();
        assert!(out.contains("// mine") && out.contains("// the one I like") && out.contains("/* old */"), "{out}");
        assert_eq!(own_providers(&out), HashSet::from(["local".to_string(), "studio".to_string()]));
        let v = CstRootNode::parse(&out, &Default::default()).unwrap().to_serde_value().unwrap();
        assert_eq!(v["providers"]["studio"]["settings"]["baseURL"], "http://127.0.0.1:1234/v1");
        assert_eq!(v["providers"]["studio"]["models"]["qwen"]["limit"], json!({"context": 32000}));
        assert_eq!(with_provider(&out, "studio", None).unwrap().split_whitespace().collect::<String>(), text.split_whitespace().collect::<String>());
        let fresh = with_provider("", "studio", Some(&p.config().unwrap())).unwrap();
        assert!(fresh.contains("$schema") && own_providers(&fresh).contains("studio"), "{fresh}");
        assert!(with_provider("[1]", "x", None).is_err() && with_provider("{\"providers\": 3}", "x", Some(&json!({}))).is_err());
        let bad: Custom = serde_json::from_value(json!({"id": "Bad id", "baseURL": "http://x", "discover": true})).unwrap();
        assert!(bad.config().is_err());
    }

    #[test]
    fn connectors_say_what_they_are() {
        let c = |v: Value| serde_json::from_value::<Connector>(v).unwrap();
        assert!(c(json!({"id": "higgsfield", "url": "https://mcp.higgsfield.ai/mcp"})).check().is_ok());
        assert!(c(json!({"id": "here", "url": "http://localhost:3000/mcp"})).check().is_ok());
        for bad in [json!({"id": "x", "url": "http://localhost.evil.com/mcp"}), json!({"id": "nebula", "url": "https://x"}), json!({"id": "x"}), json!({"id": "a_b", "url": "https://x"}), json!({"id": "x", "url": "https://x", "command": ["y"]})] {
            assert!(c(bad.clone()).check().is_err(), "{bad}");
        }
        let vars = std::collections::BTreeMap::from([("K".to_string(), "v".to_string())]);
        let local = c(json!({"id": "tripo", "command": ["uvx", "tripo-mcp"], "env": ["K", "NOT_SET_ANYWHERE"]}));
        assert_eq!(local.for_engines(&vars), json!({"type": "stdio", "command": "uvx", "args": ["tripo-mcp"], "env": {"K": "v"}}));
        assert_eq!(local.for_opencode(&vars)["environment"], json!({"K": "v"}));
    }
}
