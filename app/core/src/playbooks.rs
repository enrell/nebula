//! Playbooks: how the examiner works, step by step (a deploy, a load test, a review). Markdown files with a short
//! front matter (name, description), the instructions an agent follows, and a numbered list of steps. Built in, in
//! ~/.config/nebula/playbooks, and in the workspace's .nebula/playbooks (a file there replaces a built-in one of the
//! same id).

use serde::Serialize;
use std::path::Path;

#[derive(Debug, Clone, Serialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct Playbook {
    pub id: String,
    pub name: String,
    pub description: String,
    /// the whole text after the front matter: what the agent is given
    pub body: String,
    pub steps: Vec<String>,
    /// builtin | user | workspace
    pub origin: String,
    /// the modes it is for (none: every one)
    pub modes: Vec<String>,
    /// it touches production (a deploy): the examiner confirms before it starts
    pub danger: bool,
}

const BUILTIN: &[(&str, &str)] = &[
    ("new-investigation", include_str!("../../playbooks/new-investigation.md")),
    ("load-test", include_str!("../../playbooks/load-test.md")),
    ("review", include_str!("../../playbooks/review.md")),
    ("deploy", include_str!("../../playbooks/deploy.md")),
];

pub fn parse(id: &str, text: &str, origin: &str) -> Playbook {
    let text = text.replace("\r\n", "\n");
    let (front, body) = match text.strip_prefix("---\n").and_then(|r| r.split_once("\n---")) {
        Some((f, rest)) => (f.to_string(), rest.trim_start_matches(['-']).trim_start_matches('\n').to_string()),
        None => (String::new(), text.clone()),
    };
    let field = |k: &str| front.lines().find_map(|l| l.strip_prefix(k).and_then(|r| r.strip_prefix(':')).map(|v| v.trim().trim_matches('"').to_string()));
    let mut steps = Vec::new();
    for line in body.lines() {
        let t = line.trim_end();
        if t.starts_with(' ') || t.starts_with('\t') {
            continue; // a nested list belongs to the step above it
        }
        let digits = t.chars().take_while(char::is_ascii_digit).count();
        let step = if digits > 0 && t[digits..].starts_with(". ") {
            Some(t[digits + 2..].trim())
        } else {
            t.strip_prefix("- [ ] ").or_else(|| t.strip_prefix("- [x] ")).map(str::trim)
        };
        if let Some(s) = step.filter(|s| !s.is_empty()) {
            steps.push(s.to_string());
        }
    }
    Playbook {
        id: id.to_string(),
        name: field("name").unwrap_or_else(|| id.replace('-', " ")),
        description: field("description").unwrap_or_default(),
        body: body.trim().to_string(),
        steps,
        origin: origin.to_string(),
        modes: field("modes").map(|m| m.split([',', ' ']).map(str::trim).filter(|x| !x.is_empty()).map(str::to_string).collect()).unwrap_or_default(),
        danger: field("danger").is_some_and(|v| v == "true" || v == "yes"),
    }
}

fn from_dir(dir: &Path, origin: &str, out: &mut Vec<Playbook>) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    let mut files: Vec<_> = rd.flatten().map(|e| e.path()).filter(|p| p.extension().is_some_and(|x| x == "md")).collect();
    files.sort();
    for p in files {
        let Some(id) = p.file_stem().and_then(|s| s.to_str()).map(str::to_string) else { continue };
        let Ok(text) = std::fs::read_to_string(&p) else { continue };
        let pb = parse(&id, &text, origin);
        match out.iter_mut().find(|x| x.id == id) {
            Some(x) => *x = pb,
            None => out.push(pb),
        }
    }
}

/// Every playbook for a workspace: built in, then the user's, then the workspace's own
pub fn all(user_dir: Option<&Path>, workspace: &Path) -> Vec<Playbook> {
    let mut out: Vec<Playbook> = BUILTIN.iter().map(|(id, t)| parse(id, t, "builtin")).collect();
    if let Some(u) = user_dir {
        from_dir(u, "user", &mut out);
    }
    from_dir(&workspace.join(".nebula/playbooks"), "workspace", &mut out);
    out
}

/// What the agent is told when the examiner starts a playbook with it
pub fn instructions(p: &Playbook) -> String {
    let steps: Vec<String> = p.steps.iter().enumerate().map(|(i, s)| format!("{}. {s}", i + 1)).collect();
    format!(
        "The examiner started the playbook \"{}\" with you. {}\n\n{}\n\nThe steps, numbered from 1:\n{}\n\nAfter each step call nebula_playbook_step with its number and state (done, now, blocked) so the examiner sees where you are.",
        p.name,
        p.description,
        p.body,
        steps.join("\n")
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn builtins_parse() {
        let all = all(None, Path::new("/nonexistent"));
        assert_eq!(all.len(), 4);
        let deploy = all.iter().find(|p| p.id == "deploy").unwrap();
        assert_eq!(deploy.name, "Deploy");
        assert_eq!(deploy.steps.len(), 6);
        assert!(deploy.body.starts_with("Work in this order"));
        assert!(deploy.danger);
        assert!(!all.iter().find(|p| p.id == "review").unwrap().danger);
        for p in &all {
            assert!(!p.steps.is_empty(), "{} has no steps", p.id);
            assert!(!p.description.is_empty());
        }
    }

    #[test]
    fn parse_forms() {
        let p = parse("x", "no front matter\n\n- [ ] one\n- [x] two\n  - nested\n3. three\n10. ten\n", "user");
        assert_eq!(p.name, "x");
        assert_eq!(p.steps, ["one", "two", "three", "ten"]);
        let q = parse("y", "---\r\nname: \"Quoted\"\r\n---\r\nbody\r\n1. a\r\n", "user");
        assert_eq!(q.name, "Quoted");
        assert_eq!(q.steps, ["a"]);
    }

    #[test]
    fn workspace_overrides() {
        let ws = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(ws.path().join(".nebula/playbooks")).unwrap();
        std::fs::write(ws.path().join(".nebula/playbooks/deploy.md"), "---\nname: Our deploy\n---\n1. ship\n").unwrap();
        std::fs::write(ws.path().join(".nebula/playbooks/extra.md"), "1. go\n").unwrap();
        let all = all(None, ws.path());
        assert_eq!(all.len(), 5);
        let d = all.iter().find(|p| p.id == "deploy").unwrap();
        assert_eq!((d.name.as_str(), d.origin.as_str(), d.steps.len()), ("Our deploy", "workspace", 1));
        assert!(instructions(d).contains("1. ship"));
    }
}
