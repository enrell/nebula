//! Ties a child process's life to nebula's: when nebula ends, however it ends (closed, killed, crashed), the opencode
//! server it started ends too, instead of running on with nobody to stop it.
//! - Linux: the child asks the kernel for SIGTERM when its parent dies (PR_SET_PDEATHSIG). It is sent when the thread
//!   that started the child ends; nebula starts it from the async runtime's threads, which live as long as nebula.
//! - Windows: the child goes into a job object that kills what it holds when its last handle closes; nebula keeps the
//!   only handle, and the system closes it when nebula ends.
//! - Elsewhere: only the usual kill on drop.
//!
//! On Windows the child also gets no console window: nebula is a window, and a console it opened could be closed by
//! hand, ending opencode.

use tokio::process::{Child, Command};

/// Before spawning
pub fn prepare(cmd: &mut Command) {
    #[cfg(target_os = "linux")]
    // SAFETY: only async-signal-safe calls between fork and exec
    unsafe {
        cmd.pre_exec(|| {
            if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(())
        });
    }
    // a console program started by a window has a console window of its own unless it is told not to
    #[cfg(windows)]
    cmd.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
    #[cfg(not(any(target_os = "linux", windows)))]
    let _ = cmd;
}

/// After spawning
pub fn adopt(child: &Child) {
    #[cfg(windows)]
    win::adopt(child);
    #[cfg(not(windows))]
    let _ = child;
}

#[cfg(windows)]
mod win {
    use std::sync::OnceLock;
    use windows_sys::Win32::Foundation::HANDLE;
    use windows_sys::Win32::System::JobObjects::{
        AssignProcessToJobObject, CreateJobObjectW, JobObjectExtendedLimitInformation, SetInformationJobObject, JOBOBJECT_EXTENDED_LIMIT_INFORMATION,
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
    };

    /// nebula's one job, made on first use and never closed: the system closes it when nebula ends
    fn job() -> Option<HANDLE> {
        static JOB: OnceLock<usize> = OnceLock::new();
        let h = *JOB.get_or_init(|| {
            // SAFETY: plain Win32 calls on a handle this function owns
            unsafe {
                let job = CreateJobObjectW(std::ptr::null(), std::ptr::null());
                if job.is_null() {
                    return 0;
                }
                let mut info: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = std::mem::zeroed();
                info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                let size = std::mem::size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32;
                if SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info as *const _ as *const _, size) == 0 {
                    return 0;
                }
                job as usize
            }
        });
        (h != 0).then_some(h as HANDLE)
    }

    pub fn adopt(child: &tokio::process::Child) {
        let (Some(job), Some(handle)) = (job(), child.raw_handle()) else {
            tracing::warn!("opencode is not tied to nebula's life: it may outlive a crash");
            return;
        };
        // SAFETY: the child's handle is valid while `child` lives
        if unsafe { AssignProcessToJobObject(job, handle as HANDLE) } == 0 {
            tracing::warn!("opencode is not tied to nebula's life: {}", std::io::Error::last_os_error());
        }
    }
}

#[cfg(test)]
mod tests {
    // The test runs itself again as a helper that starts a long child through the guard, prints its pid and dies
    // without cleaning up (abort); the child must not outlive it.
    use std::time::{Duration, Instant};

    const HELPER: &str = "NEBULA_CHILDGUARD_HELPER";

    #[test]
    fn helper() {
        if std::env::var_os(HELPER).is_none() {
            return;
        }
        let rt = tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap();
        rt.block_on(async {
            let mut cmd = if cfg!(windows) {
                let mut c = tokio::process::Command::new("ping");
                c.args(["-n", "120", "127.0.0.1"]);
                c
            } else {
                let mut c = tokio::process::Command::new("sleep");
                c.arg("120");
                c
            };
            // nothing inherited, so the test is not left waiting on the child's output
            cmd.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
            super::prepare(&mut cmd);
            let child = cmd.spawn().unwrap();
            super::adopt(&child);
            println!("CHILD_PID={}", child.id().unwrap());
            std::mem::forget(child);
        });
        std::process::abort();
    }

    fn alive(pid: u32) -> bool {
        if cfg!(windows) {
            let out = std::process::Command::new("tasklist").args(["/FI", &format!("PID eq {pid}"), "/NH"]).output().unwrap();
            String::from_utf8_lossy(&out.stdout).contains(&pid.to_string())
        } else {
            // gone, or a zombie nobody reaped yet
            std::fs::read_to_string(format!("/proc/{pid}/stat")).is_ok_and(|s| !s.rsplit(')').next().unwrap_or("").trim_start().starts_with('Z'))
        }
    }

    #[test]
    #[cfg(any(target_os = "linux", windows))]
    fn the_child_dies_with_nebula() {
        if std::env::var_os(HELPER).is_some() {
            return;
        }
        let out = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["childguard::tests::helper", "--exact", "--nocapture", "--test-threads", "1"])
            .env(HELPER, "1")
            .output()
            .unwrap();
        let text = String::from_utf8_lossy(&out.stdout);
        // the test harness prints its own words on the same line
        let after = text.split("CHILD_PID=").nth(1).unwrap_or_else(|| panic!("no pid from the helper: {text}"));
        let pid: u32 = after.chars().take_while(char::is_ascii_digit).collect::<String>().parse().unwrap();
        let start = Instant::now();
        while alive(pid) {
            if start.elapsed() > Duration::from_secs(10) {
                if cfg!(windows) {
                    let _ = std::process::Command::new("taskkill").args(["/F", "/PID", &pid.to_string()]).status();
                } else {
                    let _ = std::process::Command::new("kill").arg(pid.to_string()).status();
                }
                panic!("the child {pid} outlived its parent");
            }
            std::thread::sleep(Duration::from_millis(100));
        }
    }
}
