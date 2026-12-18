#!/usr/bin/env bash
# Profiles/secrets, launcher, LLM plumbing, integrations installer and the MCP bridge - all headless, with a throw-away HOME.
set -euo pipefail
BIN=$(realpath "${1:-./build/nebula}")
HERE=$(cd "$(dirname "$0")" && pwd)
export HOME=$(mktemp -d)
# keep shells started inside panes out of the real user configuration too: fish/mise otherwise reorder PATH
# ahead of the fake agent CLIs below
export XDG_CONFIG_HOME=$HOME/.config XDG_DATA_HOME=$HOME/.local/share XDG_STATE_HOME=$HOME/.local/state
unset WAYLAND_DISPLAY DISPLAY
export QT_FORCE_STDERR_LOGGING=1  # Qt logs to journald when stderr is not a tty
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_QPA_PLATFORMTHEME= GDK_BACKEND= NEBULA_SECRETS=file
export NEBULA_SOCKET=${XDG_RUNTIME_DIR:-/tmp}/nebula-e2e-a.sock
export NEBULA_STATE_DIR=$HOME/state
PORT=$((20000 + RANDOM % 20000))
LOG=$HOME/llm.log
GUI=; FAKE=
ctl() { "$BIN" ctl "$@"; }
fail() { echo "FAIL: $*" >&2; cat "$HOME"/fake_*.err >&2 2>/dev/null; exit 1; }
# kill only the pty daemon bound to THIS test's socket, never the user's real one
kill_host() { for pid in $(pgrep -f "$BIN --host" 2>/dev/null); do tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | grep -qx "NEBULA_SOCKET=$NEBULA_SOCKET" && kill "$pid" 2>/dev/null || true; done; }
cleanup() { ctl action.run action=kill-session >/dev/null 2>&1 || true; kill $GUI $FAKE 2>/dev/null || true; kill_host; rm -rf "$HOME" "$NEBULA_SOCKET" "$NEBULA_SOCKET.host"; }
trap cleanup EXIT

# fake `devin` CLI so the launcher's devin preset can be exercised without network or accounts
mkdir -p "$HOME/fakebin"
cat > "$HOME/fakebin/devin" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" > "$HOME/devin.args"
printf 'devin ready\n'
exec sh
EOF
chmod +x "$HOME/fakebin/devin"
# fake opencode 2: `api ...` records what it was asked; the TUI records its arguments, writes the OSC 7501 reports a real
# opencode 2.5.1 TUI writes (probe, idle) and then one more per line typed into it: work, ask, end
cat > "$HOME/fakebin/opencode" <<'EOF'
#!/bin/sh
if [ "$1" = api ]; then printf '%s\n' "$@" > "$HOME/opencode.api"; echo '{}'; exit 0; fi
printf '%s\n' "$@" > "$HOME/opencode.args"
sid=$2
printf '\033]7501;?\033\\\033]7501;state=idle:app=opencode\033\\'
printf 'opencode ready\n'
while read -r line; do
  case $line in
    work) printf '\033]7501;state=working:id=%s:app=opencode:title=%s\033\\' "$sid" "$(printf 'a turn' | base64)" ;;
    ask) printf '\033]7501;state=blocked:id=%s:kind=permission:app=opencode:msg=%s\033\\' "$sid" "$(printf 'Permission needs input' | base64)" ;;
    end) printf '\033]7501;state=clear:id=%s\033\\\033]7501;state=idle:app=opencode\033\\' "$sid" ;;
  esac
done
EOF
chmod +x "$HOME/fakebin/opencode"
export PATH="$HOME/fakebin:$PATH"

python3 "$HERE/fake_llm.py" "$LOG" "$PORT" & FAKE=$!
"$BIN" & GUI=$!
for _ in $(seq 60); do ctl ping >/dev/null 2>&1 && break; sleep 0.1; done
ctl ping >/dev/null || fail "gui did not start"
wait_read() { for _ in $(seq 40); do ctl pane.read pane="$1" scrollback=true | grep -q "$2" && return 0; sleep 0.1; done; return 1; }

# ---- profiles & secrets
ctl profile.set name=work provider=anthropic key=sk-work "env={\"NEBULA_BASE_URL\":\"http://127.0.0.1:$PORT\"}"
ctl profile.set name=oai provider=openai key=sk-oai "env={\"NEBULA_BASE_URL\":\"http://127.0.0.1:$PORT/v1\"}"
ctl profile.set name=gem provider=gemini key=sk-gem "env={\"NEBULA_BASE_URL\":\"http://127.0.0.1:$PORT\"}"
ctl profile.set name=badp provider=anthropic key=bad "env={\"NEBULA_BASE_URL\":\"http://127.0.0.1:$PORT\"}"
ctl profile.list | grep -q sk- && fail "profile.list leaked a secret"
grep -q sk-work "$HOME/.config/nebula/profiles.json" && fail "secret written to profiles.json"
[ "$(stat -c %a "$HOME/.config/nebula/secrets.json")" = 600 ] || fail "secrets file not 0600"
echo "profiles: ok"

# ---- LLM providers
ctl profile.test name=work; ctl profile.test name=oai; ctl profile.test name=gem
{ ctl profile.test name=badp 2>&1 || true; } | grep -q "invalid api key" || fail "bad key should report the provider error"
[ "$(ctl llm.ask prompt=hi profile=work)" = "echo fake-reply" ] || fail "anthropic reply"
grep -q '"x-api-key": "sk-work"' "$LOG" || fail "anthropic auth header"
grep -q '/v1/chat/completions' "$LOG" && grep -q 'Bearer sk-oai' "$LOG" || fail "openai request"
grep -q 'x-goog-api-key' "$LOG" || fail "gemini request"
echo "llm: ok"

# ---- launcher: profile env injection, cwd, worktree
P=$(ctl pane.list | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["id"])')
R=$(ctl agent.launch agent=shell profile=work where=split-right)
N=$(echo "$R" | python3 -c 'import json,sys;print(json.load(sys.stdin)["pane"])')
ctl pane.send_text pane="$N" text='echo "key=$ANTHROPIC_API_KEY prof=$NEBULA_PROFILE"' enter=true
wait_read "$N" "^key=sk-work prof=work" || fail "profile env not injected into the pane"
ctl pane.send_text pane="$P" text='echo "key=[$ANTHROPIC_API_KEY]"' enter=true
wait_read "$P" "^key=\[\]" || fail "profile leaked into a pane that did not ask for it"

REPO=$HOME/repo; mkdir -p "$REPO"; git -C "$REPO" init -q; git -C "$REPO" -c user.email=a@b -c user.name=t commit -q --allow-empty -m init
W=$(ctl agent.launch agent=shell cwd="$REPO" worktree=true branch=feat/x where=tab)
echo "$W" | grep -q "repo-feat-x" || fail "worktree path: $W"
[ -d "$REPO-feat-x" ] || fail "worktree not created"
# from inside that worktree, the next one is its sibling, branched off the main checkout
W=$(ctl agent.launch agent=shell cwd="$REPO-feat-x" worktree=true branch=feat/y where=tab)
echo "$W" | grep -q '"/[^"]*/repo-feat-y"' || fail "worktree from a worktree should be a sibling: $W"
{ ctl agent.launch agent=shell cwd=/nonexistent 2>&1 || true; } | grep -q "does not exist" || fail "bad cwd should error"
{ ctl agent.launch agent=shell profile=nope 2>&1 || true; } | grep -q "unknown profile" || fail "unknown profile should error"
ctl agent.presets | grep -q claude || fail "presets"
# devin's prompt is not a positional argument: it has to go after `--`, or it is parsed as a desktop path
D=$(ctl agent.launch agent=devin prompt="fix flaky tests" where=tab)
echo "$D" | grep -q '"ok": *true' || fail "devin launch failed: $D"
DP=$(echo "$D" | python3 -c 'import json,sys;print(json.load(sys.stdin)["pane"])')
for _ in $(seq 40); do [ -f "$HOME/devin.args" ] && break; sleep 0.1; done
[ -f "$HOME/devin.args" ] || fail "devin preset did not launch in pane $DP: $(ctl pane.read pane="$DP" scrollback=true 2>&1 | tail -c 500)"
python3 - "$HOME" <<'PY'
import sys
args = open(f"{sys.argv[1]}/devin.args").read().splitlines()
assert args == ["--", "fix flaky tests"], args
PY
echo "launcher: ok"

# ---- opencode 2: `nebula opencode-start` creates the session with the agent and the model (`opencode api
# session.create`), then becomes `opencode --session <id>` (opencode 2 refuses --model and --agent); the TUI's OSC 7501
# reports set the pane's state and session; the MCP bridge finds the pane from params._meta, not from its environment
{ ctl agent.launch agent=opencode model='no provider' 2>&1 || true; } | grep -q "model" || fail "a bad model must be refused"
{ ctl agent.launch agent=shell session=ses_x 2>&1 || true; } | grep -q "opencode" || fail "session is for opencode panes only"
O=$(ctl agent.launch agent=opencode harness_agent=forensic/web model='fake/fake-two#high' prompt="look at E-0001" where=tab)
OP=$(echo "$O" | python3 -c 'import json,sys;print(json.load(sys.stdin)["pane"])')
SID=$(echo "$O" | python3 -c 'import json,sys;print(json.load(sys.stdin)["session"])')
echo "$SID" | grep -Eq '^ses_[0-9a-z]{26}$' || fail "agent.launch session: $O"
for _ in $(seq 60); do [ -f "$HOME/opencode.args" ] && break; sleep 0.1; done
[ -f "$HOME/opencode.args" ] || fail "opencode did not start in pane $OP: $(ctl pane.read pane="$OP" scrollback=true 2>&1 | tail -c 500)"
python3 - "$HOME" "$SID" "$OP" <<'PY'
import json, sys
h, sid, pane = sys.argv[1], sys.argv[2], int(sys.argv[3])
assert open(f"{h}/opencode.args").read().splitlines() == ["--session", sid, "--prompt", "look at E-0001"]
api = open(f"{h}/opencode.api").read().splitlines()
assert api[:3] == ["api", "session.create", "--data"], api
d = json.loads(api[3])
assert d["id"] == sid and d["agent"] == "forensic/web", d
assert d["model"] == {"providerID": "fake", "id": "fake-two", "variant": "high"}, d
assert d["metadata"]["nebula"]["pane"] == pane, d
PY
og() { ctl pane.get pane="$OP" | python3 -c "import json,sys;print(json.load(sys.stdin).get('$1'))"; }
for _ in $(seq 60); do [ "$(og agent)" = opencode ] && [ "$(og state)" = idle ] && break; sleep 0.1; done
[ "$(og agent)" = opencode ] || fail "opencode pane agent: $(og agent)"
[ "$(og agent_session)" = "$SID" ] || fail "agent_session: $(og agent_session)"
[ "$(og state)" = idle ] || fail "the TUI's idle report: '$(og state)'"
[ "$(og process)" = opencode ] || fail "pane.get process (the foreground program): '$(og process)'"
[ "$(ctl pane.find agent_session="$SID" | python3 -c 'import json,sys;print(json.load(sys.stdin)["pane"])')" = "$OP" ] || fail "pane.find"
{ ctl pane.find agent_session=ses_nobody 2>&1 || true; } | grep -q "no pane" || fail "pane.find of an unknown session"
# the end of a turn is "done" rather than "idle" when the pane is not the active one
reached() { [ "$1" = "$2" ] || { [ "$2" = idle ] && [ "$1" = done ]; }; }
for step in work:working ask:blocked end:idle; do
  ctl pane.send_text pane="$OP" text="${step%%:*}" enter=true
  for _ in $(seq 40); do s=$(og state); reached "$s" "${step#*:}" && break; sleep 0.1; done
  reached "$s" "${step#*:}" || fail "after '${step%%:*}' the pane is '$s', not ${step#*:}"
done
# the bridge's environment is another client's (a shared opencode service): _meta names the caller
OUT=$( (printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"t","version":"1"}}}' \
  "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"whoami\",\"arguments\":{},\"_meta\":{\"ai.opencode/sessionID\":\"$SID\"}}}" \
  '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"whoami","arguments":{}}}' ) | NEBULA_PANE="$P" NEBULA_ROLE=web "$BIN" mcp)
echo "$OUT" | python3 -c '
import json, sys
op, p, sid = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
r = {m["id"]: m for m in map(json.loads, sys.stdin)}
w = json.loads(r[2]["result"]["content"][0]["text"])
assert w["pane"] == op and w["harness"] == "opencode" and w["session"] == sid and "role" not in w, w
w = json.loads(r[3]["result"]["content"][0]["text"])
assert w["pane"] == p and w["role"] == "web", w
' "$OP" "$P" "$SID" || fail "mcp caller from _meta: $OUT"
echo "opencode: ok"

# ---- keybindings edited through the API: keys.conf keeps comments and other lines, holds only overrides
CONF="$HOME/.config/nebula/keys.conf"
mkdir -p "$(dirname "$CONF")"; printf '# mine\nAlt+Left = focus-left\n' > "$CONF"
km() { ctl keys.list | python3 -c "import json,sys;print([e for e in json.load(sys.stdin) if e['action']=='$1'][0]['$2'])"; }
ctl keys.add action=split-right keys=ctrl+alt+k
grep -qx 'Ctrl+Alt+K = split-right' "$CONF" || fail "keys.add not written canonically: $(cat "$CONF")"
[ "$(km split-right changed)" = True ] || fail "changed flag"
ctl keys.add action=split-right keys=Ctrl+Shift+E                  # taken from split-down
[ "$(km split-down keys)" = "[]" ] || fail "conflicting key not moved: $(km split-down keys)"
ctl keys.reset action=split-down                                   # gives it back
[ "$(km split-down keys)" = "['Ctrl+Shift+E']" ] || fail "reset did not restore the default"
ctl keys.remove action=split-right keys=Ctrl+Shift+D                # a default: unbound with 'none'
grep -qx 'Ctrl+Shift+D = none' "$CONF" || fail "removing a default must write none"
[ "$(km toggle-help keys)" = "['Ctrl+Shift+?']" ] || fail "keys must be shown as written: $(km toggle-help keys)"
{ ctl keys.add action=nope keys=Ctrl+Alt+J 2>&1 || true; } | grep -q 'unknown or not editable' || fail "unknown action accepted"
ctl keys.reset
[ "$(grep -v '^#' "$CONF" | grep -c .)" = 0 ] || fail "reset all left bindings: $(cat "$CONF")"
grep -qx '# mine' "$CONF" || fail "comment lost"
[ "$(km split-right keys)" = "['Ctrl+Shift+D']" ] || fail "defaults after reset all"
echo "keybindings: ok"

# ---- integrations (throw-away HOME)
mkdir -p "$HOME/.claude" "$HOME/.codex" "$HOME/.gemini" "$HOME/.config/opencode" "$HOME/.config/devin"
echo '{"theme":"dark","hooks":{"Stop":[{"hooks":[{"type":"command","command":"echo mine"}]}]}}' > "$HOME/.claude/settings.json"
echo '{"model":"x"}' > "$HOME/.gemini/settings.json"
printf 'model = "gpt"\n\n[tui]\nfoo = 1\n' > "$HOME/.codex/config.toml"
echo '{"agent":{"model":"x"}}' > "$HOME/.config/devin/config.json"
echo '{"mcpServers":{"mine":{"command":"x"}}}' > "$HOME/.config/devin/mcp_config.json"
for a in claude opencode codex devin; do ctl integration.install agent=$a kind=hooks; done
ctl integration.install agent=claude kind=hooks   # idempotent
python3 - "$HOME" <<'PY'
import json, sys
h = sys.argv[1]
s = json.load(open(f"{h}/.claude/settings.json"))
assert s["theme"] == "dark", "settings clobbered"
stop = s["hooks"]["Stop"]
assert any("echo mine" in x["hooks"][0]["command"] for x in stop), "user hook lost"
assert sum("pane.report_state" in x["hooks"][0]["command"] for x in stop) == 1, "duplicate hook"
assert set(s["hooks"]) == {"UserPromptSubmit", "PreToolUse", "Notification", "Stop", "SessionEnd"}
d = json.load(open(f"{h}/.config/devin/config.json"))
assert d["agent"]["model"] == "x", "devin settings clobbered"
assert set(d["hooks"]) == {"UserPromptSubmit", "PreToolUse", "PostToolUse", "PermissionRequest", "Stop", "SessionEnd"}
perm = d["hooks"]["PermissionRequest"]
assert len(perm) == 1 and "state=blocked" in perm[0]["hooks"][0]["command"], perm
PY
grep -q '^notify = \[' "$HOME/.codex/config.toml" || fail "codex notify missing"
[ "$(head -1 "$HOME/.codex/config.toml")" != "" ] && sed -n '/^notify/,$p' "$HOME/.codex/config.toml" | grep -q '^\[tui\]' || fail "codex notify must precede tables"
# opencode 2 reports its state itself: nothing is installed, and an older nebula's opencode 1 plugin (which opencode 2
# rejects) is taken away; a plugin of the user's own is not
[ ! -e "$HOME/.config/opencode/plugins/nebula.js" ] || fail "opencode 2 needs no plugin"
mkdir -p "$HOME/.config/opencode/plugins"
printf '// managed by nebula - reports agent state to the nebula sidebar\nexport const NebulaPlugin = async () => ({})\n' > "$HOME/.config/opencode/plugins/nebula.js"
ctl integration.install agent=opencode kind=hooks
[ ! -e "$HOME/.config/opencode/plugins/nebula.js" ] || fail "old nebula opencode plugin not removed"
printf '// mine\nexport default {}\n' > "$HOME/.config/opencode/plugins/nebula.js"
ctl integration.install agent=opencode kind=hooks
grep -q '^// mine' "$HOME/.config/opencode/plugins/nebula.js" || fail "user's own plugin removed"
rm "$HOME/.config/opencode/plugins/nebula.js"
# the installed hook command must be a no-op success outside nebula and report inside a pane
CMD=$(python3 -c "import json,os;print([x for x in json.load(open(os.environ['HOME']+'/.claude/settings.json'))['hooks']['Stop'] if 'report_state' in x['hooks'][0]['command']][0]['hooks'][0]['command'])")
env -u NEBULA_PANE bash -c "$CMD" || fail "hook must succeed outside nebula"
ctl pane.send_text pane="$P" text="$(python3 -c "import json,os;print([x for x in json.load(open(os.environ['HOME']+'/.claude/settings.json'))['hooks']['Stop'] if 'report_state' in x['hooks'][0]['command']][0]['hooks'][0]['command'])")" enter=true
for a in opencode gemini codex devin; do ctl integration.install agent=$a kind=mcp; done
python3 - "$HOME" <<'PY'
import json, sys
h = sys.argv[1]
o = json.load(open(f"{h}/.config/opencode/opencode.json"))["mcp"]
assert o["servers"]["nebula"]["type"] == "local" and o["servers"]["nebula"]["command"][1:] == ["mcp"] and "nebula" not in o, o
g = json.load(open(f"{h}/.gemini/settings.json")); assert g["model"] == "x" and "nebula" in g["mcpServers"]
d = json.load(open(f"{h}/.config/devin/mcp_config.json"))
assert "nebula" in d["mcpServers"] and "mine" in d["mcpServers"], d
PY
grep -q '\[mcp_servers.nebula\]' "$HOME/.codex/config.toml" || fail "codex mcp"
ctl integration.list | grep -q '"mcp": true' || fail "integration.list"
ctl integration.list | python3 -c "import json,sys; rows=json.load(sys.stdin); d=[i for i in rows if i['id']=='devin'][0]; assert d['hooks'] is True and d['mcp'] is True, d" || fail "devin integration.list"
for a in claude opencode codex devin; do ctl integration.remove agent=$a kind=hooks; done
for a in opencode gemini codex devin; do ctl integration.remove agent=$a kind=mcp; done
python3 - "$HOME" <<'PY'
import json, sys
h = sys.argv[1]
s = json.load(open(f"{h}/.claude/settings.json"))
assert s["hooks"]["Stop"][0]["hooks"][0]["command"] == "echo mine" and len(s["hooks"]) == 1, s
assert "mcpServers" not in json.load(open(f"{h}/.gemini/settings.json"))
d = json.load(open(f"{h}/.config/devin/config.json"))
assert d["agent"]["model"] == "x" and "hooks" not in d, d
m = json.load(open(f"{h}/.config/devin/mcp_config.json"))
assert "nebula" not in m["mcpServers"] and "mine" in m["mcpServers"], m
PY
! grep -q 'nebula\|report_state' "$HOME/.codex/config.toml" || fail "codex config not restored"
echo "integrations: ok"

# opencode accepts JSONC: a trailing comma must not stop the installer; comments must not be silently dropped
printf '{\n  "model": "x",\n  "provider": {"a": {"url": "http://h/v1",},},\n}\n' > "$HOME/.config/opencode/opencode.json"
ctl integration.install agent=opencode kind=mcp || fail "opencode.json with trailing commas"
python3 -c "import json,os;d=json.load(open(os.environ['HOME']+'/.config/opencode/opencode.json'));assert d['model']=='x' and d['provider']['a']['url']=='http://h/v1' and 'nebula' in d['mcp']['servers'], d" || fail "trailing-comma config not rewritten as JSON"
ctl integration.list | python3 -c "import json,sys;assert [i for i in json.load(sys.stdin) if i['id']=='opencode'][0]['mcp'] is True" || fail "mcp not reported installed"
ctl integration.remove agent=opencode kind=mcp
printf '{\n  // my model\n  "model": "x", /* keep */\n  "url": "http://h//not-a-comment",\n}\n' > "$HOME/.config/opencode/opencode.json"
cp "$HOME/.config/opencode/opencode.json" "$HOME/oc.before"
OUT=$(ctl integration.install agent=opencode kind=mcp 2>&1) && fail "a commented config must not be rewritten"
echo "$OUT" | grep -q 'has comments' || fail "no explanation for comments: $OUT"
cmp -s "$HOME/.config/opencode/opencode.json" "$HOME/oc.before" || fail "commented config was modified"
rm "$HOME/.config/opencode/opencode.json"
printf '{"model": "y",}\n' > "$HOME/.config/opencode/opencode.jsonc"
ctl integration.install agent=opencode kind=mcp || fail "opencode.jsonc"
python3 -c "import json,os;d=json.load(open(os.environ['HOME']+'/.config/opencode/opencode.jsonc'));assert d['model']=='y' and 'nebula' in d['mcp']['servers'], d" || fail "opencode.jsonc not used"
[ ! -e "$HOME/.config/opencode/opencode.json" ] || fail "created opencode.json next to opencode.jsonc"
rm "$HOME/.config/opencode/opencode.jsonc"
printf '{"mcp":{"nebula":{"type":"local","command":["/usr/lib/nebula/bin/nebula","mcp"],"enabled":true},"mine":{"type":"local","command":["x"]}}}\n' > "$HOME/.config/opencode/opencode.json"
ctl integration.install agent=opencode kind=mcp || fail "opencode V1 entry"
python3 -c "import json,os;m=json.load(open(os.environ['HOME']+'/.config/opencode/opencode.json'))['mcp'];assert 'nebula' not in m and 'mine' in m and m['servers']['nebula']['disabled'] is False, m" || fail "V1 mcp.nebula not moved to mcp.servers"
printf '{"mcp":{"nebula":{"type":"local","command":["/home/u/my-wrapper"]}}}\n' > "$HOME/.config/opencode/opencode.json"
cp "$HOME/.config/opencode/opencode.json" "$HOME/oc.before"
OUT=$(ctl integration.install agent=opencode kind=mcp 2>&1) && fail "an mcp.nebula nebula did not write must not be replaced"
cmp -s "$HOME/.config/opencode/opencode.json" "$HOME/oc.before" || fail "foreign mcp.nebula modified"
echo "opencode jsonc: ok"

# ---- exact state via report_state + AI summary on "done"
mkdir -p "$HOME/bin"; printf '#!/bin/sh\nsleep 60\n' > "$HOME/bin/claude"; chmod +x "$HOME/bin/claude"
ctl pane.focus pane="$N"                       # P becomes an unfocused pane
ctl settings.set key=aiProfile value=work; ctl settings.set key=aiSummaries value=true
ctl pane.send_text pane="$P" text="$HOME/bin/claude" enter=true
state() { ctl pane.get pane="$P" | python3 -c 'import json,sys;print(json.load(sys.stdin)["state"])'; }
for _ in $(seq 40); do [ -n "$(state)" ] && break; sleep 0.2; done
[ -n "$(state)" ] || fail "agent not detected"
ctl pane.focus pane="$P"; sleep 1.5; ctl pane.focus pane="$N"; sleep 1     # settle: clear the startup activity
ctl pane.report_state pane="$P" state=working; sleep 1
[ "$(state)" = working ] || fail "reported working, got '$(state)'"
ctl pane.report_state pane="$P" state=blocked; sleep 1
[ "$(state)" = blocked ] || fail "reported blocked, got '$(state)'"
ctl pane.report_state pane="$P" state=working; sleep 1
ctl pane.report_state pane="$P" state=idle
for _ in $(seq 40); do [ "$(state)" = done ] && break; sleep 0.2; done
[ "$(state)" = done ] || fail "unfocused agent should be 'done', got '$(state)'"
for _ in $(seq 40); do ctl pane.get pane="$P" | grep -q '"summary": "echo fake-reply"' && break; sleep 0.2; done
ctl pane.get pane="$P" | grep -q '"summary": "echo fake-reply"' || fail "AI summary missing"
ctl pane.focus pane="$P"; sleep 1
[ "$(state)" = idle ] || fail "focusing a done agent should clear it, got '$(state)'"
echo "state+summary: ok"

# ---- MCP bridge
OUT=$( (printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"t","version":"1"}}}' \
  '{"jsonrpc":"2.0","method":"notifications/initialized"}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' \
  "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"read_pane\",\"arguments\":{\"pane\":$N,\"lines\":300}}}" \
  '{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"list_profiles","arguments":{}}}' \
  '{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"nope","arguments":{}}}' ) | "$BIN" mcp)
echo "$OUT" | python3 -c '
import json, sys
r = {m["id"]: m for m in map(json.loads, sys.stdin)}
assert r[1]["result"]["protocolVersion"] == "2025-03-26" and "tools" in r[1]["result"]["capabilities"]
names = {t["name"] for t in r[2]["result"]["tools"]}
assert {"launch_agent", "read_pane", "send_text", "wait_for_state", "list_panes", "whoami"} <= names, names
assert "key=sk-work" in r[3]["result"]["content"][0]["text"], r[3]["result"]["content"][0]["text"][-600:]
assert "sk-" not in r[4]["result"]["content"][0]["text"], "list_profiles leaked a secret"
assert r[5]["error"]["code"] == -32602
' || fail "mcp bridge"
echo "mcp: ok"
