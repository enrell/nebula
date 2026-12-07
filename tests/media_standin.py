#!/usr/bin/env python3
"""Scripted stand-ins for tests/media.sh, so the README GIFs need no accounts, network or personal data.

  media_standin.py claude|codex [prompt]   a coding agent in a pane: prints like one, reports its state to nebula
"""
import os, subprocess, sys, time

KIND = sys.argv[1]
ARGS = sys.argv[2:]
DIM, BOLD, RESET = "\033[2m", "\033[1m", "\033[0m"
MAGENTA, GREEN, RED, YELLOW, CYAN = "\033[35m", "\033[32m", "\033[31m", "\033[33m", "\033[36m"


def state(s):
    subprocess.run(["nebula", "ctl", "pane.report_state", f"state={s}", "ttl=900"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def say(text="", pause=0.35):
    print(text, flush=True)
    time.sleep(pause)


def agent():
    prompt = " ".join(a for a in ARGS if not a.startswith("-")) or "fix the flaky auth test"
    name = {"claude": f"{MAGENTA}✻{RESET} {BOLD}claude{RESET}", "codex": f"{CYAN}>_{RESET} {BOLD}codex{RESET}"}[KIND]
    branch = os.path.basename(os.getcwd())
    say(f"{name}  {DIM}· {branch}{RESET}\n", 0.4)
    say(f"> {prompt}\n", 0.8)
    state("working")
    if KIND == "claude":
        say("● Read(tests/test_auth.py)", 0.5)
        say(f"  {DIM}⎿ 212 lines{RESET}", 0.6)
        say("● Bash(pytest tests/test_auth.py -k expiry --count 20)", 1.4)
        say(f"  {DIM}⎿{RESET} {RED}3 failed{RESET}, 17 passed {DIM}(token expiry race){RESET}", 0.9)
        say("● Update(src/auth/session.py)", 0.4)
        say(f"  {RED}-    if time.time() > self.expires_at:{RESET}", 0.2)
        say(f"  {GREEN}+    if time.monotonic() > self.expires_at:{RESET}", 1.0)
        say("● Bash(pytest tests/test_auth.py -k expiry --count 50)", 1.6)
        say(f"  {DIM}⎿{RESET} {GREEN}50 passed{RESET}", 0.6)
        state("done")
        say(f"\n{GREEN}✓{RESET} The expiry check compared wall-clock time; it now uses a monotonic clock.", 0.2)
    else:
        say("• Explored tests/test_auth.py, src/auth/session.py", 0.9)
        say("• Proposed: freeze time in the fixture instead of sleeping", 0.9)
        say(f"\n{YELLOW}Allow command?{RESET} pytest tests/test_auth.py -x  {DIM}[y/n]{RESET}", 0.1)
        state("blocked")
        sys.stdin.readline()
        state("working")
        say(f"{DIM}  approved{RESET}", 0.4)
        say("• Ran pytest tests/test_auth.py -x", 1.4)
        say(f"  {GREEN}14 passed{RESET} in 2.31s", 0.6)
        state("done")
        say(f"\n{GREEN}✓{RESET} Fixture now uses freezegun; no sleeps left in the auth tests.", 0.2)
    time.sleep(3600)


agent()
