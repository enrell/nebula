//! What the board does with git: a branch and a worktree of its own for each task, and nothing on the person's own
//! branch or their remote until they ask. Every merge is worked out before any file of theirs is touched.

use crate::cli;
use anyhow::{bail, Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

const SECS: u64 = 120;

async fn out(dir: &Path, args: &[&str]) -> Result<cli::Output> {
    // no pager, no editor and no question: nobody would answer them
    let mut all = vec!["--no-pager", "-c", "core.quotePath=false", "-c", "core.editor=true"];
    all.extend(args);
    cli::run("git", &all, Some(dir), SECS).await
}

/// A git command that has to work: what it printed, or what it complained about
pub async fn git(dir: &Path, args: &[&str]) -> Result<String> {
    let o = out(dir, args).await?;
    if !o.ok {
        let said = if o.stderr.trim().is_empty() { o.stdout.trim() } else { o.stderr.trim() };
        bail!("git {}: {}", args.first().unwrap_or(&""), said.trim_start_matches("fatal: "));
    }
    Ok(o.stdout.trim_end().to_string())
}

/// Where a project stands: its repository, the branch checked out in it and what is not committed
#[derive(Debug, Clone)]
pub struct Repo {
    pub top: PathBuf,
    /// the project's folder inside it ("" when it is the whole repository)
    pub prefix: String,
    /// "" when no branch is checked out
    pub branch: String,
    pub dirty: usize,
}

pub async fn repo(dir: &Path) -> Option<Repo> {
    let top = PathBuf::from(git(dir, &["rev-parse", "--show-toplevel"]).await.ok()?);
    // a repository without a commit has nothing to branch from
    git(dir, &["rev-parse", "--verify", "HEAD"]).await.ok()?;
    let prefix = git(dir, &["rev-parse", "--show-prefix"]).await.unwrap_or_default().trim_end_matches('/').to_string();
    let branch = git(dir, &["symbolic-ref", "--short", "-q", "HEAD"]).await.unwrap_or_default();
    let dirty = git(dir, &["status", "--porcelain"]).await.unwrap_or_default().lines().filter(|l| !l.ends_with(" .nebula/")).count();
    Some(Repo { top, prefix, branch, dirty })
}

/// nebula's own folder stays out of the repository, without a change to the project's .gitignore
pub async fn exclude_nebula(dir: &Path) -> Result<()> {
    exclude(dir, ".nebula/app", ".nebula/").await
}

/// A path that must never be committed by nebula: `pattern` is written when git does not ignore `path` already
pub async fn exclude(dir: &Path, path: &str, pattern: &str) -> Result<()> {
    if out(dir, &["check-ignore", "-q", path]).await?.ok || out(dir, &["ls-files", "--error-unmatch", path]).await?.ok {
        return Ok(());
    }
    let file = dir.join(git(dir, &["rev-parse", "--git-path", "info/exclude"]).await?);
    let mut text = std::fs::read_to_string(&file).unwrap_or_default();
    if !text.is_empty() && !text.ends_with('\n') {
        text.push('\n');
    }
    text.push_str(pattern);
    text.push('\n');
    if let Some(d) = file.parent() {
        std::fs::create_dir_all(d)?;
    }
    std::fs::write(&file, text).with_context(|| format!("writing {}", file.display()))
}

/// A new branch from `base` in a worktree of its own
pub async fn add_worktree(repo: &Path, path: &Path, branch: &str, base: &str) -> Result<()> {
    if let Some(d) = path.parent() {
        std::fs::create_dir_all(d)?;
    }
    let p = path.to_string_lossy();
    git(repo, &["worktree", "prune"]).await?;
    // the branch is there when the worktree was lost: the work in it goes on
    if git(repo, &["rev-parse", "--verify", "-q", &format!("refs/heads/{branch}")]).await.is_ok() {
        git(repo, &["worktree", "add", &p, branch]).await?;
    } else {
        git(repo, &["worktree", "add", "-b", branch, &p, base]).await?;
    }
    Ok(())
}

pub async fn remove_worktree(repo: &Path, path: &Path) -> Result<()> {
    // a program that is still closing (an agent's, on Windows) holds the folder for a moment; git forgets the worktree
    // even when it cannot delete all of it, so what is left goes by hand
    for wait in [0, 300, 1200] {
        tokio::time::sleep(std::time::Duration::from_millis(wait)).await;
        if !path.exists() || git(repo, &["worktree", "remove", "--force", &path.to_string_lossy()]).await.is_ok() || std::fs::remove_dir_all(path).is_ok() {
            break;
        }
    }
    git(repo, &["worktree", "prune"]).await?;
    if path.exists() {
        bail!("some of its files cannot be deleted");
    }
    Ok(())
}

/// Everything in the worktree, committed on its branch; false when there was nothing new. The project's own hooks do
/// not run: its checks are what the board runs.
pub async fn commit_all(tree: &Path, message: &str) -> Result<bool> {
    git(tree, &["add", "-A"]).await?;
    let merging = git(tree, &["rev-parse", "-q", "--verify", "MERGE_HEAD"]).await.is_ok();
    if !merging && out(tree, &["diff", "--cached", "--quiet"]).await?.ok {
        return Ok(false);
    }
    git(tree, &["-c", "commit.gpgsign=false", "commit", "--no-verify", "-q", "-m", message]).await?;
    Ok(true)
}

/// What a branch changed since it left the base, file by file
pub async fn diff(tree: &Path, base: &str) -> Result<Vec<Value>> {
    let range = format!("{base}...HEAD");
    let text = git(tree, &["diff", "--no-color", "--no-ext-diff", "--find-renames", &range]).await?;
    Ok(split_diff(&text))
}

fn split_diff(text: &str) -> Vec<Value> {
    let mut files: Vec<String> = vec![];
    for line in text.lines() {
        if line.starts_with("diff --git ") {
            files.push(String::new());
        }
        if let Some(f) = files.last_mut() {
            f.push_str(line);
            f.push('\n');
        }
    }
    files
        .iter()
        .map(|patch| {
            let head: Vec<&str> = patch.lines().take_while(|l| !l.starts_with("@@")).collect();
            let named = |p: &str| head.iter().find_map(|l| l.strip_prefix(p)).filter(|f| *f != "/dev/null").map(|f| f.trim_end_matches('\t').to_string());
            // a binary file, or one that only moved, has no +++ line
            let file = named("+++ b/").or_else(|| named("--- a/")).or_else(|| named("rename to ")).unwrap_or_else(|| head[0].rsplit(" b/").next().unwrap_or_default().to_string());
            let status = if head.iter().any(|l| l.starts_with("new file")) {
                "added"
            } else if head.iter().any(|l| l.starts_with("deleted file")) {
                "deleted"
            } else {
                "modified"
            };
            let count = |c: char| patch.lines().skip_while(|l| !l.starts_with("@@")).filter(|l| l.starts_with(c)).count();
            json!({"file": file, "patch": patch, "additions": count('+'), "deletions": count('-'), "status": status})
        })
        .collect()
}

/// How many commits the base got since the branch left it
pub async fn behind(tree: &Path, base: &str) -> usize {
    git(tree, &["rev-list", "--count", &format!("HEAD..{base}")]).await.ok().and_then(|n| n.trim().parse().ok()).unwrap_or(0)
}

/// The base merged into the branch, in its worktree: the files in conflict, left there to be resolved
pub async fn update(tree: &Path, base: &str) -> Result<Vec<String>> {
    let o = out(tree, &["-c", "commit.gpgsign=false", "merge", "--no-edit", "--no-verify", base]).await?;
    if o.ok {
        return Ok(vec![]);
    }
    let files: Vec<String> = git(tree, &["diff", "--name-only", "--diff-filter=U"]).await?.lines().map(str::to_string).collect();
    if files.is_empty() {
        bail!("git merge: {}", if o.stderr.trim().is_empty() { o.stdout.trim() } else { o.stderr.trim() });
    }
    Ok(files)
}

/// Files of the branch that still have conflict markers
pub async fn unresolved(tree: &Path, base: &str) -> Vec<String> {
    let Ok(changed) = git(tree, &["diff", "--name-only", "--diff-filter=d", &format!("{base}...HEAD")]).await else { return vec![] };
    changed.lines().filter(|f| std::fs::read_to_string(tree.join(f)).is_ok_and(|t| t.lines().any(|l| l.starts_with("<<<<<<< ")) && t.lines().any(|l| l.starts_with(">>>>>>> ")))).map(str::to_string).collect()
}

#[derive(Debug)]
pub enum Merged {
    Commit(String),
    /// nothing was changed: these files conflict
    Conflicts(Vec<String>),
}

/// The branch's work as one commit on the base. The result is worked out without a file being touched; then the base
/// moves to it, and git itself refuses when that would write over something not committed.
pub async fn squash(top: &Path, tree: &Path, base: &str, message: &str) -> Result<Merged> {
    let tip = git(top, &["rev-parse", &format!("refs/heads/{base}")]).await?;
    let work = git(tree, &["rev-parse", "HEAD"]).await?;
    let o = out(top, &["merge-tree", "--write-tree", "--name-only", "--no-messages", &tip, &work]).await?;
    let mut lines = o.stdout.lines();
    let Some(result) = lines.next().filter(|l| l.len() >= 40 && l.chars().all(|c| c.is_ascii_hexdigit())) else {
        bail!("git merge-tree: {} (git 2.38 or newer is needed)", o.stderr.trim());
    };
    if !o.ok {
        return Ok(Merged::Conflicts(lines.filter(|l| !l.is_empty()).map(str::to_string).collect()));
    }
    // commit-tree signs only when told to
    let sign = git(top, &["config", "--type=bool", "commit.gpgsign"]).await.is_ok_and(|v| v == "true");
    let mut args = vec!["commit-tree", result, "-p", &tip, "-m", message];
    if sign {
        args.push("-S");
    }
    let commit = git(top, &args).await?;
    // where the base is checked out, its files move with it
    match checked_out(top, base).await? {
        Some(at) => {
            let changed = git(top, &["diff", "--name-only", "-z", &tip, &commit]).await?;
            if let Some(f) = changed.split('\0').filter(|f| !f.is_empty()).find(|f| held(&at.join(f))) {
                bail!("another program has {f} open: close the project there (a game's editor, for one), and merge again");
            }
            git(&at, &["merge", "--ff-only", "-q", &commit]).await?;
        }
        None => {
            git(top, &["update-ref", "-m", "nebula: a task merged", &format!("refs/heads/{base}"), &commit, &tip]).await?;
        }
    }
    Ok(Merged::Commit(commit))
}

/// Whether another program keeps a file from being replaced: git would stop halfway through the files it has to write
#[cfg(windows)]
fn held(file: &Path) -> bool {
    use std::os::windows::fs::OpenOptionsExt;
    // shared with nobody, and refused as shared (32, 33) when somebody has it
    std::fs::OpenOptions::new().read(true).share_mode(0).open(file).is_err_and(|e| matches!(e.raw_os_error(), Some(32 | 33)))
}

/// Elsewhere an open file can be replaced
#[cfg(not(windows))]
fn held(_file: &Path) -> bool {
    false
}

/// The folder a branch is checked out in
async fn checked_out(top: &Path, branch: &str) -> Result<Option<PathBuf>> {
    let list = git(top, &["worktree", "list", "--porcelain"]).await?;
    let want = format!("branch refs/heads/{branch}");
    Ok(list.split("\n\n").find(|w| w.lines().any(|l| l == want)).and_then(|w| w.lines().find_map(|l| l.strip_prefix("worktree "))).map(PathBuf::from))
}

/// The branch pushed and a pull request (or merge request) opened for it, or its new commits pushed to the one there is
pub async fn pull_request(tree: &Path, branch: &str, base: &str, title: &str, body: &str) -> Result<String> {
    let remotes = git(tree, &["remote"]).await?;
    let remote = remotes.lines().find(|r| *r == "origin").or_else(|| remotes.lines().next()).ok_or_else(|| anyhow::anyhow!("this repository has no remote to push to"))?;
    let url = git(tree, &["remote", "get-url", remote]).await?;
    git(tree, &["push", "-u", remote, branch]).await?;
    let gitlab = url.contains("gitlab");
    let (program, view, create): (&str, Vec<&str>, Vec<&str>) = if gitlab {
        ("glab", vec!["mr", "view", branch, "-F", "json"], vec!["mr", "create", "--yes", "--source-branch", branch, "--target-branch", base, "--title", title, "--description", body])
    } else {
        ("gh", vec!["pr", "view", branch, "--json", "url,state"], vec!["pr", "create", "--base", base, "--head", branch, "--title", title, "--body", body])
    };
    if let Ok(o) = cli::run(program, &view, Some(tree), 60).await {
        let v: Value = serde_json::from_str(&o.stdout).unwrap_or_default();
        let open = v["state"].as_str().is_some_and(|s| s.eq_ignore_ascii_case("open") || s.eq_ignore_ascii_case("opened"));
        if let Some(u) = v["url"].as_str().or_else(|| v["web_url"].as_str()).filter(|_| o.ok && open) {
            return Ok(u.to_string());
        }
    }
    let o = cli::run(program, &create, Some(tree), 120).await.with_context(|| format!("the branch {branch} was pushed, but the request was not opened"))?;
    if !o.ok {
        bail!("the branch {branch} was pushed, but {program} did not open the request: {}", o.stderr.trim());
    }
    Ok(o.stdout.split_whitespace().rev().find(|w| w.starts_with("http")).unwrap_or_default().to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    async fn project() -> (tempfile::TempDir, PathBuf, PathBuf) {
        let t = tempfile::tempdir().unwrap();
        let top = crate::fs::real(t.path()).unwrap().join("app");
        std::fs::create_dir(&top).unwrap();
        for a in [vec!["init", "-q", "-b", "main"], vec!["config", "user.name", "t"], vec!["config", "user.email", "t@t"], vec!["config", "commit.gpgsign", "false"], vec!["config", "core.autocrlf", "false"]] {
            git(&top, &a).await.unwrap();
        }
        std::fs::write(top.join("a.txt"), "one\ntwo\nthree\n").unwrap();
        commit_all(&top, "first").await.unwrap();
        let tree = crate::fs::real(t.path()).unwrap().join("trees/1");
        (t, top, tree)
    }

    #[cfg(windows)]
    #[tokio::test]
    async fn a_file_another_program_holds() {
        use std::os::windows::fs::OpenOptionsExt;
        let (_t, top, tree) = project().await;
        git(&top, &["worktree", "add", "-q", "-b", "nebula/1-x", &tree.to_string_lossy(), "main"]).await.unwrap();
        std::fs::write(tree.join("a.txt"), "changed\n").unwrap();
        commit_all(&tree, "work").await.unwrap();
        // as an editor keeps an asset open: others may read it, not replace it
        let open = std::fs::OpenOptions::new().read(true).share_mode(1).open(top.join("a.txt")).unwrap();
        let e = squash(&top, &tree, "main", "x").await.unwrap_err();
        assert!(format!("{e:#}").contains("a.txt open"), "{e:#}");
        assert_eq!(git(&top, &["status", "--porcelain"]).await.unwrap(), "");
        drop(open);
        assert!(matches!(squash(&top, &tree, "main", "x").await.unwrap(), Merged::Commit(_)));
    }

    #[tokio::test]
    async fn a_task_on_its_own_branch() {
        let (_t, top, tree) = project().await;
        exclude_nebula(&top).await.unwrap();
        exclude_nebula(&top).await.unwrap();
        assert_eq!(std::fs::read_to_string(top.join(".git/info/exclude")).unwrap().matches(".nebula/").count(), 1);
        add_worktree(&top, &tree, "nebula/1-x", "main").await.unwrap();
        assert!(!commit_all(&tree, "nothing").await.unwrap());
        std::fs::write(tree.join("a.txt"), "one\n2\nthree\n").unwrap();
        std::fs::write(tree.join("novo arquivo.txt"), "ção\n").unwrap();
        assert!(commit_all(&tree, "work").await.unwrap());
        let d = diff(&tree, "main").await.unwrap();
        assert_eq!(d.iter().map(|f| (f["file"].as_str().unwrap(), f["status"].as_str().unwrap(), f["additions"].as_u64().unwrap())).collect::<Vec<_>>(), [("a.txt", "modified", 1), ("novo arquivo.txt", "added", 1)]);
        // the person's folder did not change, and has work of its own the merge leaves alone
        assert_eq!(std::fs::read_to_string(top.join("a.txt")).unwrap(), "one\ntwo\nthree\n");
        std::fs::write(top.join("mine.txt"), "mine\n").unwrap();
        assert!(matches!(squash(&top, &tree, "main", "Change two\n\nWhy").await.unwrap(), Merged::Commit(_)));
        assert_eq!(std::fs::read_to_string(top.join("a.txt")).unwrap(), "one\n2\nthree\n");
        assert_eq!(git(&top, &["log", "--format=%s", "main"]).await.unwrap(), "Change two\nfirst");
        assert_eq!(repo(&top).await.unwrap().dirty, 1);
        remove_worktree(&top, &tree).await.unwrap();
        assert!(!tree.exists());
    }

    #[tokio::test]
    async fn conflicts_touch_nothing_and_go_back_to_the_branch() {
        let (_t, top, tree) = project().await;
        add_worktree(&top, &tree, "nebula/1-x", "main").await.unwrap();
        std::fs::write(tree.join("a.txt"), "one\nbranch\nthree\n").unwrap();
        commit_all(&tree, "work").await.unwrap();
        std::fs::write(top.join("a.txt"), "one\nmain\nthree\n").unwrap();
        commit_all(&top, "meanwhile").await.unwrap();
        let before = git(&top, &["rev-parse", "main"]).await.unwrap();
        assert!(matches!(squash(&top, &tree, "main", "x").await.unwrap(), Merged::Conflicts(f) if f == ["a.txt"]));
        assert_eq!(git(&top, &["rev-parse", "main"]).await.unwrap(), before);
        assert_eq!(behind(&tree, "main").await, 1);
        assert_eq!(update(&tree, "main").await.unwrap(), ["a.txt"]);
        // committed as it is, the markers are seen
        commit_all(&tree, "merge").await.unwrap();
        assert_eq!(unresolved(&tree, "main").await, ["a.txt"]);
        std::fs::write(tree.join("a.txt"), "one\nboth\nthree\n").unwrap();
        commit_all(&tree, "resolved").await.unwrap();
        assert!(unresolved(&tree, "main").await.is_empty());
        // something not committed in the way: git refuses, and the base stays
        std::fs::write(top.join("a.txt"), "one\nmine\nthree\n").unwrap();
        assert!(squash(&top, &tree, "main", "x").await.is_err());
        assert_eq!(git(&top, &["rev-parse", "main"]).await.unwrap(), before);
        assert_eq!(std::fs::read_to_string(top.join("a.txt")).unwrap(), "one\nmine\nthree\n");
        // the base checked out nowhere moves on its own
        git(&top, &["checkout", "-q", "-f", "-b", "other"]).await.unwrap();
        assert!(matches!(squash(&top, &tree, "main", "x").await.unwrap(), Merged::Commit(_)));
        assert_eq!(git(&top, &["show", "main:a.txt"]).await.unwrap(), "one\nboth\nthree");
    }
}
