//! The person's own environment variables, set from nebula: API keys, mostly. They are global, so every program started
//! from then on has them, not only nebula's agents.
//!
//! - Windows: the user's variables (the ones in System Properties), through PowerShell's .NET call, which also tells
//!   the running programs that they changed.
//! - Elsewhere: files only the person can read, rewritten whole at each change from one list. `environment.d` gives them
//!   to the desktop session, a fish and a sh file to the shells.
//!
//! A value goes in and is never told to an agent, logged, or put on a command line.

use crate::catalog::write_private;
use anyhow::{bail, Context, Result};
use serde::Serialize;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, Serialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct Var {
    pub name: String,
    /// its last characters when it is long enough that they give nothing away, to tell one key from another
    pub hint: String,
}

/// Names that change how programs load, which server or account they talk to, or where nebula's engines run: a value
/// there would act on everything the person runs
const REFUSED: &[&str] = &[
    "PATH", "HOME", "USER", "LOGNAME", "SHELL", "IFS", "ENV", "BASH_ENV", "ZDOTDIR", "PROMPT_COMMAND", "PS1", "PS4", "TMPDIR", "TEMP", "TMP", "TERM", "DISPLAY", "WAYLAND_DISPLAY", "EDITOR", "VISUAL", "PAGER", "BROWSER",
    "NODE_OPTIONS", "NODE_PATH", "NODE_EXTRA_CA_CERTS", "NODE_TLS_REJECT_UNAUTHORIZED", "PYTHONPATH", "PYTHONSTARTUP", "PYTHONHOME", "PERL5LIB", "PERL5OPT", "RUBYOPT", "RUBYLIB", "JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH", "RUSTC_WRAPPER",
    "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "NO_PROXY", "SSL_CERT_FILE", "SSL_CERT_DIR", "CURL_CA_BUNDLE", "REQUESTS_CA_BUNDLE", "SSH_ASKPASS", "SSH_AUTH_SOCK", "SUDO_ASKPASS",
    "PATHEXT", "COMSPEC", "SYSTEMROOT", "WINDIR", "PSMODULEPATH", "APPDATA", "LOCALAPPDATA", "USERPROFILE", "PROGRAMFILES", "PROGRAMDATA",
    "ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "ANTHROPIC_BASE_URL",
];
const REFUSED_PREFIXES: &[&str] = &["LD_", "DYLD_", "GIT_", "XDG_", "DBUS_", "SYSTEMD_", "BASH_FUNC_", "NEBULA_", "CLAUDE_", "CLAUDECODE", "OPENCODE_SERVER", "OPENCODE_CONFIG"];

/// Why a name cannot be set, or None
pub fn refused(name: &str) -> Option<String> {
    let ok = !name.is_empty() && name.len() <= 128 && !name.as_bytes()[0].is_ascii_digit() && name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_');
    if !ok {
        return Some("a variable's name has letters, digits and _, and does not start with a digit".into());
    }
    let up = name.to_ascii_uppercase();
    if up.starts_with("ANTHROPIC_") && REFUSED.contains(&up.as_str()) {
        return Some(format!("{name} would make Claude Code bill an API account, or use another server, instead of your plan"));
    }
    (REFUSED.contains(&up.as_str()) || REFUSED_PREFIXES.iter().any(|p| up.starts_with(p))).then(|| format!("{name} changes how programs start or whom they talk to, so nebula does not set it"))
}

fn check(name: &str, value: &str) -> Result<()> {
    if let Some(why) = refused(name) {
        bail!("{why}");
    }
    if value.is_empty() {
        bail!("the value is empty");
    }
    if value.len() > 16 * 1024 || value.chars().any(|c| c.is_control()) {
        bail!("a value is one line of text, at most 16 KB");
    }
    Ok(())
}

fn hint(value: &str) -> String {
    let n = value.chars().count();
    if n >= 16 { value.chars().skip(n - 4).collect() } else { String::new() }
}

pub fn list() -> Result<Vec<Var>> {
    Ok(all()?.iter().map(|(name, v)| Var { name: name.clone(), hint: hint(v) }).collect())
}

pub fn get(name: &str) -> Result<Option<String>> {
    Ok(all()?.remove(name))
}

#[cfg(not(windows))]
pub use unix::{all, remove, set};
#[cfg(windows)]
pub use windows::{all, remove, set};

/// How a command an agent runs gets a variable that was set after the agent started
pub fn how_to_load(name: &str) -> String {
    if cfg!(windows) {
        format!("A command you run now may not have it yet: in PowerShell, `$env:{name} = [Environment]::GetEnvironmentVariable('{name}','User')` first, in the same command.")
    } else {
        "A command you run now may not have it yet: put `. \"${XDG_CONFIG_HOME:-$HOME/.config}/nebula/env.sh\" && ` before it, in the same command.".into()
    }
}

#[cfg_attr(windows, allow(dead_code))]
mod files {
    use super::*;

    /// 'it'\''s', which sh, bash and zsh read back as it is
    fn sh(v: &str) -> String {
        format!("'{}'", v.replace('\'', r"'\''"))
    }

    fn unsh(q: &str) -> Option<String> {
        Some(q.strip_prefix('\'')?.strip_suffix('\'')?.replace(r"'\''", "'"))
    }

    fn fish(v: &str) -> String {
        format!("'{}'", v.replace('\\', r"\\").replace('\'', r"\'"))
    }

    /// environment.d(5): quoted, with $ doubled, as it would expand it
    fn systemd(v: &str) -> String {
        format!("\"{}\"", v.replace('\\', r"\\").replace('"', "\\\"").replace('`', "\\`").replace('$', "$$"))
    }

    /// The sh file is also where the list is read from
    pub fn parse(text: &str) -> BTreeMap<String, String> {
        text.lines().filter_map(|l| l.strip_prefix("export ")?.split_once('=')).filter_map(|(k, v)| Some((k.to_string(), unsh(v)?))).collect()
    }

    pub struct Texts {
        pub sh: String,
        pub fish: String,
        pub systemd: String,
    }

    const HEAD: &str = "# Written by nebula (Settings, Variables), whole at each change: what is added here by hand is lost.\n";

    pub fn write(vars: &BTreeMap<String, String>) -> Texts {
        let all = |f: &dyn Fn(&str, &str) -> String| vars.iter().fold(HEAD.to_string(), |t, (k, v)| t + &f(k, v) + "\n");
        Texts { sh: all(&|k, v| format!("export {k}={}", sh(v))), fish: all(&|k, v| format!("set -gx {k} {}", fish(v))), systemd: all(&|k, v| format!("{k}={}", systemd(v))) }
    }
}

#[cfg(not(windows))]
mod unix {
    use super::*;

    fn home() -> PathBuf {
        std::env::var_os("HOME").map(PathBuf::from).unwrap_or_default()
    }

    fn config() -> PathBuf {
        std::env::var_os("XDG_CONFIG_HOME").filter(|d| !d.is_empty()).map(PathBuf::from).unwrap_or_else(|| home().join(".config"))
    }

    fn list_file() -> PathBuf {
        config().join("nebula/env.sh")
    }

    pub fn all() -> Result<BTreeMap<String, String>> {
        match std::fs::read_to_string(list_file()) {
            Ok(t) => Ok(files::parse(&t)),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(BTreeMap::new()),
            Err(e) => Err(e).context(format!("cannot read {}", list_file().display())),
        }
    }

    pub fn set(name: &str, value: &str) -> Result<()> {
        check(name, value)?;
        let mut vars = all()?;
        vars.insert(name.into(), value.into());
        save(&vars)?;
        session(&["import-environment", name], Some((name, value)));
        Ok(())
    }

    pub fn remove(name: &str) -> Result<()> {
        let mut vars = all()?;
        if vars.remove(name).is_none() {
            bail!("nebula did not set {name}");
        }
        save(&vars)?;
        session(&["unset-environment", name], None);
        Ok(())
    }

    fn save(vars: &BTreeMap<String, String>) -> Result<()> {
        let t = files::write(vars);
        write_private(&list_file(), t.sh.as_bytes())?;
        if cfg!(target_os = "linux") {
            write_private(&config().join("environment.d/90-nebula.conf"), t.systemd.as_bytes())?;
        }
        if config().join("fish").is_dir() {
            write_private(&config().join("fish/conf.d/nebula-env.fish"), t.fish.as_bytes())?;
        }
        for rc in [".bashrc", ".zshenv", ".profile"] {
            source_from(&home().join(rc))?;
        }
        Ok(())
    }

    /// Adds, once, the line that reads the list, to a shell's file that exists
    fn source_from(rc: &Path) -> Result<()> {
        let Ok(text) = std::fs::read_to_string(rc) else { return Ok(()) };
        if text.contains("nebula/env.sh") {
            return Ok(());
        }
        // at the top: some files stop there for shells that are not interactive
        let line = "[ -r \"${XDG_CONFIG_HOME:-$HOME/.config}/nebula/env.sh\" ] && . \"${XDG_CONFIG_HOME:-$HOME/.config}/nebula/env.sh\" # nebula's variables\n";
        let at = if text.starts_with("#!") { text.find('\n').map_or(text.len(), |i| i + 1) } else { 0 };
        let real = std::fs::canonicalize(rc).unwrap_or_else(|_| rc.to_path_buf());
        let mode = std::fs::metadata(&real).map(|m| m.permissions()).ok();
        crate::catalog::write_atomic(&real, format!("{}{line}{}", &text[..at], &text[at..]).as_bytes())?;
        if let Some(m) = mode {
            let _ = std::fs::set_permissions(&real, m);
        }
        Ok(())
    }

    /// The desktop session that is running: what it starts from now on has the change too. The value goes in the
    /// environment of the command, not on its command line. Only for the person's own session, not a home of a test's.
    fn session(args: &[&str], var: Option<(&str, &str)>) {
        if !cfg!(target_os = "linux") || !own_home() {
            return;
        }
        let mut cmd = std::process::Command::new("systemctl");
        cmd.arg("--user").args(args).stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        if let Some((k, v)) = var {
            cmd.env(k, v);
        }
        if !cmd.status().is_ok_and(|s| s.success()) {
            tracing::debug!("the running session was not told of the change");
        }
    }

    #[cfg(target_os = "linux")]
    fn own_home() -> bool {
        use std::os::unix::ffi::OsStrExt;
        let mut pw: libc::passwd = unsafe { std::mem::zeroed() };
        let mut buf = vec![0 as libc::c_char; 16 * 1024];
        let mut out: *mut libc::passwd = std::ptr::null_mut();
        // SAFETY: the buffer outlives the pointers getpwuid_r leaves into it, read before it is dropped
        unsafe {
            if libc::getpwuid_r(libc::getuid(), &mut pw, buf.as_mut_ptr(), buf.len(), &mut out) != 0 || out.is_null() {
                return false;
            }
            std::ffi::CStr::from_ptr(pw.pw_dir).to_bytes() == home().as_os_str().as_bytes()
        }
    }

    #[cfg(not(target_os = "linux"))]
    fn own_home() -> bool {
        false
    }
}

#[cfg(windows)]
mod windows {
    use super::*;
    use std::io::Write;
    use std::os::windows::process::CommandExt;
    use std::process::{Command, Stdio};

    /// Runs a script that reads its values as JSON lines from its input
    fn powershell(script: &str, input: &[&str]) -> Result<String> {
        let mut child = Command::new("powershell.exe")
            .args(["-NoProfile", "-NonInteractive", "-Command", &format!("[Console]::InputEncoding=[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false); {script}")])
            .creation_flags(0x0800_0000) // CREATE_NO_WINDOW
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .context("cannot start PowerShell")?;
        if let Some(mut w) = child.stdin.take() {
            for v in input {
                writeln!(w, "{}", serde_json::to_string(v)?)?;
            }
        }
        let out = child.wait_with_output()?;
        if !out.status.success() {
            bail!("PowerShell: {}", String::from_utf8_lossy(&out.stderr).lines().next().unwrap_or("failed"));
        }
        Ok(String::from_utf8_lossy(&out.stdout).into_owned())
    }

    const READ: &str = "function n { [Console]::In.ReadLine() | ConvertFrom-Json };";

    /// The user's variables that nebula would set: the ones Windows and installers keep there are left out
    pub fn all() -> Result<BTreeMap<String, String>> {
        let out = powershell("[Environment]::GetEnvironmentVariables('User') | ConvertTo-Json -Compress", &[])?;
        let all: BTreeMap<String, serde_json::Value> = serde_json::from_str(out.trim()).unwrap_or_default();
        Ok(all.into_iter().filter(|(k, _)| refused(k).is_none()).filter_map(|(k, v)| Some((k, v.as_str()?.to_string()))).collect())
    }

    pub fn set(name: &str, value: &str) -> Result<()> {
        check(name, value)?;
        powershell(&format!("{READ} $k = n; $v = n; [Environment]::SetEnvironmentVariable($k, $v, 'User')"), &[name, value]).map(|_| ())
    }

    pub fn remove(name: &str) -> Result<()> {
        if let Some(why) = refused(name) {
            bail!("{why}");
        }
        powershell(&format!("{READ} $k = n; [Environment]::SetEnvironmentVariable($k, $null, 'User')"), &[name]).map(|_| ())
    }
}

/// The variables a program nebula starts gets on top of nebula's own environment, which may be older than they are
pub fn for_children() -> BTreeMap<String, String> {
    all().unwrap_or_default().into_iter().filter(|(k, _)| refused(k).is_none()).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names() {
        for ok in ["GITHUB_TOKEN", "HIGGSFIELD_API_KEY", "x1", "OPENAI_API_KEY", "OPENCODE_API_KEY"] {
            assert_eq!(refused(ok), None, "{ok}");
        }
        for no in ["", "1A", "A-B", "A B", "A=B", "PATH", "path", "LD_PRELOAD", "ANTHROPIC_API_KEY", "NODE_OPTIONS", "GIT_SSH_COMMAND", "https_proxy", "NEBULA_CONFIG_DIR", "ação"] {
            assert!(refused(no).is_some(), "{no}");
        }
        assert!(check("A", "two\nlines").is_err() && check("A", "").is_err() && check("A", "ok $x").is_ok());
        assert_eq!((hint("short"), hint("sk-0123456789abcdef")), (String::new(), "cdef".into()));
    }

    #[cfg(unix)]
    #[test]
    fn values_come_back_as_they_went_in() {
        let odd = r#"it's $HOME `id` "q" \ back\' end#x = ç"#;
        let vars = BTreeMap::from([("A_KEY".to_string(), odd.to_string()), ("B".to_string(), "plain".to_string())]);
        let t = files::write(&vars);
        assert_eq!(files::parse(&t.sh), vars);
        let d = tempfile::tempdir().unwrap();
        let sh = d.path().join("env.sh");
        std::fs::write(&sh, &t.sh).unwrap();
        let out = std::process::Command::new("sh").arg("-c").arg(". \"$1\"; printf %s \"$A_KEY\"").arg("sh").arg(&sh).output().unwrap();
        assert_eq!(String::from_utf8_lossy(&out.stdout), odd);
        if let Ok(out) = std::process::Command::new("fish").env("HOME", d.path()).arg("--no-config").arg("-c").arg(format!("{}\nprintf %s \"$A_KEY\"", t.fish)).output() {
            assert_eq!(String::from_utf8_lossy(&out.stdout), odd);
        }
        assert!(t.systemd.contains("$$HOME") && t.systemd.contains("B=\"plain\""));
    }
}
