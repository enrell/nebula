//! Automations: a task an agent runs on a schedule (every N minutes, every day at a time, on weekdays at a time) in a
//! workspace. nebula-core checks them every half minute while it runs, and an automation runs only while its
//! workspace is the one open: it opens an agent there with its task as the first message.

use anyhow::{bail, Result};
use chrono::{Datelike, Local, NaiveTime, TimeZone, Weekday};
use serde::{Deserialize, Serialize};
use std::path::PathBuf;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(tag = "kind", rename_all = "lowercase")]
pub enum Schedule {
    /// every `minutes` minutes
    Interval { minutes: u32 },
    /// every day at `time` (HH:MM, local time)
    Daily { time: String },
    /// Monday to Friday at `time`
    Weekdays { time: String },
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct Run {
    pub time: f64,
    #[serde(default)]
    pub agent: String,
    #[serde(default)]
    pub error: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(rename_all = "camelCase")]
pub struct Automation {
    pub id: String,
    pub name: String,
    /// the task: the first message of the agent each run opens
    pub prompt: String,
    pub schedule: Schedule,
    /// the workspace folder it runs in
    pub workspace: String,
    #[serde(default = "yes")]
    pub enabled: bool,
    #[serde(default)]
    pub created: f64,
    /// who made it: the examiner, or an agent (its letter)
    #[serde(default)]
    pub by: String,
    #[serde(default)]
    pub runs: Vec<Run>,
}

fn yes() -> bool {
    true
}

impl Automation {
    pub fn last_run(&self) -> Option<f64> {
        self.runs.last().map(|r| r.time)
    }

    /// When it runs next (ms since the epoch, local time for the daily kinds), after `now`
    pub fn next_run(&self, now: f64) -> Option<f64> {
        let since = self.last_run().unwrap_or(self.created);
        match &self.schedule {
            Schedule::Interval { minutes } => {
                let every = f64::from((*minutes).max(1)) * 60_000.0;
                Some((since + every).max(if self.last_run().is_none() { self.created + every } else { 0.0 }))
            }
            Schedule::Daily { time } | Schedule::Weekdays { time } => {
                let t = NaiveTime::parse_from_str(time, "%H:%M").ok()?;
                let weekdays = matches!(self.schedule, Schedule::Weekdays { .. });
                let start = Local.timestamp_millis_opt(since.max(now - 86_400_000.0 * 8.0) as i64).single()?;
                let mut day = start.date_naive();
                for _ in 0..10 {
                    let at = Local.from_local_datetime(&day.and_time(t)).earliest()?;
                    let ms = at.timestamp_millis() as f64;
                    let ok_day = !weekdays || !matches!(day.weekday(), Weekday::Sat | Weekday::Sun);
                    if ok_day && ms > since {
                        return Some(ms);
                    }
                    day = day.succ_opt()?;
                }
                None
            }
        }
    }

    pub fn due(&self, now: f64) -> bool {
        self.enabled && self.next_run(now).is_some_and(|t| t <= now)
    }

    pub fn check(&self) -> Result<()> {
        if self.name.trim().is_empty() {
            bail!("an automation needs a name");
        }
        if self.prompt.trim().is_empty() {
            bail!("an automation needs a task");
        }
        if self.workspace.trim().is_empty() {
            bail!("an automation runs in a workspace: open one first");
        }
        match &self.schedule {
            Schedule::Interval { minutes } if *minutes < 5 => bail!("an automation runs at most every 5 minutes"),
            Schedule::Daily { time } | Schedule::Weekdays { time } if NaiveTime::parse_from_str(time, "%H:%M").is_err() => bail!("the time is HH:MM, like 09:30"),
            _ => Ok(()),
        }
    }
}

fn file() -> PathBuf {
    crate::state::config_dir().join("automations.json")
}

pub fn load() -> Vec<Automation> {
    std::fs::read(file()).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
}

pub fn save(all: &[Automation]) -> Result<()> {
    let p = file();
    if let Some(d) = p.parent() {
        std::fs::create_dir_all(d)?;
    }
    crate::catalog::write_atomic(&p, &serde_json::to_vec_pretty(all)?)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn auto(schedule: Schedule, created: f64) -> Automation {
        Automation { id: "a".into(), name: "n".into(), prompt: "p".into(), schedule, workspace: "/w".into(), enabled: true, created, by: String::new(), runs: vec![] }
    }

    #[test]
    fn intervals() {
        let a = auto(Schedule::Interval { minutes: 60 }, 0.0);
        assert_eq!(a.next_run(0.0), Some(3_600_000.0));
        assert!(!a.due(3_599_000.0));
        assert!(a.due(3_600_000.0));
        let mut b = a.clone();
        b.runs.push(Run { time: 3_600_000.0, agent: "E".into(), error: String::new() });
        assert_eq!(b.next_run(3_600_000.0), Some(7_200_000.0));
        b.enabled = false;
        assert!(!b.due(9e9));
    }

    #[test]
    fn daily_and_weekdays() {
        // a Friday at 08:00, local time
        let friday = Local.with_ymd_and_hms(2026, 12, 18, 8, 0, 0).unwrap().timestamp_millis() as f64;
        let d = auto(Schedule::Daily { time: "09:30".into() }, friday);
        let next = d.next_run(friday).unwrap();
        assert_eq!(Local.timestamp_millis_opt(next as i64).unwrap().format("%a %H:%M").to_string(), "Fri 09:30");
        // after Friday's run, the weekdays kind waits for Monday
        let mut w = auto(Schedule::Weekdays { time: "09:30".into() }, friday);
        w.runs.push(Run { time: next, agent: String::new(), error: String::new() });
        let monday = w.next_run(next).unwrap();
        assert_eq!(Local.timestamp_millis_opt(monday as i64).unwrap().format("%a %H:%M").to_string(), "Mon 09:30");
    }

    #[test]
    fn checks() {
        assert!(auto(Schedule::Interval { minutes: 1 }, 0.0).check().is_err());
        assert!(auto(Schedule::Daily { time: "25:00".into() }, 0.0).check().is_err());
        assert!(auto(Schedule::Daily { time: "07:05".into() }, 0.0).check().is_ok());
    }
}
