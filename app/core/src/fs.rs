//! The folders of the machine nebula-core runs on, for choosing a workspace there (over SSH the window's own folder
//! picker only knows the window's machine). Folder names only: no file is read, and nothing but a new folder is
//! written.

use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

/// the most folders one listing returns
const MAX: usize = 1000;

pub fn home() -> PathBuf {
    std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).map(PathBuf::from).unwrap_or_else(|| PathBuf::from("/"))
}

/// `~` and `~/x` as the home folder; an empty path is the home folder
pub fn expand(path: &str) -> PathBuf {
    let p = path.trim();
    if p.is_empty() || p == "~" {
        return home();
    }
    if let Some(rest) = p.strip_prefix("~/").or_else(|| p.strip_prefix("~\\")) {
        return home().join(rest);
    }
    PathBuf::from(p)
}

/// The real folder or file, written as people and other programs write it: Windows answers with `\\?\C:\…`, which cmd
/// and many tools refuse as the folder to work in
pub fn real(p: &Path) -> std::io::Result<PathBuf> {
    dunce::canonicalize(p)
}

/// The ways opencode may have a folder written: nebula up to 0.7.0 gave it Windows' own form
pub fn written(dir: &Path) -> Vec<String> {
    let plain = dir.to_string_lossy().to_string();
    let mut all = vec![plain];
    if cfg!(windows) {
        all.extend(std::fs::canonicalize(dir).ok().map(|d| d.to_string_lossy().to_string()).filter(|d| *d != all[0]));
    }
    all
}

/// a folder's subfolders, sorted, hidden ones only when asked; each says whether it is already a nebula workspace or
/// a git repository
pub fn list(dir: &str, hidden: bool) -> Result<Value> {
    let dir = expand(dir);
    let dir = real(&dir).with_context(|| format!("no folder {}", dir.display()))?;
    if !dir.is_dir() {
        bail!("{} is not a folder", dir.display());
    }
    let mut folders = vec![];
    let mut more = false;
    for entry in std::fs::read_dir(&dir).with_context(|| format!("cannot read {}", dir.display()))?.flatten() {
        let name = entry.file_name().to_string_lossy().to_string();
        if !hidden && name.starts_with('.') {
            continue;
        }
        // a link to a folder counts as a folder
        let path = entry.path();
        if !path.is_dir() {
            continue;
        }
        if folders.len() >= MAX {
            more = true;
            break;
        }
        folders.push(json!({
            "name": name,
            "path": path.to_string_lossy(),
            "workspace": path.join(".nebula").join("app").is_dir(),
            "git": path.join(".git").exists(),
        }));
    }
    folders.sort_by_key(|f| f["name"].as_str().unwrap_or_default().to_lowercase());
    Ok(json!({
        "dir": dir.to_string_lossy(),
        "parent": dir.parent().map(|p| p.to_string_lossy().to_string()),
        "home": home().to_string_lossy(),
        "sep": std::path::MAIN_SEPARATOR.to_string(),
        "folders": folders,
        "more": more,
    }))
}

/// a new folder inside `parent`; its path
pub fn mkdir(parent: &str, name: &str) -> Result<String> {
    let name = name.trim();
    if name.is_empty() || name == "." || name == ".." || name.contains(['/', '\\']) || name.chars().any(char::is_control) {
        bail!("“{name}” is not a folder name");
    }
    let parent = real(&expand(parent)).map_err(|e| anyhow!("no folder {parent}: {e}"))?;
    let path = parent.join(name);
    std::fs::create_dir(&path).with_context(|| format!("cannot make {}", path.display()))?;
    Ok(path.to_string_lossy().to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn folders() {
        let t = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(t.path().join("cases/lume/.nebula/app")).unwrap();
        std::fs::create_dir_all(t.path().join("Apps/.git")).unwrap();
        std::fs::create_dir(t.path().join(".hidden")).unwrap();
        std::fs::write(t.path().join("notes.txt"), "x").unwrap();
        let root = t.path().to_string_lossy().to_string();
        let l = list(&root, false).unwrap();
        let names: Vec<&str> = l["folders"].as_array().unwrap().iter().map(|f| f["name"].as_str().unwrap()).collect();
        assert_eq!(names, ["Apps", "cases"], "folders only, sorted without case, no hidden ones");
        assert_eq!(l["folders"][0]["git"], true);
        let cases = list(&format!("{root}/cases"), false).unwrap();
        assert_eq!(cases["folders"][0]["workspace"], true);
        assert!(list(&root, true).unwrap()["folders"].as_array().unwrap().iter().any(|f| f["name"] == ".hidden"));
        assert!(list(&format!("{root}/notes.txt"), false).is_err());
        assert!(list(&format!("{root}/nope"), false).is_err());

        let made = mkdir(&root, "new case").unwrap();
        assert!(Path::new(&made).is_dir());
        assert!(mkdir(&root, "../escape").is_err());
        assert!(mkdir(&root, "..").is_err());
        assert!(mkdir(&root, "new case").is_err(), "an existing folder is not made again");
    }

    #[test]
    fn tilde() {
        assert_eq!(expand("~"), home());
        assert_eq!(expand(""), home());
        assert_eq!(expand("~/cases"), home().join("cases"));
        assert_eq!(expand("/srv"), PathBuf::from("/srv"));
    }
}

/// Folders a file search never walks into: dependencies, builds and version control
const SKIP: &[&str] = &[".git", "node_modules", "target", ".nebula", "dist", "build", ".venv", "venv", "__pycache__", ".gradle", ".idea", ".next", ".cache"];

/// `path` inside `root` (the workspace), or an error: the Files tool never reads outside the workspace
pub fn inside(root: &std::path::Path, path: &str) -> Result<PathBuf> {
    let root = real(root)?;
    let p = expand(path);
    let p = if p.is_absolute() { p } else { root.join(p) };
    let p = real(&p).with_context(|| format!("no file {}", p.display()))?;
    if !p.starts_with(&root) {
        bail!("{} is outside the workspace", p.display());
    }
    Ok(p)
}

/// A folder of the workspace: its folders, then its files, each with its size
pub fn entries(root: &std::path::Path, dir: &str) -> Result<Value> {
    let d = inside(root, if dir.is_empty() { "." } else { dir })?;
    let mut out = vec![];
    for e in std::fs::read_dir(&d)?.flatten().take(5000) {
        let name = e.file_name().to_string_lossy().to_string();
        let path = e.path();
        let is_dir = path.is_dir();
        out.push(json!({
            "name": name,
            "path": path.to_string_lossy(),
            "rel": path.strip_prefix(real(root)?).unwrap_or(&path).to_string_lossy().replace('\\', "/"),
            "dir": is_dir,
            "size": if is_dir { Value::Null } else { json!(e.metadata().map(|m| m.len()).unwrap_or(0)) },
        }));
    }
    out.sort_by_key(|e| (!e["dir"].as_bool().unwrap_or(false), e["name"].as_str().unwrap_or_default().to_lowercase()));
    Ok(json!({ "dir": d.to_string_lossy(), "entries": out }))
}

/// A text file of the workspace, up to 1 MiB; a binary file says so instead
pub fn read(root: &std::path::Path, path: &str) -> Result<Value> {
    const MAX: u64 = 1 << 20;
    let p = inside(root, path)?;
    let size = std::fs::metadata(&p)?.len();
    let mut bytes = vec![];
    std::io::Read::read_to_end(&mut std::io::Read::take(std::fs::File::open(&p)?, MAX), &mut bytes)?;
    let binary = bytes.iter().take(8192).any(|b| *b == 0);
    let rel = p.strip_prefix(real(root)?).unwrap_or(&p).to_string_lossy().replace('\\', "/");
    Ok(json!({
        "path": p.to_string_lossy(),
        "rel": rel,
        "size": size,
        "truncated": size > MAX,
        "binary": binary,
        "text": if binary { String::new() } else { String::from_utf8_lossy(&bytes).to_string() },
    }))
}

/// The files of a folder and of those in it, without what SKIP names; at most 50 000
pub fn walk(root: &std::path::Path) -> Vec<PathBuf> {
    let mut all = vec![];
    let mut stack = vec![root.to_path_buf()];
    while let Some(d) = stack.pop() {
        let Ok(rd) = std::fs::read_dir(&d) else { continue };
        for e in rd.flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            let Ok(ft) = e.file_type() else { continue };
            if ft.is_dir() {
                if !SKIP.contains(&name.as_str()) && !name.starts_with('.') || name == ".github" {
                    stack.push(e.path());
                }
            } else if ft.is_file() {
                all.push(e.path());
            }
            if all.len() >= 50_000 {
                return all;
            }
        }
    }
    all
}

/// Files of the workspace whose path holds the query's letters in order (a fuzzy match), best first
pub fn find(root: &std::path::Path, query: &str, limit: usize) -> Result<Value> {
    let root = real(root)?;
    let q: Vec<char> = query.to_lowercase().chars().filter(|c| !c.is_whitespace()).collect();
    let all: Vec<String> = walk(&root).iter().map(|p| p.strip_prefix(&root).unwrap_or(p).to_string_lossy().replace('\\', "/")).collect();
    let mut scored: Vec<(i64, String)> = all.into_iter().filter_map(|p| score(&p, &q).map(|s| (s, p))).collect();
    scored.sort_by(|a, b| b.0.cmp(&a.0).then(a.1.len().cmp(&b.1.len())));
    Ok(json!({ "files": scored.into_iter().take(limit).map(|(_, p)| p).collect::<Vec<_>>() }))
}

/// How well a path matches: letters in order, more for matches in the file name and for runs of letters
fn score(path: &str, q: &[char]) -> Option<i64> {
    if q.is_empty() {
        return Some(0);
    }
    let lower: Vec<char> = path.to_lowercase().chars().collect();
    let name_at = path.rfind('/').map(|i| path[..=i].chars().count()).unwrap_or(0);
    let (mut qi, mut s, mut run) = (0, 0i64, 0i64);
    for (i, c) in lower.iter().enumerate() {
        if qi < q.len() && *c == q[qi] {
            qi += 1;
            run += 1;
            s += 1 + run * 2 + if i >= name_at { 3 } else { 0 };
        } else {
            run = 0;
        }
    }
    (qi == q.len()).then_some(s)
}

#[cfg(test)]
mod files_tests {
    use super::*;

    #[test]
    fn workspace_files() {
        let t = tempfile::tempdir().unwrap();
        let root = t.path();
        std::fs::create_dir_all(root.join("src/auth")).unwrap();
        std::fs::create_dir_all(root.join("node_modules/x")).unwrap();
        std::fs::write(root.join("src/auth/refresh.ts"), "export const x = 1;\n").unwrap();
        std::fs::write(root.join("node_modules/x/refresh.js"), "nope").unwrap();
        std::fs::write(root.join("blob.bin"), [0u8, 1, 2, 0]).unwrap();
        let f = find(root, "refr", 10).unwrap();
        assert_eq!(f["files"], json!(["src/auth/refresh.ts"]), "dependencies are not searched");
        let r = read(root, "src/auth/refresh.ts").unwrap();
        assert_eq!(r["text"], "export const x = 1;\n");
        assert_eq!(r["rel"], "src/auth/refresh.ts");
        assert_eq!(read(root, "blob.bin").unwrap()["binary"], true);
        assert!(read(root, "/etc/hostname").is_err(), "nothing outside the workspace");
        assert!(read(root, "../").is_err());
        let e = entries(root, "").unwrap();
        let names: Vec<&str> = e["entries"].as_array().unwrap().iter().map(|x| x["name"].as_str().unwrap()).collect();
        assert_eq!(names, ["node_modules", "src", "blob.bin"], "folders first");
    }
}
