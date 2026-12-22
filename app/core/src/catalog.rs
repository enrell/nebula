//! The case's catalog: what the investigation knows and keeps using, written by the agents (through nebula's MCP
//! tools) and by the examiner. Credentials and session cookies in use, tokens, protections met, cryptography worked
//! out, routes in the order the app calls them, requests worth keeping, hypotheses under test and measurements.
//! One JSON file in the workspace, replaced whole on every change.

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};
use std::path::{Path, PathBuf};

/// The kinds of entry, in the order the Case screen shows them, with the fields each one expects
pub const KINDS: &[(&str, &str)] = &[
    ("credential", "a test account, cookie, API key or other secret the tests use: value, where (how it is sent), expires, role"),
    ("token", "a token the app uses: value (a JWT is decoded by the UI), where, expires"),
    ("protection", "a protection met (certificate pinning, root or emulator detection, anti-tamper, request signing, obfuscation): what, how it works, where, state = identified | understood | reproduced"),
    ("crypto", "cryptography worked out (an encrypted body, a signature, a key derivation): what, algorithm, key or how it is derived, where, state = identified | understood | reproduced"),
    ("route", "an endpoint: method, path, host, order (its place in the app's flow), requires (headers, tokens, cookies), status"),
    ("request", "a request worth keeping: method, path, status, latency_ms, source (app, scraper, ...), analyzed (true when an agent looked at it), note"),
    ("hypothesis", "something under test: text, state = open | confirmed | rejected, evidence"),
    ("measurement", "a test run or a metric: name, unit, summary, points (a list of [x, y]), series (named lists of [x, y])"),
    ("note", "anything else that stays true for the case: text"),
];

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct Entry {
    pub kind: String,
    pub key: String,
    #[serde(default)]
    pub fields: Map<String, Value>,
    /// the agent (its letter) or "examiner" who wrote it last
    #[serde(default)]
    pub by: String,
    pub created: f64,
    pub updated: f64,
    /// how many times it changed: the UI marks an entry that changed since the examiner last looked
    #[serde(default)]
    pub revision: u64,
}

#[derive(Debug, Default, Clone, Serialize, Deserialize)]
pub struct Catalog {
    #[serde(default)]
    pub entries: Vec<Entry>,
}

fn now_ms() -> f64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as f64).unwrap_or(0.0)
}

pub fn valid_kind(kind: &str) -> bool {
    KINDS.iter().any(|(k, _)| *k == kind)
}

impl Catalog {
    pub fn path(dir: &Path) -> PathBuf {
        dir.join(".nebula/app/catalog.json")
    }

    pub fn load(dir: &Path) -> Catalog {
        std::fs::read(Self::path(dir)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
    }

    pub fn save(&self, dir: &Path) -> Result<()> {
        write_atomic(&Self::path(dir), &serde_json::to_vec_pretty(self)?)
    }

    /// Adds an entry or merges fields into the one with the same kind and key. A field set to null is removed.
    pub fn put(&mut self, kind: &str, key: &str, fields: Map<String, Value>, by: &str) -> Result<Entry> {
        let kind = kind.trim().to_lowercase();
        let key = key.trim().to_string();
        if !valid_kind(&kind) {
            bail!("unknown kind {kind:?}: one of {}", KINDS.iter().map(|(k, _)| *k).collect::<Vec<_>>().join(", "));
        }
        if key.is_empty() {
            bail!("an entry needs a key (a short name that stays the same when it is updated)");
        }
        if key.len() > 200 {
            bail!("the key is longer than 200 characters");
        }
        let size = serde_json::to_vec(&fields)?.len();
        if size > 256 * 1024 {
            bail!("the fields are {size} bytes: keep an entry under 256 KiB (a large capture stays in a file, and the entry names it)");
        }
        let now = now_ms();
        if let Some(e) = self.entries.iter_mut().find(|e| e.kind == kind && e.key == key) {
            let before = e.fields.clone();
            for (k, v) in fields {
                if v.is_null() {
                    e.fields.remove(&k);
                } else {
                    e.fields.insert(k, v);
                }
            }
            if e.fields != before {
                e.revision += 1;
                e.updated = now;
                e.by = by.to_string();
            }
            return Ok(e.clone());
        }
        let fields: Map<String, Value> = fields.into_iter().filter(|(_, v)| !v.is_null()).collect();
        let e = Entry { kind, key, fields, by: by.to_string(), created: now, updated: now, revision: 1 };
        self.entries.push(e.clone());
        Ok(e)
    }

    pub fn remove(&mut self, kind: &str, key: &str) -> bool {
        let n = self.entries.len();
        self.entries.retain(|e| !(e.kind == kind && e.key == key));
        n != self.entries.len()
    }

    pub fn of_kind(&self, kind: &str) -> Vec<&Entry> {
        self.entries.iter().filter(|e| e.kind == kind).collect()
    }

    /// The catalog as text for an agent: one line per entry, grouped by kind
    pub fn as_text(&self, kind: Option<&str>) -> String {
        let mut out = String::new();
        for (k, _) in KINDS {
            if kind.is_some_and(|w| w != *k) {
                continue;
            }
            let entries = self.of_kind(k);
            if entries.is_empty() {
                continue;
            }
            out.push_str(&format!("## {k}\n"));
            for e in entries {
                out.push_str(&format!("- {}: {} (by {})\n", e.key, Value::Object(e.fields.clone()), e.by));
            }
        }
        if out.is_empty() {
            out.push_str("The catalog is empty.");
        }
        out
    }
}

/// Writes a file whole or not at all: a temporary file beside it, then a rename
pub fn write_atomic(path: &Path, bytes: &[u8]) -> Result<()> {
    write(path, bytes, None)
}

/// The same, in a file only its owner reads
pub fn write_private(path: &Path, bytes: &[u8]) -> Result<()> {
    write(path, bytes, Some(0o600))
}

/// The same, in a file that is there already: who can read it stays as it was
pub fn write_atomic_as(path: &Path, bytes: &[u8]) -> Result<()> {
    #[cfg(unix)]
    let mode = std::fs::metadata(path).ok().map(|m| std::os::unix::fs::PermissionsExt::mode(&m.permissions()) & 0o777);
    #[cfg(not(unix))]
    let mode = None;
    write(path, bytes, mode)
}

fn write(path: &Path, bytes: &[u8], mode: Option<u32>) -> Result<()> {
    let dir = path.parent().context("no folder")?;
    std::fs::create_dir_all(dir)?;
    // one left by a nebula that ended in the middle would keep its own permissions
    let tmp = dir.join(format!(".{}.{}.tmp", path.file_name().and_then(|n| n.to_str()).unwrap_or("f"), std::process::id()));
    let mut o = std::fs::OpenOptions::new();
    o.write(true).create(true).truncate(true);
    if mode.is_some() {
        let _ = std::fs::remove_file(&tmp);
    }
    #[cfg(unix)]
    if let Some(m) = mode {
        std::os::unix::fs::OpenOptionsExt::mode(&mut o, m);
    }
    #[cfg(not(unix))]
    let _ = mode; // a person's own folders are theirs alone on Windows
    std::io::Write::write_all(&mut o.open(&tmp)?, bytes)?;
    std::fs::rename(&tmp, path).or_else(|e| {
        let _ = std::fs::remove_file(&tmp);
        Err(e)
    })?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn obj(v: Value) -> Map<String, Value> {
        v.as_object().unwrap().clone()
    }

    #[test]
    fn put_merges_and_counts_revisions() {
        let mut c = Catalog::default();
        let e = c.put("route", "refresh", obj(json!({"method": "POST", "path": "/auth/refresh"})), "A").unwrap();
        assert_eq!(e.revision, 1);
        let e = c.put("route", "refresh", obj(json!({"requires": "x-device-sig"})), "B").unwrap();
        assert_eq!(e.revision, 2);
        assert_eq!(e.by, "B");
        assert_eq!(e.fields.len(), 3);
        // the same values again change nothing
        let e = c.put("route", "refresh", obj(json!({"requires": "x-device-sig"})), "C").unwrap();
        assert_eq!(e.revision, 2);
        assert_eq!(e.by, "B");
        // null removes a field
        let e = c.put("route", "refresh", obj(json!({"requires": null})), "A").unwrap();
        assert!(!e.fields.contains_key("requires"));
        assert_eq!(c.entries.len(), 1);
    }

    #[test]
    fn refuses_bad_entries() {
        let mut c = Catalog::default();
        assert!(c.put("weird", "x", Map::new(), "A").unwrap_err().to_string().contains("unknown kind"));
        assert!(c.put("note", "  ", Map::new(), "A").is_err());
        assert!(c.put("note", &"k".repeat(201), Map::new(), "A").is_err());
        assert!(c.put("note", "big", obj(json!({"text": "x".repeat(300 * 1024)})), "A").is_err());
        assert!(c.put("Note", "fine", obj(json!({"text": "ok"})), "A").is_ok());
    }

    #[test]
    fn saves_and_loads() {
        let dir = tempfile::tempdir().unwrap();
        let mut c = Catalog::default();
        c.put("token", "access", obj(json!({"value": "eyJ..."})), "A").unwrap();
        c.save(dir.path()).unwrap();
        let back = Catalog::load(dir.path());
        assert_eq!(back.entries, c.entries);
        assert!(Catalog::load(&dir.path().join("none")).entries.is_empty());
    }

    #[test]
    fn text_for_agents() {
        let mut c = Catalog::default();
        assert_eq!(c.as_text(None), "The catalog is empty.");
        c.put("hypothesis", "h1", obj(json!({"text": "401 comes from the missing header", "state": "open"})), "A").unwrap();
        c.put("route", "login", obj(json!({"path": "/auth/login"})), "A").unwrap();
        let t = c.as_text(None);
        assert!(t.find("## route").unwrap() < t.find("## hypothesis").unwrap());
        assert!(!c.as_text(Some("route")).contains("hypothesis"));
    }
}
