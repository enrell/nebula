//! What each message made of a workspace's files, to go back to before it. The folder is looked at when a message is
//! sent and when its agent stops: what is different then is what that turn changed, whoever wrote it (the agent's own
//! tools, a command, a subagent), on every engine. The contents are kept in nebula's own folder, never in the project's
//! git; what git ignores is not looked at.
//!
//! Several agents and the person work in the same folder, so going back never puts a whole folder back: only the files
//! this conversation changed, and of those the ones somebody else touched since are said, and left unless asked for.

use crate::catalog::{write_atomic, write_private};
use anyhow::{bail, Context, Result};
use parking_lot::Mutex;
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Weak};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

/// More files than this is a home folder or a disk, not a project
const FILES: usize = 50_000;
/// What is kept of a folder at first, and the largest file: less when there is too much of it
const TOTAL: u64 = 300 << 20;
const LARGEST: [u64; 3] = [20 << 20, 2 << 20, 256 << 10];
/// Made by programs, whether git is told or not
const NEVER: &[&str] = &[".git", ".nebula", "node_modules", ".venv", "__pycache__", ".gradle", ".next", ".cache", ".svelte-kit"];
/// The messages of one conversation there is a way back to
const SPANS: usize = 300;
/// A workspace nobody sent a message in for this long is forgotten
const FORGET: Duration = Duration::from_secs(60 * 24 * 3600);

/// What a path had
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum What {
    Absent,
    Kept { hash: String, exec: bool },
    /// there, but too large or not readable: known to have changed, never put back
    Aside { size: u64, at: u64 },
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct Seen {
    what: What,
    size: u64,
    /// when it was written, and when it was read here
    at: u64,
    read: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct Change {
    seq: u64,
    path: String,
    before: What,
    after: What,
}

/// A stretch of a session's work: what changed after `from`, up to `to`
#[derive(Debug, Clone, Serialize, Deserialize)]
struct Span {
    message: String,
    /// the message's text, hashed: an engine can give it another id when the conversation is read back
    mark: String,
    from: u64,
    to: Option<u64>,
    /// the look at the folder took too long, and the agent began before it ended
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    late: bool,
    /// sent in the middle of the turn of the message before
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    joined: bool,
    /// nebula closed before the agent stopped: what changed until it opened again may be anybody's
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    cut: bool,
}

#[derive(Default, Serialize, Deserialize)]
#[serde(default)]
struct Book {
    dir: PathBuf,
    seq: u64,
    log: Vec<Change>,
    spans: HashMap<String, Vec<Span>>,
    undo: HashMap<String, Undo>,
}

struct State {
    book: Book,
    index: BTreeMap<String, Seen>,
    /// why this folder is not kept
    off: Option<String>,
}

pub struct History {
    dir: PathBuf,
    root: PathBuf,
    st: Mutex<State>,
}

/// How a message is found: its id, or its text and how many of the same text come after it
#[derive(Debug, Clone, Default)]
pub struct At {
    pub message: String,
    pub mark: String,
    pub after: usize,
}

/// One file going back
#[derive(Debug, Clone)]
pub struct Back {
    pub path: String,
    pub now: What,
    pub to: What,
    /// somebody else changed it too
    pub doubt: bool,
}

#[derive(Debug, Default)]
pub struct Plan {
    /// false when the folder was not looked at then
    pub known: bool,
    pub why: Option<String>,
    pub late: bool,
    pub files: Vec<Back>,
    /// changed, but too large to have been kept
    pub aside: Vec<String>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
struct Undo {
    /// path, what it had before going back, what going back made of it
    files: Vec<(String, What, What)>,
    spans: Vec<Span>,
}

fn ms(t: SystemTime) -> u64 {
    t.duration_since(UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0)
}

fn nanos(m: &std::fs::Metadata) -> u64 {
    m.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map(|d| d.as_nanos() as u64).unwrap_or(0)
}

#[cfg(unix)]
fn exec(m: &std::fs::Metadata) -> bool {
    std::os::unix::fs::PermissionsExt::mode(&m.permissions()) & 0o100 != 0
}
#[cfg(not(unix))]
fn exec(_: &std::fs::Metadata) -> bool {
    false
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// A message's text as a mark: the same however an engine gives it back, without what nebula wrote after it
pub fn mark(text: &str) -> String {
    let end = ["Files attached by the user: ", "<image-comment image=\""].iter().filter_map(|s| text.find(s)).min().unwrap_or(text.len());
    let text = &text[..end];
    hex(&Sha256::digest(text.split_whitespace().collect::<Vec<_>>().join(" ").as_bytes())[..8])
}

fn base() -> PathBuf {
    crate::state::config_dir().join("history")
}

fn json<T: serde::de::DeserializeOwned>(p: &Path) -> Option<T> {
    std::fs::read(p).ok().and_then(|b| serde_json::from_slice(&b).ok())
}

impl History {
    /// The one of a folder: whoever has it open shares it
    pub fn open(dir: &Path) -> Arc<History> {
        static OPEN: Mutex<BTreeMap<PathBuf, Weak<History>>> = Mutex::new(BTreeMap::new());
        let mut open = OPEN.lock();
        if let Some(h) = open.get(dir).and_then(Weak::upgrade) {
            return h;
        }
        let h = Arc::new(History::at(dir, base().join(hex(&Sha256::digest(dir.to_string_lossy().as_bytes())[..12]))));
        open.insert(dir.to_path_buf(), Arc::downgrade(&h));
        h
    }

    fn at(dir: &Path, root: PathBuf) -> History {
        let index: Option<BTreeMap<String, Seen>> = json(&root.join("index.json"));
        let mut book: Book = json(&root.join("book.json")).unwrap_or_default();
        if index.is_none() {
            // without what the files were, what changed since is not known either
            book = Book { seq: book.seq, ..Default::default() };
        }
        let next = book.seq + 1;
        for s in book.spans.values_mut().flatten().filter(|s| s.to.is_none()) {
            (s.to, s.cut) = (Some(next), true);
        }
        book.dir = dir.to_path_buf();
        History { dir: dir.to_path_buf(), root, st: Mutex::new(State { book, index: index.unwrap_or_default(), off: None }) }
    }

    fn object(&self, hash: &str) -> PathBuf {
        self.root.join("objects").join(&hash[..2]).join(&hash[2..])
    }

    fn keep(&self, bytes: &[u8]) -> Result<String> {
        let hash = hex(&Sha256::digest(bytes));
        let at = self.object(&hash);
        if !at.exists() {
            let mut z = flate2::write::DeflateEncoder::new(vec![], flate2::Compression::fast());
            z.write_all(bytes)?;
            write_private(&at, &z.finish()?)?;
        }
        Ok(hash)
    }

    fn kept(&self, hash: &str) -> Result<Vec<u8>> {
        let mut out = vec![];
        flate2::read::DeflateDecoder::new(std::fs::File::open(self.object(hash))?).read_to_end(&mut out)?;
        if hex(&Sha256::digest(&out)) != hash {
            bail!("the copy kept of it is damaged");
        }
        Ok(out)
    }

    fn save(&self, st: &State, index: bool) -> Result<()> {
        if index {
            write_private(&self.root.join("index.json"), &serde_json::to_vec(&st.index)?)?;
        }
        write_private(&self.root.join("book.json"), &serde_json::to_vec(&st.book)?)
    }

    /// The project's files, by their path in it, and the folders that could not be read
    fn walk(&self) -> Result<(BTreeMap<String, std::fs::Metadata>, Vec<String>)> {
        let ours = base();
        let made: &[&str] = if crate::unreal::project(&self.dir).is_some() { crate::unreal::GENERATED } else { &[] };
        let mut w = ignore::WalkBuilder::new(&self.dir);
        w.hidden(false).ignore(false).require_git(false).filter_entry(move |e| {
            let name = e.file_name().to_string_lossy();
            e.depth() == 0 || !(NEVER.contains(&name.as_ref()) || (e.depth() == 1 && made.contains(&name.as_ref())) || e.path() == ours)
        });
        let rel = |p: &Path| p.strip_prefix(&self.dir).ok().and_then(Path::to_str).map(|r| r.replace('\\', "/"));
        let (mut files, mut unread) = (BTreeMap::new(), vec![]);
        for e in w.build() {
            let e = match e {
                Ok(e) => e,
                Err(e) => {
                    unread.extend(path_of(&e).and_then(|p| rel(&p)));
                    continue;
                }
            };
            if !e.file_type().is_some_and(|t| t.is_file()) {
                continue;
            }
            let (Some(path), Ok(m)) = (rel(e.path()), e.metadata()) else { continue };
            files.insert(path, m);
            if files.len() > FILES {
                bail!("this folder has more than {FILES} files");
            }
        }
        Ok((files, unread))
    }

    /// Looks at the folder: what is different from the last time goes in the log
    fn scan(&self, st: &mut State) -> Result<u64> {
        if let Some(why) = &st.off {
            bail!("{why}");
        }
        let (files, unread) = self.walk().inspect_err(|e| st.off = Some(e.to_string()))?;
        let Some(largest) = LARGEST.into_iter().find(|l| files.values().map(|m| m.len()).filter(|s| s <= l).sum::<u64>() <= TOTAL) else {
            st.off = Some("this folder is too large".into());
            bail!("this folder is too large");
        };
        let (first, seq) = (st.index.is_empty() && st.book.seq == 0, st.book.seq + 1);
        let mut changes = vec![];
        let mut touched = false;
        for (path, m) in &files {
            let (size, at, x) = (m.len(), nanos(m), exec(m));
            let was = st.index.get(path);
            // one written as it was read may have been written again at the same time
            let same = was.is_some_and(|s| s.size == size && s.at == at && s.at / 1_000_000 + 2000 < s.read && !matches!(s.what, What::Kept { exec, .. } if exec != x));
            if same {
                continue;
            }
            touched = true;
            let read = ms(SystemTime::now());
            let aside = What::Aside { size, at };
            let what = if size > largest {
                aside
            } else {
                match std::fs::read(self.dir.join(path)) {
                    Ok(b) => What::Kept { hash: self.keep(&b)?, exec: x },
                    Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
                    // held by another program
                    Err(_) => aside,
                }
            };
            let before = was.map(|s| s.what.clone()).unwrap_or(What::Absent);
            if before != what && !first {
                changes.push(Change { seq, path: path.clone(), before, after: what.clone() });
            }
            st.index.insert(path.clone(), Seen { what, size, at, read });
        }
        let gone: Vec<String> = st.index.keys().filter(|p| !files.contains_key(*p) && !unread.iter().any(|d| d.is_empty() || p.starts_with(&format!("{d}/")))).cloned().collect();
        for path in gone {
            touched = true;
            let before = st.index.remove(&path).map(|s| s.what).unwrap_or(What::Absent);
            // still there, and ignored from now on
            if self.dir.join(&path).symlink_metadata().is_err() {
                changes.push(Change { seq, path, before, after: What::Absent });
            }
        }
        // files that were ignored until now are not new
        if changes.iter().any(|c| c.path.rsplit('/').next() == Some(".gitignore")) {
            for c in changes.iter_mut().filter(|c| c.before == What::Absent) {
                if !c.path.ends_with(".gitignore") {
                    c.before = What::Aside { size: 0, at: 0 };
                }
            }
        }
        st.book.seq = seq;
        st.book.log.extend(changes);
        self.save(st, touched || first)?;
        Ok(seq)
    }

    /// Looks at the folder now, so the next message does not wait for the first look
    pub fn look_ahead(&self) {
        let _ = self.scan(&mut self.st.lock());
    }

    /// A message is about to be sent. `late`: whoever waited for this went on already.
    pub fn begin(&self, session: &str, mark: &str, late: &AtomicBool) -> Result<()> {
        let mut st = self.st.lock();
        let seq = self.scan(&mut st)?;
        let spans = st.book.spans.entry(session.to_string()).or_default();
        let before = spans.last_mut().filter(|s| s.to.is_none());
        let joined = before.is_some();
        if let Some(s) = before {
            s.to = Some(seq);
        }
        spans.push(Span { message: String::new(), mark: mark.into(), from: seq, to: None, late: late.load(Ordering::SeqCst), joined, cut: false });
        let extra = spans.len().saturating_sub(SPANS);
        spans.drain(..extra);
        st.book.undo.remove(session);
        self.save(&st, false)
    }

    /// The id the message got
    pub fn name(&self, session: &str, message: &str) {
        let mut st = self.st.lock();
        if let Some(s) = st.book.spans.get_mut(session).and_then(|s| s.last_mut()).filter(|s| s.message.is_empty()) {
            s.message = message.to_string();
        }
        let _ = self.save(&st, false);
    }

    /// The message was not sent after all
    pub fn cancel(&self, session: &str) {
        let mut st = self.st.lock();
        if let Some(s) = st.book.spans.get_mut(session).filter(|s| s.last().is_some_and(|s| s.message.is_empty())) {
            if s.pop().is_some_and(|s| s.joined) {
                if let Some(s) = s.last_mut() {
                    s.to = None;
                }
            }
        }
        let _ = self.save(&st, false);
    }

    /// The agent works again without a message: something it left running ended
    pub fn resume(&self, session: &str) {
        let mut st = self.st.lock();
        let seq = st.book.seq;
        let Some(spans) = st.book.spans.get_mut(session) else { return };
        if let Some(last) = spans.last().filter(|s| s.to.is_some()).cloned() {
            spans.push(Span { from: seq, to: None, joined: false, cut: false, ..last });
        }
    }

    /// The agent stopped; `message` is the last one it was sent, for a span whose message has no id yet. `still` says
    /// whether nothing began meanwhile.
    pub fn end(&self, session: &str, message: &str, still: &dyn Fn() -> bool) -> Result<()> {
        let mut st = self.st.lock();
        if !still() || !st.book.spans.get(session).and_then(|s| s.last()).is_some_and(|s| s.to.is_none()) {
            return Ok(());
        }
        let seq = self.scan(&mut st)?;
        if let Some(spans) = st.book.spans.get_mut(session) {
            let new = spans.iter().all(|s| s.message != message);
            if let Some(s) = spans.last_mut() {
                s.to = Some(seq);
                if new && s.message.is_empty() {
                    s.message = message.into();
                }
            }
        }
        self.save(&st, false)
    }

    /// Where the first of these messages that is known begins, and whether it is the first of them
    fn first(st: &State, session: &str, at: &[At]) -> Option<(usize, bool)> {
        at.iter().enumerate().find_map(|(n, at)| Some((Self::start(st, session, at)?, n == 0)))
    }

    fn start(st: &State, session: &str, at: &At) -> Option<usize> {
        let spans = st.book.spans.get(session)?;
        if let Some(i) = spans.iter().position(|s| !at.message.is_empty() && s.message == at.message) {
            return Some(i);
        }
        // several spans can be of one message
        let starts = (0..spans.len()).filter(|&i| i == 0 || spans[i].message.is_empty() || spans[i - 1].message != spans[i].message);
        starts.filter(|&i| spans[i].mark == at.mark).rev().nth(at.after)
    }

    /// What going back to before the first of these messages (it and the ones after it) changes. `whose` says, of a file changed while another agent worked too,
    /// whether it was this session (None: it cannot tell).
    pub fn plan(&self, session: &str, at: &[At], whose: &dyn Fn(&str) -> Option<bool>) -> Plan {
        let mut st = self.st.lock();
        self.look(&mut st, session, at, whose)
    }

    fn look(&self, st: &mut State, session: &str, at: &[At], whose: &dyn Fn(&str) -> Option<bool>) -> Plan {
        if let Err(e) = self.scan(st) {
            return Plan { why: Some(e.to_string()), ..Default::default() };
        }
        let Some((first, known)) = Self::first(st, session, at) else { return Plan::default() };
        let mine = &st.book.spans[session][first..];
        let within = |s: &Span, seq: u64| seq > s.from && s.to.is_none_or(|to| seq <= to);
        let others: Vec<&Span> = st.book.spans.iter().filter(|(s, _)| *s != session).flat_map(|(_, s)| s).collect();
        struct Path {
            to: What,
            last: What,
            doubt: bool,
        }
        let mut paths: BTreeMap<&str, Path> = BTreeMap::new();
        for c in st.book.log.iter().filter(|c| mine.iter().any(|s| within(s, c.seq))) {
            let whose = if others.iter().any(|s| within(s, c.seq)) { whose(&c.path) } else { Some(true) };
            if whose == Some(false) {
                continue;
            }
            let p = paths.entry(&c.path).or_insert_with(|| Path { to: c.before.clone(), last: c.before.clone(), doubt: false });
            p.doubt |= whose.is_none() || p.last != c.before || mine.iter().any(|s| s.cut && s.to == Some(c.seq));
            p.last = c.after.clone();
        }
        let mut plan = Plan { known, late: mine.iter().any(|s| s.late), ..Default::default() };
        for (path, p) in paths {
            let now = st.index.get(path).map(|s| s.what.clone()).unwrap_or(What::Absent);
            if now == p.to {
                continue;
            }
            if matches!(now, What::Aside { .. }) || matches!(p.to, What::Aside { .. }) {
                plan.aside.push(path.to_string());
            } else {
                plan.files.push(Back { path: path.to_string(), doubt: p.doubt || now != p.last, now, to: p.to });
            }
        }
        plan
    }

    /// Goes back: the files, unless `files` is false, and the ones somebody else touched too when `doubts`. What could
    /// not be written, and why.
    pub fn back(&self, session: &str, at: &[At], files: bool, doubts: bool, whose: &dyn Fn(&str) -> Option<bool>) -> Result<Vec<String>> {
        let mut st = self.st.lock();
        let plan = if files { self.look(&mut st, session, at, whose) } else { Plan::default() };
        let mut undo = Undo { files: vec![], spans: st.book.spans.get(session).cloned().unwrap_or_default() };
        let mut failed = vec![];
        for f in plan.files.into_iter().filter(|f| doubts || !f.doubt) {
            match self.put(&f.path, &f.to) {
                Ok(()) => undo.files.push((f.path, f.now, f.to)),
                Err(e) => failed.push(format!("{}: {e:#}", f.path)),
            }
        }
        if let Some((first, _)) = Self::first(&st, session, at) {
            let spans = st.book.spans.get_mut(session).expect("found in it");
            let before = first.checked_sub(1).map(|i| (spans[i].message.clone(), spans[i].mark.clone()));
            match before.filter(|_| !files) {
                // the files stay as they are: what changed them counts as the message's before
                Some((message, mark)) => spans[first..].iter_mut().for_each(|s| (s.message, s.mark) = (message.clone(), mark.clone())),
                None => spans.truncate(first),
            }
        }
        st.book.undo.insert(session.to_string(), undo);
        if self.scan(&mut st).is_err() {
            self.save(&st, false)?;
        }
        Ok(failed)
    }

    /// Takes the last way back back. What changed since stays as it is, and is named.
    pub fn undo(&self, session: &str) -> Result<Vec<String>> {
        let mut st = self.st.lock();
        let Some(undo) = st.book.undo.remove(session) else { return Ok(vec![]) };
        let mut left = vec![];
        if !undo.files.is_empty() {
            self.scan(&mut st)?;
        }
        for (path, was, made) in undo.files {
            let now = st.index.get(&path).map(|s| s.what.clone()).unwrap_or(What::Absent);
            if now != made {
                left.push(format!("{path}: it changed since"));
            } else if let Err(e) = self.put(&path, &was) {
                left.push(format!("{path}: {e:#}"));
            }
        }
        st.book.spans.insert(session.to_string(), undo.spans);
        if self.scan(&mut st).is_err() {
            self.save(&st, false)?;
        }
        Ok(left)
    }

    fn put(&self, path: &str, what: &What) -> Result<()> {
        let to = self.dir.join(path);
        // a folder on the way may have become a link to somewhere else
        let mut up = to.parent();
        while let Some(d) = up.filter(|d| *d != self.dir) {
            if d.symlink_metadata().is_ok_and(|m| !m.is_dir()) {
                bail!("{} is not a folder any more", d.display());
            }
            up = d.parent();
        }
        match what {
            What::Absent => {
                std::fs::remove_file(&to)?;
                // the folders made for it go with it, when nothing else is in them
                let mut up = to.parent();
                while let Some(d) = up.filter(|d| *d != self.dir && std::fs::remove_dir(d).is_ok()) {
                    up = d.parent();
                }
            }
            What::Kept { hash, exec: x } => {
                let bytes = self.kept(hash).context("its copy cannot be read")?;
                if to.is_dir() {
                    bail!("a folder has its name now");
                }
                write_atomic(&to, &bytes)?;
                #[cfg(unix)]
                if *x {
                    use std::os::unix::fs::PermissionsExt;
                    let mode = std::fs::metadata(&to)?.permissions().mode();
                    std::fs::set_permissions(&to, std::fs::Permissions::from_mode(mode | ((mode & 0o444) >> 2)))?;
                }
                #[cfg(not(unix))]
                let _ = x;
            }
            What::Aside { .. } => bail!("it was not kept"),
        }
        Ok(())
    }

    /// Lets go of what no agent can go back to
    pub fn tidy(&self, sessions: &HashSet<String>) {
        let mut st = self.st.lock();
        let st = &mut *st;
        st.book.spans.retain(|s, spans| sessions.contains(s) && !spans.is_empty());
        st.book.undo.retain(|s, _| sessions.contains(s));
        let from = st.book.spans.values().flatten().map(|s| s.from).min().unwrap_or(u64::MAX);
        st.book.log.retain(|c| c.seq > from);
        let mut used: BTreeSet<&str> = BTreeSet::new();
        let undone = st.book.undo.values().flat_map(|u| &u.files).flat_map(|(_, a, b)| [a, b]);
        for w in st.book.log.iter().flat_map(|c| [&c.before, &c.after]).chain(st.index.values().map(|s| &s.what)).chain(undone) {
            if let What::Kept { hash, .. } = w {
                used.insert(hash);
            }
        }
        for d in std::fs::read_dir(self.root.join("objects")).into_iter().flatten().flatten() {
            let two = d.file_name().to_string_lossy().to_string();
            for f in std::fs::read_dir(d.path()).into_iter().flatten().flatten() {
                if !used.contains(format!("{two}{}", f.file_name().to_string_lossy()).as_str()) {
                    let _ = std::fs::remove_file(f.path());
                }
            }
        }
        let _ = self.save(st, false);
    }
}

fn path_of(e: &ignore::Error) -> Option<PathBuf> {
    match e {
        ignore::Error::WithPath { path, .. } => Some(path.clone()),
        ignore::Error::WithDepth { err, .. } | ignore::Error::WithLineNumber { err, .. } => path_of(err),
        _ => None,
    }
}

/// The workspaces nobody went back to in a long time: their copies go
pub fn forget_old() {
    for d in std::fs::read_dir(base()).into_iter().flatten().flatten() {
        let old = std::fs::metadata(d.path().join("book.json")).and_then(|m| m.modified()).ok().and_then(|t| t.elapsed().ok()).is_some_and(|e| e > FORGET);
        if old {
            let _ = std::fs::remove_dir_all(d.path());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct T {
        _t: tempfile::TempDir,
        dir: PathBuf,
        h: History,
    }

    fn here() -> T {
        let t = tempfile::tempdir().unwrap();
        let dir = t.path().join("app");
        std::fs::create_dir_all(dir.join("src")).unwrap();
        std::fs::write(dir.join("a.txt"), "one").unwrap();
        std::fs::write(dir.join("src/b.txt"), "b").unwrap();
        std::fs::write(dir.join(".gitignore"), "secret\n").unwrap();
        std::fs::write(dir.join("secret"), "s").unwrap();
        let h = History::at(&dir, t.path().join("kept"));
        T { _t: t, dir, h }
    }

    impl T {
        fn write(&self, p: &str, s: &str) {
            let p = self.dir.join(p);
            std::fs::create_dir_all(p.parent().unwrap()).unwrap();
            std::fs::write(p, s).unwrap();
        }
        fn read(&self, p: &str) -> Option<String> {
            std::fs::read_to_string(self.dir.join(p)).ok()
        }
        fn begin(&self, s: &str, id: &str) {
            self.h.begin(s, &mark(id), &AtomicBool::new(false)).unwrap();
            self.h.name(s, id);
        }
        fn turn(&self, s: &str, id: &str, f: impl FnOnce()) {
            self.begin(s, id);
            f();
            self.h.end(s, id, &|| true).unwrap();
        }
        fn plan(&self, s: &str, id: &str) -> Vec<(String, bool)> {
            self.h.plan(s, &at(id), &|_| None).files.into_iter().map(|f| (f.path, f.doubt)).collect()
        }
        fn back(&self, s: &str, id: &str) -> Vec<String> {
            self.h.back(s, &at(id), true, false, &|_| None).unwrap()
        }
    }

    fn at(id: &str) -> [At; 1] {
        [At { message: id.into(), mark: mark(id), after: 0 }]
    }

    #[test]
    fn back_to_before_a_message_and_forth() {
        let t = here();
        t.turn("s", "m1", || t.write("a.txt", "two"));
        t.turn("s", "m2", || {
            t.write("a.txt", "three");
            t.write("new/deep/c.txt", "c");
            std::fs::remove_file(t.dir.join("src/b.txt")).unwrap();
        });
        assert_eq!(t.plan("s", "m2"), [("a.txt".into(), false), ("new/deep/c.txt".into(), false), ("src/b.txt".into(), false)]);
        assert!(t.back("s", "m2").is_empty());
        assert_eq!((t.read("a.txt").as_deref(), t.read("src/b.txt").as_deref()), (Some("two"), Some("b")));
        assert!(!t.dir.join("new").exists(), "the folders made for it go too");
        assert!(t.h.undo("s").unwrap().is_empty());
        assert_eq!((t.read("a.txt").as_deref(), t.read("new/deep/c.txt").as_deref(), t.read("src/b.txt")), (Some("three"), Some("c"), None));
        // twice in a row, and to the first one
        t.back("s", "m2");
        assert_eq!(t.plan("s", "m1"), [("a.txt".into(), false)]);
        t.back("s", "m1");
        assert_eq!(t.read("a.txt").as_deref(), Some("one"));
        assert_eq!(t.read("secret").as_deref(), Some("s"));
    }

    #[test]
    fn what_others_changed_stays() {
        let t = here();
        t.turn("s", "m1", || {
            t.write("a.txt", "agent");
            t.write("mine.txt", "agent");
        });
        // the person goes on with one of them
        t.write("a.txt", "agent and person");
        t.write("person.txt", "p");
        assert_eq!(t.plan("s", "m1"), [("a.txt".into(), true), ("mine.txt".into(), false)]);
        t.back("s", "m1");
        assert_eq!((t.read("a.txt").as_deref(), t.read("mine.txt"), t.read("person.txt").as_deref()), (Some("agent and person"), None, Some("p")));
        // two agents at once: only what is known to be this one's
        t.begin("s", "m2");
        t.begin("o", "n1");
        t.write("x.txt", "x");
        t.write("y.txt", "y");
        t.h.end("s", "", &|| true).unwrap();
        t.h.end("o", "", &|| true).unwrap();
        let p = t.h.plan("s", &at("m2"), &|f| match f {
            "x.txt" => Some(true),
            _ => Some(false),
        });
        assert_eq!(p.files.iter().map(|f| (f.path.as_str(), f.doubt)).collect::<Vec<_>>(), [("x.txt", false)]);
        assert_eq!(t.plan("s", "m2"), [("x.txt".into(), true), ("y.txt".into(), true)]);
    }

    #[test]
    fn kept_files_belong_to_the_message_before() {
        let t = here();
        t.turn("s", "m1", || t.write("a.txt", "two"));
        t.turn("s", "m2", || t.write("a.txt", "three"));
        t.h.back("s", &at("m2"), false, false, &|_| None).unwrap();
        assert_eq!(t.read("a.txt").as_deref(), Some("three"));
        t.back("s", "m1");
        assert_eq!(t.read("a.txt").as_deref(), Some("one"));
    }

    #[test]
    fn found_by_its_text_and_after_a_restart() {
        let t = here();
        for (i, v) in ["two", "three", "four"].iter().enumerate() {
            t.h.begin("s", &mark("go  on"), &AtomicBool::new(false)).unwrap();
            t.h.name("s", &format!("live-{i}"));
            t.write("a.txt", v);
            t.h.end("s", "", &|| true).unwrap();
        }
        // a turn it began by itself belongs to the last message
        t.h.resume("s");
        t.write("later.txt", "l");
        t.h.end("s", "", &|| true).unwrap();
        let h = History::at(&t.dir, t.h.root.clone());
        let read_back = [At { message: "ag-7".into(), mark: mark("go on"), after: 1 }];
        assert_eq!(h.plan("s", &read_back, &|_| None).files.len(), 2);
        h.back("s", &read_back, true, false, &|_| None).unwrap();
        assert_eq!((t.read("a.txt").as_deref(), t.read("later.txt")), (Some("two"), None));
        assert!(!h.plan("s", &[At { message: "x".into(), mark: mark("never said"), after: 0 }], &|_| None).known);
        h.tidy(&HashSet::from(["s".to_string()]));
        h.back("s", &[At { message: String::new(), mark: mark("go on"), after: 0 }], true, false, &|_| None).unwrap();
        assert_eq!(t.read("a.txt").as_deref(), Some("one"), "what is still needed is not tidied away");
        h.tidy(&HashSet::new());
        assert!(h.st.lock().book.log.is_empty());
    }

    #[test]
    fn a_message_in_the_middle_and_a_close_in_the_middle() {
        let t = here();
        t.begin("s", "m1");
        t.write("a.txt", "two");
        // one that was not sent after all: the turn goes on as it was
        t.h.begin("s", "x", &AtomicBool::new(false)).unwrap();
        t.h.cancel("s");
        t.write("b.txt", "b");
        t.begin("s", "m2");
        t.write("c.txt", "c");
        // the turn that ended before m2 does not end m2's
        t.h.end("s", "", &|| false).unwrap();
        assert_eq!(t.plan("s", "m2"), [("c.txt".into(), false)]);
        assert_eq!(t.plan("s", "m1").len(), 3);
        // a message from before there was a history, and one that has it after it
        let p = t.h.plan("s", &[At { message: "old".into(), mark: mark("old"), after: 0 }, at("m2")[0].clone()], &|_| None);
        assert_eq!((p.known, p.files.len()), (false, 1));
        // nebula closed: who changed what since is not known
        let h = History::at(&t.dir, t.h.root.clone());
        t.write("d.txt", "d");
        let p = h.plan("s", &at("m2"), &|_| None);
        assert_eq!(p.files.iter().map(|f| (f.path.as_str(), f.doubt)).collect::<Vec<_>>(), [("c.txt", false), ("d.txt", true)]);
    }

    #[test]
    fn marks() {
        assert_eq!(mark("fix  it\n"), mark("fix it\n\nFiles attached by the user: /a/b.txt"));
        assert_eq!(mark("look"), mark("look\n\n<image-comment image=\"1\" name=\"a\">\nhere\n</image-comment>"));
        assert_ne!(mark("look"), mark("look here"));
    }

    #[test]
    fn ignored_files_are_never_new() {
        let t = here();
        t.turn("s", "m1", || t.write(".gitignore", ""));
        let p = t.h.plan("s", &at("m1"), &|_| None);
        assert_eq!(p.files.iter().map(|f| f.path.as_str()).collect::<Vec<_>>(), [".gitignore"]);
        assert_eq!(p.aside, ["secret"]);
        t.back("s", "m1");
        assert_eq!((t.read(".gitignore").as_deref(), t.read("secret").as_deref()), (Some("secret\n"), Some("s")));
    }

    #[test]
    fn large_files_are_named_and_left() {
        let t = here();
        t.turn("s", "m1", || std::fs::write(t.dir.join("big.bin"), vec![0u8; (LARGEST[0] + 1) as usize]).unwrap());
        let p = t.h.plan("s", &at("m1"), &|_| None);
        assert!(p.known && p.files.is_empty());
        assert_eq!(p.aside, ["big.bin"]);
    }

    #[cfg(unix)]
    #[test]
    fn never_through_a_link() {
        let t = here();
        t.turn("s", "m1", || t.write("src/b.txt", "agent"));
        let out = t._t.path().join("out");
        std::fs::create_dir(&out).unwrap();
        std::fs::write(out.join("b.txt"), "someone's").unwrap();
        std::fs::remove_dir_all(t.dir.join("src")).unwrap();
        std::os::unix::fs::symlink(&out, t.dir.join("src")).unwrap();
        assert_eq!(t.h.back("s", &at("m1"), true, true, &|_| None).unwrap().len(), 1);
        assert_eq!(std::fs::read_to_string(out.join("b.txt")).unwrap(), "someone's");
        // a program stays one
        use std::os::unix::fs::PermissionsExt;
        let run = t.dir.join("run.sh");
        std::fs::write(&run, "#!").unwrap();
        std::fs::set_permissions(&run, std::fs::Permissions::from_mode(0o755)).unwrap();
        t.turn("s", "m2", || std::fs::remove_file(&run).unwrap());
        t.back("s", "m2");
        assert_eq!(std::fs::metadata(&run).unwrap().permissions().mode() & 0o111, 0o111);
    }
}
