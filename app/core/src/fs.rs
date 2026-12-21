//! The folders of the machine nebula-core runs on, for choosing a workspace there (over SSH the window's own folder
//! picker only knows the window's machine). Folder names only: no file is read, and nothing but a new folder is
//! written.

use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::path::PathBuf;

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

/// a folder's subfolders, sorted, hidden ones only when asked; each says whether it is already a nebula workspace or
/// a git repository
pub fn list(dir: &str, hidden: bool) -> Result<Value> {
    let dir = expand(dir);
    let dir = dir.canonicalize().with_context(|| format!("no folder {}", dir.display()))?;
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
    let parent = expand(parent).canonicalize().map_err(|e| anyhow!("no folder {parent}: {e}"))?;
    let path = parent.join(name);
    std::fs::create_dir(&path).with_context(|| format!("cannot make {}", path.display()))?;
    Ok(path.to_string_lossy().to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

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
