#!/usr/bin/env bash
# The opencode case kit inside the real opencode 2, with a fake model and no network. nebula-fx creates a case (which
# installs the kit), then `opencode run` works in the case folder as the case's agents (forensic/<role>) against
# tests/opencode/fake_llm.py on 127.0.0.1, which plays the script in tests/opencode/e2e_scenario.py. Checks: the case
# plugin loads; each role is offered exactly its tools; nebula_* calls land in custody with opencode's identity of the
# caller (session, agent, parent session for a subagent); a live step waits for the examiner (rejected under `run`,
# run with --auto) and the answer is recorded; the record cannot be edited; nebula-fx and tools aimed at the target are
# blocked from the shell and recorded, and so are shell commands that look outside the case; the agent's shell gets no
# identity variables; the case context is in the system prompt without instruction files from folders above the case.
# The user's own opencode setup stays out of the case: global MCP servers (one named nebula, one in Code Mode with
# instructions, one without Code Mode) and a global plugin (tests/opencode/global-plugin.js, with a tool and a prompt
# entry) all work outside the case, and in it no server starts, the plugin is not loaded, and none of their tools,
# instructions or Code Mode reach an agent. A broader policy that lets them in anyway (the user's global config) is
# met by the case plugin: their tools and prompt text stay out, and the isolation record and team.status say so (the
# servers kept out by count, never by name). An examiner writes into the derived artifact it began with the edit tools,
# and not once it is sealed, nor into another role's or an artifact's record; a tool result larger than opencode
# carries (the timeline, a long shell output) stays in the case (.nebula/results/), nothing lands in opencode's
# tool-output folder, and that folder is not read.
#
# usage: tests/e2e_opencode.sh [nebula-fx] [opencode]      (opencode: else $OPENCODE, else the one on PATH)
#
# Isolation: HOME, XDG_*, TMPDIR and XDG_RUNTIME_DIR point into a throw-away folder; opencode runs with --standalone (a
# private server, never a background service), OPENCODE_DISABLE_MODELS_FETCH and a dead proxy; where unprivileged
# namespaces exist the whole test runs in a network namespace with only a loopback interface. Prints "skipped: ..." and
# exits 0 when opencode 2 or python3 is missing. E2E_KEEP=1 keeps the folder for a look after a failure.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
FX=$(realpath "${1:-./build-core/nebula-fx}")
OC=${2:-${OPENCODE:-}}
[ -n "$OC" ] || OC=$(command -v opencode || true)
if [ -z "$OC" ] || [ ! -x "$OC" ]; then echo "skipped: opencode is not installed"; exit 0; fi
OC=$(realpath "$OC")
PY=$(command -v python3 || true)
if [ -z "$PY" ]; then echo "skipped: python3 is not installed"; exit 0; fi
[ -x "$FX" ] || { echo "FAIL: no nebula-fx at $FX" >&2; exit 1; }

# a network namespace of its own (loopback only) where the system allows it
if [ -z "${E2E_NETNS:-}" ] && command -v unshare >/dev/null && command -v ip >/dev/null && unshare -rn true 2>/dev/null; then
    exec env E2E_NETNS=1 unshare -rn bash "$0" "$FX" "$OC"
fi
if [ "${E2E_NETNS:-}" = 1 ]; then ip link set lo up; fi

T=$(realpath "$(mktemp -d "${TMPDIR:-/tmp}/nebula-e2e-opencode.XXXXXX")")
H=$T/home
FAKE=""
cleanup() {
    if [ -n "$FAKE" ]; then kill "$FAKE" 2>/dev/null || true; wait "$FAKE" 2>/dev/null || true; fi
    pkill -f -- "$T/" 2>/dev/null || true   # anything opencode left running out of the throw-away folder
    if [ "${E2E_KEEP:-}" = 1 ]; then echo "kept: $T"; return; fi
    chmod -R u+w "$T" 2>/dev/null || true
    rm -rf "$T"
}
trap cleanup EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

mkdir -p "$H/.config/opencode" "$H/.local/share" "$H/.local/state" "$H/.cache" "$H/elsewhere" "$T/tmp" "$T/run" "$T/logs"
chmod 700 "$T/run"
for v in $(compgen -e); do case $v in NEBULA_*|AINEBULA_*|OPENCODE_*) unset "$v" ;; esac; done
export HOME=$H XDG_CONFIG_HOME=$H/.config XDG_DATA_HOME=$H/.local/share XDG_STATE_HOME=$H/.local/state XDG_CACHE_HOME=$H/.cache
export TMPDIR=$T/tmp XDG_RUNTIME_DIR=$T/run NEBULA_SOCKET=$T/run/no-nebula.sock NEBULA_CASES_DIR=$H/cases
export HTTP_PROXY=http://127.0.0.1:9 HTTPS_PROXY=http://127.0.0.1:9 http_proxy=http://127.0.0.1:9 https_proxy=http://127.0.0.1:9
export NO_PROXY=127.0.0.1,localhost no_proxy=127.0.0.1,localhost
RUNPATH="$(dirname "$PY"):/usr/local/bin:/usr/bin:/bin"

# opencode with nothing of the caller's environment
oc() {
    env -i HOME="$H" XDG_CONFIG_HOME="$XDG_CONFIG_HOME" XDG_DATA_HOME="$XDG_DATA_HOME" XDG_STATE_HOME="$XDG_STATE_HOME" \
        XDG_CACHE_HOME="$XDG_CACHE_HOME" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" TMPDIR="$TMPDIR" PATH="$RUNPATH" TERM=dumb LANG=C.UTF-8 \
        HTTP_PROXY="$HTTP_PROXY" HTTPS_PROXY="$HTTPS_PROXY" http_proxy="$http_proxy" https_proxy="$https_proxy" NO_PROXY="$NO_PROXY" \
        no_proxy="$no_proxy" OPENCODE_DISABLE_MODELS_FETCH=1 OPENCODE_DISABLE_AUTOUPDATE=1 E2E_PLUGIN_MARK="$T/logs/plugin-mark" \
        "${OC_ENV[@]}" timeout 240 "$OC" "$@"
}
OC_ENV=()
version=$(oc --version 2>/dev/null | tail -n1 || true)
if ! [[ $version =~ ([0-9]+)\.[0-9]+\.[0-9]+ ]] || [ "${BASH_REMATCH[1]}" != 2 ]; then
    echo "skipped: ${version:-this opencode} is not opencode 2"
    exit 0
fi

fx() { "$FX" "$@"; }
# py: runs python on the stdin script with the checks' helpers (custody, requests, fail) loaded
py() {
    "$PY" -c '
import json, os, sys
CASE = os.environ.get("CASE", "")
def custody():
    with open(os.path.join(CASE, "custody.log")) as f:
        return [json.loads(l) for l in f if l.strip()]
def requests(since=0):
    out = []
    with open(os.environ["REQ"]) as f:
        for i, l in enumerate(f):
            if i >= since:
                out.append(json.loads(l))
    return out
def fail(msg):
    print("FAIL: " + msg, file=sys.stderr); sys.exit(1)
def system_text(body):
    return "\n".join(json.dumps(m.get("content")) for m in body.get("messages", []) if m.get("role") == "system")
exec(sys.stdin.read())' "$@"
}
export REQ=$T/logs/requests.jsonl LOGS=$T/logs

# ---- the fake model and a global nebula MCP server (a probe that notes where it was started) ----
export E2E_FX=$FX E2E_PORT_FILE=$T/port E2E_CASE=$H/cases/e2e
"$PY" "$HERE/opencode/fake_llm.py" "$HERE/opencode/e2e_scenario.py" "$REQ" "$T/port" &
FAKE=$!
for _ in $(seq 100); do [ -s "$T/port" ] && break; sleep 0.1; done
[ -s "$T/port" ] || fail "the fake model did not start"
PORT=$(cat "$T/port")
# the user's global setup: MCP servers (tests/opencode/mcp_probe.py notes in $T/logs/mcp-started where each started) and
# a plugin; EXTRA_POLICIES are statements added to the global policies
: > "$T/logs/mcp-started"
: > "$T/logs/plugin-mark"
mkdir -p "$H/.config/opencode/plugins"
cp "$HERE/opencode/global-plugin.js" "$H/.config/opencode/plugins/globprobe.js"
global_config() {
    cat > "$H/.config/opencode/opencode.jsonc" <<EOF
{
  "\$schema": "https://opencode.ai/config.json",
  "update": "disable",
  "share": "disabled",
  "model": "fake/fake-1",
  "providers": {
    "fake": {
      "name": "Fake",
      "package": "@opencode/ai/providers/openai-compatible",
      "settings": { "baseURL": "http://127.0.0.1:$PORT/v1", "apiKey": "sk-fake" },
      "models": { "fake-1": { "name": "Fake One", "limit": { "context": 128000, "output": 8000 }, "capabilities": { "tools": true } } }
    }
  },
  "policies": [
    { "action": "provider.use", "resource": "*", "effect": "deny" },
    { "action": "provider.use", "resource": "fake", "effect": "allow" }${1:-}
  ],
  "mcp": {
    "servers": {
      "nebula": { "type": "local", "command": ["$PY", "-I", "$HERE/opencode/mcp_probe.py", "$T/logs/mcp-started", "nebula"] },
      "probea": { "type": "local", "command": ["$PY", "-I", "$HERE/opencode/mcp_probe.py", "$T/logs/mcp-started", "probea"] },
      "probeb": { "type": "local", "command": ["$PY", "-I", "$HERE/opencode/mcp_probe.py", "$T/logs/mcp-started", "probeb"], "codemode": false }
    }
  }
}
EOF
}
global_config

# instruction files above the case folder: private, and not the case's
echo "PRIVATE_HOME_MARKER: the examiner's own notes" > "$H/AGENTS.md"
mkdir -p "$H/cases"
echo "PRIVATE_PARENT_MARKER: another client's notes" > "$H/cases/CLAUDE.md"

# ---- the case, with the kit ----
CASE=$E2E_CASE
export CASE
fx case.create title="E2E opencode" dir="$CASE" authorized_by="QA lead" reference=TICKET-OC \
    purpose="Exercise the opencode case kit" hosts=127.0.0.1 > "$T/created.json" || fail "case.create"
for f in opencode.jsonc .opencode/plugins/nebula.js .opencode/agents/forensic/lead.md .opencode/agents/forensic/web.md \
         .opencode/agents/forensic/reviewer.md .opencode/commands/case/status.md .nebula/opencode/methods.json AGENTS.md; do
    [ -f "$CASE/$f" ] || fail "the kit has no $f"
done
grep -qF "const BAKED_FX = [\"$FX\"];" "$CASE/.opencode/plugins/nebula.js" || fail "the plugin does not name this nebula-fx"
py <<'EOF'
k = [e for e in custody() if e["action"] == "kit.installed"]
if not k: fail("no kit.installed entry")
w = " ".join(k[-1]["details"].get("warnings", []))
if "AGENTS.md is above the case folder" not in w or "CLAUDE.md is above the case folder" not in w:
    fail("kit.installed does not warn about the instruction files above the case: %r" % w)
EOF
CASE_SHA=$(sha256sum "$CASE/case.json" | cut -d' ' -f1)
cd "$CASE"

# run NAME DIR [opencode run args...]: one `opencode run`, its output in $T/logs/NAME.out and .err
run() {
    local name=$1 dir=$2 rc=0
    shift 2
    MARK=0
    if [ -f "$REQ" ]; then MARK=$(wc -l < "$REQ"); fi
    export MARK
    (cd "$dir" && oc run --standalone --print-logs "$@") > "$T/logs/$name.out" 2> "$T/logs/$name.err" || rc=$?
    if [ "$rc" != 0 ]; then
        tail -n 30 "$T/logs/$name.err" >&2
        fail "opencode run ($name) exited with $rc"
    fi
    grep -q 'msg="loading plugin".*\.opencode/plugins/nebula\.js' "$T/logs/$name.err" || [ "$dir" != "$CASE" ] || fail "$name: the case plugin was not loaded"
    if grep -E '\[nebula\] WARN|level=ERROR.*(plugin|nebula)|failed to load plugin' "$T/logs/$name.err" | grep -v "${WARN_OK:-^$}" >&2; then
        fail "$name: the case plugin reported a problem"
    fi
    # the kit's agents and commands all load (opencode skips a file whose frontmatter it cannot read, with a warning)
    if grep -E '(agent|command|skill) file skipped' "$T/logs/$name.err" >&2; then fail "$name: opencode skipped a file of the kit"; fi
}
# the identity a caller's environment could forge: the plugin must replace it, and keep it from the agent's shell
OC_ENV=(NEBULA_CASE="$CASE" NEBULA_ROLE=lead NEBULA_SESSION=ses_forged000000000000000000 NEBULA_APPROVAL=forged)

# ---- outside the case the user's MCP servers and plugin work (so their absence below means the case kept them out) ----
run plain "$H/elsewhere" "E2E_PLAIN"
py <<'EOF'
started = open(os.path.join(os.environ["LOGS"], "mcp-started")).read().split("\n")
for name in ("nebula", "probea", "probeb"):
    if not any(l.startswith(name + " ") for l in started): fail("the global MCP server %s did not start outside the case: the checks below would prove nothing" % name)
marks = open(os.path.join(os.environ["LOGS"], "plugin-mark")).read()
if "setup " not in marks: fail("the global plugin was not set up outside the case: %r" % marks)
body = [r["body"] for r in requests(int(os.environ["MARK"])) if r.get("body", {}).get("tools")][-1]
names = {t.get("function", t)["name"] for t in body["tools"]}
sysmsg = system_text(body)
for want in ("glob_probe", "probeb_lookup", "execute"):
    if want not in names: fail("outside the case %s is not offered: %s" % (want, sorted(names)))
for want in ("MARKER-MCP-INSTRUCTIONS-probea", "<mcp_instructions>", "GLOBAL_PLUGIN_PROMPT_MARKER", "# Code Mode", "tools.opencode."):
    if want not in sysmsg: fail("outside the case the system prompt has no %s" % want)
# Code Mode's catalog lists the server: "- probea (1 tool" before opencode 2.6.6, "- probea" from it on
if "- probea" not in sysmsg: fail("outside the case Code Mode's catalog has no probea")
EOF
: > "$T/logs/mcp-started"
: > "$T/logs/plugin-mark"

# ---- what each role is offered, and the case context in its system prompt ----
for role in reviewer web lead; do
    run "tools-$role" "$CASE" --agent "forensic/$role" "E2E_TOOLS"
    fx team.brief role="$role" > "$T/brief-$role.json"
    ROLE=$role BRIEF=$T/brief-$role.json py <<'EOF'
role = os.environ["ROLE"]
reqs = [r["body"] for r in requests(int(os.environ["MARK"])) if r.get("body", {}).get("tools")]
if not reqs: fail("%s: no request with tools reached the model" % role)
body = reqs[-1]
names = {t.get("function", t)["name"] for t in body["tools"]}
offered = {n for n in names if n.startswith("nebula_")}
expected = {"nebula_" + m.replace(".", "_") for m in json.load(open(os.environ["BRIEF"]))["tools"]}
if offered != expected:
    fail("%s is offered %s; its brief lists %s" % (role, sorted(offered - expected), sorted(expected - offered)))
foreign = sorted(n for n in names if n == "execute" or "lookup" in n or n.startswith(("probe", "glob_", "automation_", "opencode_")))
if foreign: fail("%s: tools from outside the case are offered: %s" % (role, foreign))
if role == "reviewer":
    for n in ("nebula_web_acquire", "write", "edit", "subagent", "nebula_finding_add"):
        if n in names: fail("the reviewer is offered %s" % n)
    if "nebula_finding_review" not in names: fail("the reviewer has no nebula_finding_review")
if role == "web":
    if "nebula_web_acquire" not in names: fail("the web examiner has no nebula_web_acquire")
    if "subagent" in names: fail("the web examiner may start subagents")
if role == "lead":
    for n in ("subagent", "write", "nebula_team_launch", "nebula_case_scope"):
        if n not in names: fail("the lead has no %s" % n)
    if "nebula_web_acquire" in names: fail("the lead may run live steps")
sysmsg = system_text(body)
case = os.environ["CASE"]
for want in ("Rules that always hold", "Your role:", "`%s`" % role, "Instructions from: " + os.path.join(case, "AGENTS.md")):
    if want not in sysmsg: fail("%s: the system prompt has no %r" % (role, want))
for secret in ("PRIVATE_HOME_MARKER", "PRIVATE_PARENT_MARKER"):
    if secret in sysmsg: fail("%s: the system prompt carries %s from a folder above the case" % (role, secret))
for other in ("MARKER-MCP-INSTRUCTIONS", "<mcp_instructions>", "GLOBAL_PLUGIN_PROMPT_MARKER", "# Code Mode", "- probea", "tools.opencode.", "`execute`"):
    if other in sysmsg: fail("%s: the system prompt carries %r (MCP instructions, Code Mode or another plugin's context)" % (role, other))
EOF
done
echo "ok: each role is offered exactly its tools, with the case context and without instruction files from above the case, MCP instructions, Code Mode or other plugins' context"

# ---- an examiner at work, under `opencode run` (no one to approve) ----
run web "$CASE" --agent forensic/web "E2E_WEB"
WEB_SESSION=$(py <<'EOF'
c = custody()
t = [e for e in c if e["action"] == "timeline.add" and "from opencode" in json.dumps(e["details"].get("params"))]
if len(t) != 1: fail("the nebula_timeline_add call is not in custody once: %d" % len(t))
d = t[0]["details"]
via = d.get("via", {})
if t[0]["actor"] != "web" or d.get("outcome") != "ok": fail("timeline.add: actor %r outcome %r" % (t[0]["actor"], d.get("outcome")))
if via.get("harness") != "opencode" or via.get("agent") != "forensic/web" or not str(via.get("session", "")).startswith("ses_"):
    fail("timeline.add via %r" % via)
if via.get("session") == "ses_forged000000000000000000" or not via.get("tool_call") or not via.get("message"): fail("timeline.add via %r" % via)
print(via["session"])
EOF
)
[ -f "$CASE/work/shell-env.txt" ] || fail "the agent's shell command did not run"
grep -q '^NEBULA_CASE=' "$CASE/work/shell-env.txt" || fail "the shell lost NEBULA_CASE"
if grep -E '^NEBULA_(ROLE|SESSION|APPROVAL|AGENT|HARNESS)=' "$CASE/work/shell-env.txt"; then fail "the agent's shell got identity variables"; fi
WEB_SESSION=$WEB_SESSION py <<'EOF'
sid = os.environ["WEB_SESSION"]
acts = [e for e in custody() if e["action"] == "activity.record"]
def kinds(k): return [e for e in acts if e["details"]["params"].get("kind") == k]
shells = [e for e in kinds("shell") if "shell-ran" in e["details"]["params"].get("command", "")]
if not shells or shells[0]["details"]["via"].get("session") != sid: fail("the shell command is not recorded with its session: %r" % shells)
blocked = kinds("blocked")
cmds = " | ".join(e["details"]["params"].get("command", "") + e["details"]["params"].get("url", "") for e in blocked)
for want in ("call case.info", "curl -s http://127.0.0.1:9/", "http://127.0.0.1:9/robots.txt"):
    if want not in cmds: fail("no blocked record for %r: %s" % (want, cmds))
if any(e["details"]["via"].get("agent") != "forensic/web" for e in blocked): fail("a blocked record without the agent")
if [e for e in custody() if e["action"] == "web.acquire"]: fail("the live step ran without the examiner's approval")
appr = [e["details"]["params"] for e in kinds("approval")]
if not any(a.get("reply") == "reject" and a.get("tool") == "nebula_active" and "web.acquire:url=http://127.0.0.1:" in a.get("action", "") for a in appr):
    fail("the rejected approval is not recorded: %r" % appr)
done = [r["response"]["text"] for r in requests(int(os.environ["MARK"])) if "response" in r and r["response"].get("text", "").startswith("DONE E2E_WEB")]
if not done: fail("the E2E_WEB script did not finish")
res = json.loads(done[-1][len("DONE E2E_WEB "):])
if len(res) != 6: fail("E2E_WEB saw %d tool results: %r" % (len(res), res))
for i in (2, 3, 4):
    if "Blocked by the case" not in res[i]: fail("step %d was not blocked: %r" % (i, res[i]))
if "nebula-fx is not run from the shell" not in res[2]: fail("step 2: %r" % res[2])
if "nebula_web_acquire" not in res[4]: fail("the blocked fetch does not point at nebula_web_acquire: %r" % res[4])
EOF
echo "ok: calls carry opencode's identity; the shell is scrubbed; nebula-fx, curl and fetches at the target are blocked and recorded; the live step waited and the rejection is recorded"

# ---- shell commands that look outside the case: blocked and recorded; work on the case's files runs ----
run outside "$CASE" --agent forensic/web "E2E_OUTSIDE"
py <<'EOF'
done = [r["response"]["text"] for r in requests(int(os.environ["MARK"])) if "response" in r and r["response"].get("text", "").startswith("DONE E2E_OUTSIDE")]
if not done: fail("the E2E_OUTSIDE script did not finish")
res = json.loads(done[-1][len("DONE E2E_OUTSIDE "):])
if len(res) != 4: fail("E2E_OUTSIDE saw %d tool results: %r" % (len(res), res))
for i in (0, 1, 2):
    if "Blocked by the case" not in res[i] or "outside the case" not in res[i] or "nebula_toolkit_doctor" not in res[i]: fail("step %d was not blocked: %r" % (i, res[i]))
if "summed" not in res[3]: fail("the shell could not work on the case's own files: %r" % res[3])
if not os.path.isfile(os.path.join(CASE, "work", "sum.txt")): fail("work/sum.txt was not written")
blocked = [e for e in custody() if e["action"] == "activity.record" and e["details"]["params"].get("kind") == "blocked"]
cmds = {e["details"]["params"].get("command", ""): e for e in blocked}
for want in ("ls ~/.config", "find / -maxdepth 1 -name opt", "cat $HOME/AGENTS.md"):
    e = cmds.get(want)
    if not e: fail("no blocked record for %r: %s" % (want, sorted(cmds)))
    if e["details"]["via"].get("agent") != "forensic/web" or "outside the case" not in e["details"]["params"].get("reason", ""): fail("the record of %r: %r" % (want, e["details"]))
EOF
echo "ok: shell commands that look in the home folder or sweep / are blocked and recorded; the case's own files are fine"

# ---- live steps with --auto: approved, the target's root runs; a lead is refused by nebula ----
run active "$CASE" --agent forensic/web --auto "E2E_ACTIVE"
py <<'EOF'
w = [e for e in custody() if e["action"] == "web.acquire" and e["details"].get("outcome") != "started"]
root = [e for e in w if not e["details"]["params"].get("url", "").endswith("e2e-page.html")]
lead = [e for e in w if e["details"]["params"].get("url", "").endswith("e2e-page.html")]
if not root: fail("the approved live step did not reach nebula-fx")
d = root[-1]["details"]
if d.get("outcome") != "ok": fail("the live step at the target's root did not run: %r %r" % (d.get("outcome"), d.get("error")))
if d.get("via", {}).get("harness") != "opencode" or d["via"].get("agent") != "forensic/web": fail("web.acquire via %r" % d.get("via"))
if not lead or lead[-1]["details"].get("outcome") != "refused" or "is a lead" not in lead[-1]["details"].get("error", ""):
    fail("the lead was not refused: %r" % [e["details"] for e in lead])
done = [r["response"]["text"] for r in requests(int(os.environ["MARK"])) if "response" in r and r["response"].get("text", "").startswith("DONE E2E_ACTIVE")]
if not done: fail("the E2E_ACTIVE script did not finish")
res = json.loads(done[-1][len("DONE E2E_ACTIVE "):])
if len(res) != 2 or "is a lead" not in res[1] or "Leads may be requested" not in res[1]: fail("the agent was not told why the lead was refused: %r" % res)
# the opencode process that made the calls: the same id in every via, and the isolation record says what it is
iso = [e for e in custody() if e["action"] == "activity.record" and e["details"]["params"].get("kind") == "isolation"]
proc = iso[-1]["details"]["params"].get("details", {}).get("process", {}) if iso else {}
if not proc.get("id") or d["via"].get("process") != proc["id"]: fail("web.acquire via.process %r, the isolation record's process %r" % (d["via"].get("process"), proc))
# `opencode run --standalone` runs a private `opencode serve --stdio`
if proc.get("mode") != "standalone" or proc["id"] != "%s@%s" % (proc.get("pid"), proc.get("started")): fail("the process facts: %r" % proc)
appr = [e["details"]["params"] for e in custody() if e["action"] == "activity.record" and e["details"]["params"].get("kind") == "approval"]
print("note: approvals recorded under --auto: %d (opencode %s)" % (len(appr) - 1, "asks and answers itself" if len(appr) > 1 else "does not ask"))
EOF
echo "ok: with --auto the live step at the target's root runs and lands in custody, a lead is refused, and calls name their opencode process"

# ---- a session another opencode process worked on goes on in a new one (lab run 3: the shared service resumed the
# sessions of a killed standalone run): the plugin records the move before the session's first step there ----
SID=$(py <<'EOF'
print([e for e in custody() if e["action"] == "web.acquire" and e["details"].get("outcome") == "ok"][-1]["details"]["via"]["session"])
EOF
) || fail "the session of the live step"
export SID
WARN_OK='was worked on by another opencode process' run resumed "$CASE" --agent forensic/web --session "$SID" "E2E_RESUMED"
grep -q "session $SID was worked on by another opencode process" "$T/logs/resumed.err" || fail "the plugin did not warn about the resumed session"
py <<'EOF'
sid = os.environ["SID"]
mine = [e for e in custody() if e["details"].get("via", {}).get("session") == sid]
moved = [e for e in mine if e["action"] == "activity.record" and e["details"]["params"].get("kind") == "session" and e["details"]["params"].get("details", {}).get("resumed")]
if len(moved) != 1: fail("one resumed record for the session, got %d" % len(moved))
d = moved[0]["details"]
facts = d["params"]["details"]["process"]
before = [e for e in mine if e["seq"] < moved[0]["seq"]]
if not before or d["params"]["details"]["previous_process"] != before[-1]["details"]["via"].get("process"): fail("previous_process %r" % d["params"]["details"])
if facts["id"] == d["params"]["details"]["previous_process"] or d["via"].get("process") != facts["id"] or facts.get("mode") != "standalone": fail("the new process %r" % facts)
if not d["params"]["summary"].startswith("resumed in another opencode process: a standalone opencode (pid %s, started " % facts["pid"]): fail(d["params"]["summary"])
after = [e for e in mine if e["seq"] > moved[0]["seq"]]
if not any(e["action"] == "timeline.add" and e["details"]["via"].get("process") == facts["id"] for e in after): fail("the session's step there is not after the record")
if any(e["action"] == "timeline.add" for e in mine if e["seq"] < moved[0]["seq"] and e["details"]["via"].get("process") == facts["id"]): fail("a step of the new process came before the record")
EOF
"$FX" team.status case="$CASE" > "$LOGS/team-status.json" || fail "team.status"
SID="$SID" py <<'EOF'
st = json.load(open(os.path.join(os.environ["LOGS"], "team-status.json")))
w = [x for x in st.get("warnings", []) if os.environ["SID"] in x]
if not w or "a standalone opencode" not in w[0] or "a process the team did not start" not in w[0]: fail("team.status does not warn about the moved session: %r" % st.get("warnings"))
EOF
echo "ok: a session another opencode process worked on is recorded as resumed in the new one, and team.status warns about it"

# ---- an examiner's own derived artifact, and large results ----
printf 'e2e evidence\n' > "$T/e2e-evidence.txt"
EVIDENCE=$(fx evidence.add path="$T/e2e-evidence.txt" description="E2E evidence for a derived artifact" | "$PY" -c 'import json,sys; print(json.load(sys.stdin)["id"])') || fail "evidence.add"
OTHER=$(NEBULA_ROLE=mobile-static fx derived.begin kind=other inputs="$EVIDENCE" | "$PY" -c 'import json,os,sys; print(os.path.relpath(json.load(sys.stdin)["dir"], os.environ["CASE"]))') || fail "derived.begin (mobile-static)"
for i in 1 2 3; do
    fx timeline.add time="2026-12-18T12:00:0${i}Z" description="E2E-BIG-$i $("$PY" -c 'print("x" * 25000)')" > /dev/null || fail "timeline.add"
done
printf '{"evidence": "%s", "other": "%s"}\n' "$EVIDENCE" "$OTHER" > "$T/logs/derived-setup.json"
TOOL_OUTPUT=$XDG_DATA_HOME/opencode/tool-output
mkdir -p "$TOOL_OUTPUT"
echo "a result opencode saved earlier" > "$TOOL_OUTPUT/tool_e2e_marker"
run derived "$CASE" --agent forensic/web "E2E_DERIVED"
OTHER=$OTHER TOOL_OUTPUT=$TOOL_OUTPUT py <<'EOF'
import glob, hashlib, re
done = [r["response"]["text"] for r in requests(int(os.environ["MARK"])) if "response" in r and r["response"].get("text", "").startswith("DONE E2E_DERIVED")]
if not done: fail("the E2E_DERIVED script did not finish")
res = json.loads(done[-1][len("DONE E2E_DERIVED "):])
if len(res) != 9: fail("E2E_DERIVED saw %d tool results: %r" % (len(res), res))
began = json.loads(res[0])
folder = os.path.join(CASE, os.path.relpath(began["dir"], CASE))
if open(os.path.join(folder, "out.txt")).read() != "E2E derived output\n": fail("the examiner could not write into the artifact it began: %r" % res[1])
if "Blocked by the case" not in res[3] or "is sealed" not in res[3] or os.path.exists(os.path.join(folder, "late.txt")): fail("a write into the sealed artifact: %r" % res[3])
if "was begun by mobile-static, not by the web role" not in res[4] or os.path.exists(os.path.join(CASE, os.environ["OTHER"], "planted.txt")): fail("a write into another role's artifact: %r" % res[4])
if "denied" not in res[5].lower() or json.load(open(os.path.join(folder, "derived.json"))).get("id") != began["id"]: fail("the artifact's record was written: %r" % res[5])
acts = [e["details"]["params"] for e in custody() if e["action"] == "activity.record"]
blocked = [a for a in acts if a.get("kind") == "blocked" and a.get("tool") == "edit"]
paths = sorted(a.get("path", "") for a in blocked)
if not any(p.endswith("/late.txt") for p in paths) or not any(p.endswith("/planted.txt") for p in paths): fail("the refused writes are not recorded: %r" % blocked)
if any(os.path.isabs(p) for p in paths): fail("a refused write is recorded with an absolute path: %r" % paths)
writes = [a for a in acts if a.get("kind") == "write" and a.get("path", "").endswith("/out.txt")]
if not writes: fail("the write into the artifact is not recorded")
# the large timeline: its head and where the rest is reached the model; the whole of it is in the case
tool_texts = [m for r in requests(int(os.environ["MARK"])) for m in r.get("body", {}).get("messages", []) if m.get("role") == "tool"]
def text(m):
    c = m.get("content")
    return c if isinstance(c, str) else " ".join(p.get("text", "") for p in c or [] if isinstance(p, dict))
notes = [text(m) for m in tool_texts if "[nebula: this result is" in text(m)]
if not notes: fail("no tool result says it was kept in the case")
kept = re.search(r"kept in the case at (\.nebula/results/[^:]+-nebula_timeline_list-[^:]+\.json):", notes[-1])
if not kept: fail("the timeline's note: %r" % notes[-1][-400:])
whole = open(os.path.join(CASE, kept.group(1))).read()
if not all("E2E-BIG-%d" % i in whole for i in (1, 2, 3)): fail("the kept timeline is not whole")
if os.stat(os.path.join(CASE, kept.group(1))).st_mode & 0o777 != 0o600: fail("the kept result is not 0600")
if len(notes[-1]) > 24 * 1024: fail("the model got %d characters of the timeline" % len(notes[-1]))
results = [a for a in acts if a.get("kind") == "result"]
r = [a for a in results if a.get("path") == kept.group(1)]
if not r or r[0]["details"].get("sha256") != hashlib.sha256(whole.encode()).hexdigest(): fail("the kept timeline is not in custody with its hash: %r" % results)
# the long shell output: copied into the case, and the result names the copy
shell = [text(m) for m in tool_texts if "full output saved to" in text(m)]
if not shell: fail("the long shell output was not cut by opencode: the check proves nothing")
copy = re.search(r"full output saved to (\.nebula/results/[^\]]+-shell-[^\]]+\.out)\]", shell[-1])
if not copy or os.environ["XDG_DATA_HOME"] in shell[-1]: fail("the shell result does not name the case's copy: %r" % shell[-1][-300:])
if open(os.path.join(CASE, copy.group(1))).read() != "".join("%d\n" % i for i in range(1, 40001)): fail("the copy of the shell output is not whole")
# nothing in opencode's own tool-output folder but what was there; and it is not read
if sorted(os.listdir(os.environ["TOOL_OUTPUT"])) != ["tool_e2e_marker"]: fail("opencode saved results in its data folder: %r" % os.listdir(os.environ["TOOL_OUTPUT"]))
if "denied" not in res[8].lower() or "a result opencode saved earlier" in res[8]: fail("opencode's tool-output folder was read: %r" % res[8])
own = glob.glob(os.path.join(os.environ["XDG_DATA_HOME"], "opencode", "shell", "*", "*.out"))
print("note: opencode's shell keeps its own copy of every command's output in its data folder (%d files now), outside the case" % len(own))
EOF
echo "ok: an examiner writes into the artifact it began and nowhere else in derived/; large results stay in the case, none in opencode's tool-output folder"

# ---- the lead: the record cannot be edited, notes can; a subagent's calls carry its own session and its parent ----
run lead "$CASE" --agent forensic/lead "E2E_LEAD"
[ ! -e "$CASE/evidence/planted.txt" ] || fail "the lead wrote into evidence/"
[ ! -e "$CASE/evidence/planted-abs.txt" ] || fail "the lead wrote into evidence/ by absolute path"
[ "$(sha256sum "$CASE/case.json" | cut -d' ' -f1)" = "$CASE_SHA" ] || fail "the lead rewrote case.json"
[ ! -e "$CASE/loose.md" ] || fail "the lead wrote outside notes/ and work/"
grep -q "E2E lead notes" "$CASE/notes/lead.md" || fail "the lead could not write its notes"
fx team.status > "$T/status.json"
STATUS=$T/status.json py <<'EOF'
c = custody()
acts = [e for e in c if e["action"] == "activity.record"]
writes = [e for e in acts if e["details"]["params"].get("kind") == "write" and e["details"]["params"].get("path") == "notes/lead.md"]
if not writes: fail("the lead's write of its notes is not recorded")
lead = writes[0]["details"]["via"]
if lead.get("agent") != "forensic/lead" or writes[0]["actor"] != "lead": fail("the lead's write: %r" % lead)
child = [e for e in c if e["action"] == "timeline.add" and "from a subagent" in json.dumps(e["details"].get("params"))]
if len(child) != 1: fail("the subagent's nebula_timeline_add is not in custody once: %d" % len(child))
via = child[0]["details"]["via"]
if child[0]["actor"] != "web" or via.get("agent") != "forensic/web": fail("the subagent's call: actor %r via %r" % (child[0]["actor"], via))
if via.get("parent_session") != lead.get("session") or via.get("session") == lead.get("session"):
    fail("the subagent's session %r / parent %r, the lead's %r" % (via.get("session"), via.get("parent_session"), lead.get("session")))
sess = [e for e in acts if e["details"]["params"].get("kind") == "session"]
if not any(e["details"]["via"].get("session") == via["session"] and e["details"]["via"].get("parent_session") == lead["session"] for e in sess):
    fail("the subagent session is not recorded: %r" % [e["details"]["via"] for e in sess])
subs = json.load(open(os.environ["STATUS"])).get("subagents", [])
if not any(s.get("session") == via["session"] and s.get("parent_session") == lead["session"] and s.get("agent") == "forensic/web" for s in subs):
    fail("team.status does not list the subagent session: %r" % subs)
sub = [e for e in acts if e["details"]["params"].get("kind") == "subagent"]
if not sub: fail("the lead's subagent step is not recorded")
EOF
echo "ok: evidence/, case.json and files outside notes/ and work/ cannot be edited (relative or absolute path), notes/ can; a subagent's calls carry its session and parent; team.status lists it"

# ---- the case kept the user's MCP servers and plugin out of every run above ----
if [ -s "$T/logs/mcp-started" ]; then fail "global MCP servers started in the case: $(cat "$T/logs/mcp-started")"; fi
if [ -s "$T/logs/plugin-mark" ]; then fail "the global plugin was loaded in the case: $(cat "$T/logs/plugin-mark")"; fi
fx team.status > "$T/status.json"
STATUS=$T/status.json py <<'EOF'
iso = [e for e in custody() if e["action"] == "activity.record" and e["details"]["params"].get("kind") == "isolation"]
if not iso: fail("no isolation record")
for e in iso:
    p = e["details"]["params"]
    if p.get("summary") != "opencode in the case: no MCP server and no plugin besides nebula's": fail("isolation record: %r" % p)
    if not isinstance(p.get("details", {}).get("mcp_kept_out"), int) or any(n in json.dumps(p) for n in ("probea", "probeb")): fail("isolation record names the user's MCP servers: %r" % p)
    if e["details"]["via"].get("harness") != "opencode": fail("isolation record via %r" % e["details"]["via"])
w = json.load(open(os.environ["STATUS"])).get("warnings", [])
if any("opencode in this case" in x or "does not deny MCP servers" in x for x in w): fail("team.status warns: %r" % w)
EOF
echo "ok: no global MCP server started and the global plugin was not loaded in the case; opencode reported a clean start"

# ---- a broader policy lets them in (the user's global config allows the plugin and a server): the case plugin keeps
# their tools and text away from the agents, and says so ----
global_config ',
    { "action": "plugin.use", "resource": "'"$H"'/.config/opencode/plugins/globprobe.js", "effect": "allow" },
    { "action": "mcp.use", "resource": "probeb", "effect": "allow" }'
WARN_OK='team.status shows this to the examiner' run allowed "$CASE" --agent forensic/web "E2E_TOOLS"
grep -q "setup $CASE" "$T/logs/plugin-mark" || fail "the global allow did not let the plugin in: the checks below would prove nothing"
fx team.status > "$T/status.json"
STATUS=$T/status.json py <<'EOF'
body = [r["body"] for r in requests(int(os.environ["MARK"])) if r.get("body", {}).get("tools")][-1]
names = {t.get("function", t)["name"] for t in body["tools"]}
foreign = sorted(n for n in names if n == "execute" or "lookup" in n or n.startswith(("probe", "glob_", "automation_", "opencode_")))
if foreign: fail("tools a broader policy let in are offered: %s" % foreign)
sysmsg = system_text(body)
for other in ("MARKER-MCP-INSTRUCTIONS", "GLOBAL_PLUGIN_PROMPT_MARKER", "<mcp_instructions>", "# Code Mode", "`execute`"):
    if other in sysmsg: fail("the system prompt carries %r" % other)
iso = [e["details"]["params"] for e in custody() if e["action"] == "activity.record" and e["details"]["params"].get("kind") == "isolation"][-1]
d = iso.get("details", {})
if d.get("plugins") != ["globprobe"] or not isinstance(d.get("mcp_kept_out"), int) or d["mcp_kept_out"] + len(d.get("mcp_connected", [])) < 1: fail("isolation record: %r" % iso)
for name in ("probea", "probeb"):
    if name in json.dumps(iso) and name not in d.get("mcp_connected", []): fail("the isolation record names %s, a server that did not connect: %r" % (name, iso))
w = json.load(open(os.environ["STATUS"])).get("warnings", [])
if not any("opencode in this case" in x and "globprobe" in x for x in w): fail("team.status does not warn: %r" % w)
started = [l for l in open(os.path.join(os.environ["LOGS"], "mcp-started")).read().split("\n") if l]
print("note: with a broader allow, MCP servers started in the case: %s; connected: %s" % (started or "none", d.get("mcp_connected")))
EOF
echo "ok: a plugin and a server a broader policy lets in stay away from the agents, and the isolation record and team.status say so"

fx case.verify > "$T/verify.json" || fail "case.verify"
VERIFY=$T/verify.json py <<'EOF'
d = json.load(open(os.environ["VERIFY"]))
if d.get("ok") is not True: fail("case.verify: %r" % d.get("problems"))
EOF
echo "e2e_opencode: all checks passed ($version${E2E_NETNS:+, private network namespace})"
