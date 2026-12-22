//! What agents make that is not text: images, videos, sounds and 3D models of a workspace. The window reads them in
//! pieces through its own connection, so they show the same on this machine, over SSH and in a browser, and never from
//! outside the workspace.

use anyhow::{bail, Result};
use base64::Engine;
use serde_json::{json, Value};
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

/// One piece of a file
const PIECE: u64 = 1 << 20;
/// Larger ones are opened with another program
const MAX: u64 = 400 << 20;

/// What a file is to the window, and its type; None for what it does not show
pub fn kind(path: &Path) -> Option<(&'static str, &'static str)> {
    let ext = path.extension()?.to_str()?.to_ascii_lowercase();
    Some(match ext.as_str() {
        "png" => ("image", "image/png"),
        "jpg" | "jpeg" => ("image", "image/jpeg"),
        "webp" => ("image", "image/webp"),
        "gif" => ("image", "image/gif"),
        "avif" => ("image", "image/avif"),
        "bmp" => ("image", "image/bmp"),
        "svg" => ("image", "image/svg+xml"),
        "mp4" | "m4v" => ("video", "video/mp4"),
        "webm" => ("video", "video/webm"),
        "mov" => ("video", "video/quicktime"),
        "ogv" => ("video", "video/ogg"),
        "mp3" => ("audio", "audio/mpeg"),
        "wav" => ("audio", "audio/wav"),
        "ogg" | "oga" | "opus" => ("audio", "audio/ogg"),
        "flac" => ("audio", "audio/flac"),
        "m4a" => ("audio", "audio/mp4"),
        "glb" => ("model", "model/gltf-binary"),
        "gltf" => ("model", "model/gltf+json"),
        "stl" => ("model", "model/stl"),
        "obj" => ("model", "model/obj"),
        _ => return None,
    })
}

fn about(root: &Path, p: &Path) -> Option<Value> {
    let (kind, mime) = kind(p)?;
    let m = std::fs::metadata(p).ok().filter(|m| m.is_file())?;
    let time = m.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0.0, |d| d.as_millis() as f64);
    let rel = p.strip_prefix(root).unwrap_or(p).to_string_lossy().replace('\\', "/");
    Some(json!({"path": p.to_string_lossy(), "rel": rel, "kind": kind, "mime": mime, "size": m.len(), "time": time}))
}

/// Everything of the workspace the window can show, the newest first
pub fn list(root: &Path, limit: usize) -> Result<Value> {
    let root = crate::fs::real(root)?;
    let mut all: Vec<Value> = crate::fs::walk(&root).iter().filter_map(|p| about(&root, p)).collect();
    all.sort_by(|a, b| b["time"].as_f64().unwrap_or(0.0).total_cmp(&a["time"].as_f64().unwrap_or(0.0)));
    let total = all.len();
    all.truncate(limit);
    Ok(json!({"files": all, "total": total}))
}

/// Which of these paths (as an agent wrote them) are such files of the workspace; the others are left out
pub fn find(root: &Path, paths: &[String]) -> Result<Value> {
    let root = crate::fs::real(root)?;
    let mut out: Vec<Value> = vec![];
    for p in paths.iter().take(200) {
        let Some(v) = crate::fs::inside(&root, p).ok().and_then(|p| about(&root, &p)) else { continue };
        if !out.iter().any(|x| x["path"] == v["path"]) {
            out.push(v);
        }
    }
    Ok(json!({"files": out}))
}

/// A piece of one, from `at`; `end` says it is the last
pub fn read(root: &Path, path: &str, at: u64) -> Result<Value> {
    let p = crate::fs::inside(root, path)?;
    let Some((kind, mime)) = kind(&p) else { bail!("{} is not an image, a video, a sound or a 3D model", p.display()) };
    let mut f = std::fs::File::open(&p)?;
    let size = f.metadata()?.len();
    if size > MAX {
        bail!("{} is larger than {} MB: open it with another program", p.display(), MAX >> 20);
    }
    f.seek(SeekFrom::Start(at))?;
    let mut bytes = vec![];
    f.take(PIECE).read_to_end(&mut bytes)?;
    let end = bytes.is_empty() || at + bytes.len() as u64 >= size;
    Ok(json!({"kind": kind, "mime": mime, "size": size, "next": at + bytes.len() as u64, "end": end, "data": base64::engine::general_purpose::STANDARD.encode(&bytes)}))
}

/// A whole image as a `data:` URL, for a message
pub fn data_url(path: &Path) -> Result<String> {
    let Some(("image", mime)) = kind(path) else { bail!("{} is not an image", path.display()) };
    Ok(format!("data:{mime};base64,{}", base64::engine::general_purpose::STANDARD.encode(std::fs::read(path)?)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_media_and_only_inside() {
        let d = tempfile::tempdir().unwrap();
        let root = d.path().join("ws");
        std::fs::create_dir_all(root.join("art/node_modules")).unwrap();
        std::fs::write(d.path().join("outside.png"), b"x").unwrap();
        std::fs::write(root.join("art/cat.PNG"), vec![7u8; (PIECE + 10) as usize]).unwrap();
        std::fs::write(root.join("art/node_modules/dep.png"), b"x").unwrap();
        std::fs::write(root.join("notes.md"), b"x").unwrap();
        let l = list(&root, 10).unwrap();
        assert_eq!(l["total"], 1);
        assert_eq!((l["files"][0]["rel"].as_str().unwrap(), l["files"][0]["kind"].as_str().unwrap()), ("art/cat.PNG", "image"));
        let f = find(&root, &["art/cat.PNG".into(), "./art/cat.PNG".into(), "../outside.png".into(), "notes.md".into(), "none.png".into()]).unwrap();
        assert_eq!(f["files"].as_array().unwrap().len(), 1);
        let a = read(&root, "art/cat.PNG", 0).unwrap();
        assert_eq!((a["next"].as_u64().unwrap(), a["end"].as_bool().unwrap()), (PIECE, false));
        let b = read(&root, "art/cat.PNG", PIECE).unwrap();
        assert_eq!((b["next"].as_u64().unwrap(), b["end"].as_bool().unwrap()), (PIECE + 10, true));
        assert!(read(&root, "../outside.png", 0).is_err());
        assert!(read(&root, "notes.md", 0).is_err());
    }
}
