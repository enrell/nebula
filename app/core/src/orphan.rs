//! A background command opencode still has as running but that nebula's opencode does not run: is it alive, run by
//! another opencode (the user's own, in a terminal), or did it end with the opencode that ran it? opencode cannot say,
//! the system can: opencode gives every command its session in OPENCODE_SESSION_ID. Only on Linux; elsewhere such a
//! command counts as ended.

/// The process of `command`, started by opencode for `session`, if it is alive
#[cfg(target_os = "linux")]
pub fn find(session: &str, command: &str) -> Option<i32> {
    let wanted = format!("OPENCODE_SESSION_ID={session}");
    let command = command.trim();
    if session.is_empty() || command.is_empty() {
        return None;
    }
    std::fs::read_dir("/proc").ok()?.flatten().find_map(|e| {
        let pid: i32 = e.file_name().to_str()?.parse().ok()?;
        // opencode starts each command as the leader of a process group; what a command starts is in its group
        // SAFETY: a plain system call
        if unsafe { libc::getpgid(pid) } != pid {
            return None;
        }
        // only the user's own processes can be read
        let env = std::fs::read(e.path().join("environ")).ok()?;
        if !env.split(|b| *b == 0).any(|v| v == wanted.as_bytes()) {
            return None;
        }
        let args = std::fs::read(e.path().join("cmdline")).ok()?;
        is_command(&args, command).then_some(pid)
    })
}

/// Whether a process's arguments are the shell running `command`, or the program itself: a shell given one simple
/// command becomes it, and its quotes are gone by then
#[cfg(target_os = "linux")]
fn is_command(args: &[u8], command: &str) -> bool {
    let bare = |s: &str| s.chars().filter(|c| !c.is_whitespace() && !matches!(c, '"' | '\'' | '\\' | '\0')).collect::<String>();
    args.split(|b| *b == 0).any(|a| std::str::from_utf8(a).is_ok_and(|a| a.trim() == command.trim())) || bare(&String::from_utf8_lossy(args)) == bare(command)
}

#[cfg(not(target_os = "linux"))]
pub fn find(_session: &str, _command: &str) -> Option<i32> {
    None
}

/// Ends the command and what it started: asked first, forced after two seconds. It is looked for again each time, so a
/// process number used anew is never signalled.
#[cfg(target_os = "linux")]
pub async fn stop(session: &str, command: &str) -> bool {
    for signal in [libc::SIGTERM, libc::SIGKILL] {
        let Some(pid) = find(session, command) else { return true };
        // SAFETY: a plain system call, on a group whose leader is the command (find sees to that)
        unsafe { libc::kill(-pid, signal) };
        for _ in 0..20 {
            tokio::time::sleep(std::time::Duration::from_millis(100)).await;
            if find(session, command).is_none() {
                return true;
            }
        }
    }
    false
}

#[cfg(not(target_os = "linux"))]
pub async fn stop(_session: &str, _command: &str) -> bool {
    false
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use std::os::unix::process::CommandExt;

    #[test]
    fn a_shell_or_the_program_it_became() {
        let is = super::is_command;
        assert!(is(b"/usr/bin/bash\0-c\0sleep 5; echo x\0", "sleep 5; echo x\n"));
        assert!(is(b"python3\0-c\0print(1 + 1)\0", "python3 -c 'print(1 + 1)'"));
        assert!(!is(b"sleep\x005\0", "sleep 5; echo x"));
    }

    #[tokio::test]
    async fn finds_and_stops_a_command_by_its_session() {
        let command = "sleep 61; echo done";
        let session = format!("ses_orphan{}", std::process::id());
        let mut child = std::process::Command::new("/bin/sh").args(["-c", command]).env("OPENCODE_SESSION_ID", &session).process_group(0).spawn().unwrap();
        // the child is this process until it becomes the shell
        for _ in 0..50 {
            if super::find(&session, command).is_some() {
                break;
            }
            tokio::time::sleep(std::time::Duration::from_millis(20)).await;
        }
        assert_eq!(super::find(&session, command), Some(child.id() as i32));
        assert_eq!(super::find("ses_other", command), None);
        assert_eq!(super::find(&session, "sleep 61"), None);
        let waited = std::thread::spawn(move || child.wait().unwrap());
        assert!(super::stop(&session, command).await);
        assert!(!waited.join().unwrap().success());
    }
}
