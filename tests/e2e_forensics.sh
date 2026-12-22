#!/usr/bin/env bash
# The forensic layer end to end, without a window: the case life cycle, evidence integrity, scope enforcement before any
# active step, the review gate, the report, tamper detection and the MCP server, then the attacks on them that the
# command line can express (URLs that hide their host, credentials in parameters, edited state files and evidence
# records, an author reviewing their own finding, authorizations out of force). Everything goes through the nebula-fx
# binary, in a throw-away HOME, with no nebula window to talk to; no step reaches a host that resolves.
set -euo pipefail
FX=$(realpath "${1:-./build/nebula-fx}")
export HOME=$(mktemp -d)
export XDG_CONFIG_HOME=$HOME/.config NEBULA_SOCKET=$HOME/no-nebula.sock NEBULA_CASES_DIR=$HOME/cases
unset NEBULA_CASE NEBULA_ROLE NEBULA_PANE
# evidence is stored read-only: give write access back before removing the folder
trap 'chmod -R u+w "$HOME" 2>/dev/null; rm -rf "$HOME"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
fx() { "$FX" "$@"; }
# j EXPR: evaluates EXPR on the JSON read from stdin, bound to d
# (a failure prints a marker instead of nothing, so a comparison against "" cannot pass by accident)
j() { python3 -c '
import json, sys
try:
    d = json.load(sys.stdin); v = eval(sys.argv[1], {"d": d})
    print(json.dumps(v) if isinstance(v, (dict, list, bool)) else v)
except Exception as e:
    print("<j error: %r>" % e)' "$1"; }
has() { fx help "$1" >/dev/null 2>&1; }

CASE=$HOME/case
fx case.create title="E2E: a \"quoted\" title" dir="$CASE" authorized_by="QA lead" reference=TICKET-1 \
    purpose="Exercise the forensic layer" hosts=127.0.0.1,example.com,*.example.org packages=com.example.app > "$HOME/created.json" \
    || fail "case.create"
ID=$(j 'd["case"]' < "$HOME/created.json")
[[ $ID == CASE-* ]] || fail "case id: $ID"
if has team.launch; then [ -f "$CASE/AGENTS.md" ] && [ -f "$CASE/.mcp.json" ] || fail "the case kit was not installed"; fi
cd "$CASE"

# --- the case is found from the working directory; its authorization is current
[ "$(fx case.info | j 'd["summary"]["authorization_problem"]')" = "" ] || fail "authorization should be current"

# --- acquisition: copied, hashed at the source and on the copy, read-only, recorded
printf 'GET /api/v1/users/42 HTTP/1.1\nHost: example.com\n' > "$HOME/sample.txt"
fx evidence.add path="$HOME/sample.txt" description="A sample request" > "$HOME/e1.json" || fail "evidence.add"
E1=$(j 'd["id"]' < "$HOME/e1.json")
[ "$E1" = "E-0001" ] || fail "first evidence id: $E1"
[ "$(j 'd["sha256"]' < "$HOME/e1.json")" = "$(sha256sum "$HOME/sample.txt" | cut -d' ' -f1)" ] || fail "evidence sha256"
EFILE=$(fx evidence.get id="$E1" | j 'd["file"]')
# its permission bits, not -w: root (CI's container) can write anything
[ -f "$EFILE" ] && [ -z "$(find "$EFILE" -perm /222)" ] || fail "the stored copy should exist and be read-only: $EFILE"
[ "$(fx evidence.add path="$HOME/sample.txt" | j 'd.get("duplicate")')" = "true" ] || fail "a second copy of the same bytes should be reported as a duplicate"

# --- the review gate: drafts by one role, reviewed by the reviewer (notes that say what was checked)
NEBULA_ROLE=web fx finding.add title="Numeric user ids in the API" summary="/api/v1/users/{id} takes sequential ids" \
    evidence="$E1" severity=low > "$HOME/f1.json" || fail "finding.add"
F1=$(j 'd["id"]' < "$HOME/f1.json")
[ "$(j 'd["status"]' < "$HOME/f1.json")" = "draft" ] || fail "a new finding is a draft"
if NEBULA_ROLE=web fx finding.review id="$F1" verdict=verified notes="mine" 2>/dev/null; then fail "an author must not review their own finding"; fi
# the role spelled another way is the same author
for role in WEB " web "; do
    if NEBULA_ROLE="$role" fx finding.review id="$F1" verdict=verified notes="mine" 2>/dev/null; then fail "the author, as '$role', must not review"; fi
done
# a verification that names nothing it re-checked, or says next to nothing, is refused
out=$(NEBULA_ROLE=reviewer fx finding.review id="$F1" verdict=verified notes="Reproduced from E-0001" 2>&1) \
    && fail "a verification in 22 characters should be refused"
grep -q "at least 40 characters" <<<"$out" || fail "the refusal should say why: $out"
out=$(NEBULA_ROLE=reviewer fx finding.review id="$F1" verdict=verified notes="Looked at it all carefully and everything holds" 2>&1) \
    && fail "a verification that names no evidence should be refused"
# only the reviewer (or the examiner) reviews
out=$(NEBULA_ROLE=lead fx finding.review id="$F1" verdict=verified notes="Re-sent the request in E-0001 and got user 42 back" 2>&1) \
    && fail "the lead must not review"
grep -q "reviewed by the reviewer" <<<"$out" || fail "the refusal should say who reviews: $out"
NEBULA_ROLE=reviewer fx finding.review id="$F1" verdict=verified notes="Re-sent the request in E-0001 and got user 42 back" >/dev/null \
    || fail "finding.review"
[ "$(fx finding.list status=verified | j '[f["id"] for f in d["findings"]]')" = "[\"$F1\"]" ] \
    || fail "the finding should be verified"

# an agent without a role is its pane, and a role taken later in the same pane is still the author
NEBULA_PANE=3 fx finding.add title="No rate limit on login" summary="Twenty attempts, no 429" evidence="$E1" > "$HOME/f2.json" \
    || fail "finding.add from a pane"
F2=$(j 'd["id"]' < "$HOME/f2.json")
[ "$(j 'd["author"]' < "$HOME/f2.json")" = "agent:pane-3" ] || fail "an agent without a role is named by its pane: $(cat "$HOME/f2.json")"
out=$(NEBULA_ROLE=reviewer NEBULA_PANE=3 fx finding.review id="$F2" verdict=verified notes="Replayed the login in E-0001 twenty times, no 429" 2>&1) \
    && fail "a review from the author's pane must be refused"
grep -q "pane 3" <<<"$out" || fail "the refusal should name the pane: $out"
NEBULA_ROLE=reviewer NEBULA_PANE=4 fx finding.review id="$F2" verdict=needs-work notes="Show the requests, one per attempt" >/dev/null \
    || fail "a review from another pane"
# the harness's sessions: the session that wrote a finding, and one it started, never review it
NEBULA_ROLE=web NEBULA_HARNESS=opencode NEBULA_SESSION=ses_author fx finding.add title="Verbose errors" summary="Stack traces in 500s" \
    evidence="$E1" > "$HOME/f4.json" || fail "finding.add from a session"
F4=$(j 'd["id"]' < "$HOME/f4.json")
out=$(NEBULA_ROLE=reviewer NEBULA_HARNESS=opencode NEBULA_SESSION=ses_sub NEBULA_PARENT_SESSION=ses_author \
    fx finding.review id="$F4" verdict=verified notes="Re-read E-0001 and the stack trace is right there" 2>&1) \
    && fail "a session started by the author's must not review"
grep -q "session started by" <<<"$out" || fail "the refusal should name the session: $out"
# what the harness said is in the custody entry
[ "$(fx case.custody last=1 | j 'd["entries"][0]["details"]["via"]["parent_session"]')" = "ses_author" ] || fail "the entry should record the harness's sessions"
[ "$(fx case.custody last=1 | j 'd["entries"][0]["details"]["outcome"]')" = "refused" ] || fail "the refused review is recorded"

# --- the board and the timeline
fx task.add title="Map the API" role=web >/dev/null || fail "task.add"
fx timeline.add time=2026-01-01T10:00:00Z description="First request seen" source="$E1" kind=request >/dev/null || fail "timeline.add"

# --- scope is enforced before anything leaves the machine
if has web.acquire; then
    out=$(fx web.acquire url=http://out-of-scope.invalid/ 2>&1) && fail "web.acquire outside the scope should be refused"
    grep -qi scope <<<"$out" || fail "the refusal should say why: $out"
    # a refusal sends the agent to the lead; it never spells out how to widen the scope
    if grep -q "add_hosts" <<<"$out"; then fail "a refusal must not tell the agent how to widen the scope: $out"; fi
    # an active step is on record before it runs: its start, then its outcome naming it
    fx case.custody last=2 > "$HOME/started.json"
    [ "$(j '[e["details"]["outcome"] for e in d["entries"]]' < "$HOME/started.json")" = '["started", "refused"]' ] \
        || fail "an active step records its start and its outcome: $(cat "$HOME/started.json")"
    [ "$(j 'd["entries"][1]["details"]["started_seq"] == d["entries"][0]["seq"]' < "$HOME/started.json")" = "true" ] || fail "the outcome names its start"
fi
if has android.packages; then
    if fx android.packages serial=R58M12345 2>/dev/null; then fail "a device outside the scope should be refused"; fi
    # a lab emulator is emulator-<port>, not any serial that starts with "emulator-"
    if fx android.packages serial=emulator-lab.example:5555 2>/dev/null; then fail "a network device named emulator-* should be refused"; fi
fi
# URLs that name an in-scope host but lead elsewhere, against a case whose only host cannot resolve
fx case.create title="Bypass" dir="$HOME/bypass" authorized_by="QA lead" reference=TICKET-2 hosts=inscope.invalid >/dev/null \
    || fail "case.create (bypass)"
if has web.acquire; then
    for url in 'http://inscope.invalid:pw@evil.invalid/' 'http://inscope.invalid@evil.invalid/' 'http://evil.invalid#@inscope.invalid/' \
               'http://evil.invalid?@inscope.invalid/' 'http://evil.invalid\@inscope.invalid/' 'http://inscope.invalid.evil.invalid/' \
               'http://evil.invalid/.inscope.invalid' 'http://evil.invalid%40inscope.invalid/' 'http://evil.invalid%2523@inscope.invalid/'; do
        out=$(fx web.acquire case="$HOME/bypass" url="$url" 2>&1) && fail "web.acquire $url should be refused"
        grep -qiE "scope|credentials|takes an http" <<<"$out" || fail "$url: the refusal should say why: $out"
    done
    [ "$(fx case.custody case="$HOME/bypass" action=tool.run | j 'd["matching"]')" = "0" ] || fail "no tool should have run for a bypass URL"
fi
[ "$(fx case.custody action=tool.run | j 'd["matching"]')" = "0" ] || fail "no tool should have run for refused steps"

# --- credentials given to a call never reach the custody log, refused or not, at any depth
JWT=eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJlMmUtc2VjcmV0In0.ZTJlLXNpZ25hdHVyZS1mYWtl
if has web.acquire; then
    fx web.acquire url=http://out-of-scope.invalid/ headers="Authorization: Bearer $JWT,Cookie: session=e2eSESSIONsecret42" >/dev/null 2>&1 \
        && fail "web.acquire outside the scope should be refused"
fi
fx case.verify hash=false api_key=AIzaSyE2EFAKEFAKEFAKEFAKEFAKEFAKEFAKE12 password=e2ePASSWORDsecret \
    token=ghp_e2eFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE1 'extra={"headers":{"X-Api-Key":"e2eNESTEDsecret77"}}' \
    url='https://user:e2eURLsecret@example.com/?access_token=e2eQUERYsecret' >/dev/null || fail "case.verify with credentials"
for secret in eyJzdWIiOiJlMmUtc2VjcmV0In0 e2eSESSIONsecret42 AIzaSyE2EFAKE e2ePASSWORDsecret ghp_e2eFAKE e2eNESTEDsecret77 \
              e2eURLsecret e2eQUERYsecret; do
    if grep -q "$secret" "$CASE/custody.log"; then fail "custody.log holds a credential: $secret"; fi
done

# --- where a credential appears in clear: by place and fingerprint, never the value (lab run 3)
mkdir -p notes
printf 'the test account password is e2ePASSWORDsecret\n' > notes/creds.md
fx case.secrets > "$HOME/secrets.json" || fail "case.secrets"
[ "$(j 'd["clean"]' < "$HOME/secrets.json")" = "true" ] || fail "nothing was found in evidence: case.secrets is clean: $(cat "$HOME/secrets.json")"
fx case.secrets all=true > "$HOME/secrets-all.json" || fail "case.secrets all=true"
[ "$(j '[p["file"] + ":" + str(p["line"]) for p in d["places"] if p["file"].startswith("notes/")]' < "$HOME/secrets-all.json")" = '["notes/creds.md:1"]' ] \
    || fail "a value a caller gave, in a note: $(cat "$HOME/secrets-all.json")"
if grep -q e2ePASSWORDsecret "$HOME/secrets-all.json"; then fail "case.secrets shows the value"; fi
rm notes/creds.md

# --- leads: a request goes only to an address the case has observed, unless a scope rule allows leads (lab run 3)
if has web.acquire; then
    out=$(fx web.acquire url=http://127.0.0.1:9/admin/ 2>&1) && fail "a lead should be refused"
    grep -q "is a lead" <<<"$out" && grep -q "Leads may be requested" <<<"$out" || fail "the refusal should say why: $out"
    [ "$(fx case.custody last=1 | j 'd["entries"][0]["action"] + " " + d["entries"][0]["details"]["outcome"]')" = "web.acquire refused" ] \
        || fail "the refused lead is recorded"
    # the host's root is no lead (nothing listens on port 9: the step fails, it is not refused)
    out=$(fx web.acquire url=http://127.0.0.1:9/ 2>&1) && fail "nothing listens on port 9"
    if grep -q "is a lead" <<<"$out"; then fail "a host's root is not a lead: $out"; fi
    # the rule is part of the authorization: not the lead's alone
    out=$(NEBULA_ROLE=lead fx case.scope add_rules="Leads may be requested: /admin/ from robots.txt" 2>&1) && fail "the lead adds the leads rule only with approval"
    grep -q "part of the authorization" <<<"$out" || fail "the refusal should say why: $out"
    fx case.scope add_rules="Leads may be requested: /admin/ from robots.txt, GET only" >/dev/null || fail "the examiner adds the leads rule"
    out=$(fx web.acquire url=http://127.0.0.1:9/admin/ 2>&1) && fail "nothing listens on port 9"
    if grep -q "is a lead" <<<"$out"; then fail "a lead the rule allows should go out: $out"; fi
    out=$(fx web.acquire url=http://out-of-scope.invalid/admin/ 2>&1) && fail "out of scope, whatever the rules say"
    grep -qi "scope" <<<"$out" || fail "the refusal should say why: $out"
    fx case.scope rules="no load testing" >/dev/null || fail "case.scope rules"
fi

# --- an authorization cannot end before it starts: an expires before granted is refused when it is set
out=$(fx case.scope expires=2000-01-01 2>&1) && fail "an expires before granted (today) should be refused"
grep -q "before authorization.granted" <<<"$out" || fail "the refusal should say why: $out"
[ "$(fx case.info | j 'd["scope"]["authorization"]["expires"]')" = "" ] || fail "a refused case.scope must change nothing"
# --- active steps stop when the authorization expires
fx case.scope granted=1999-01-01 expires=2000-01-01 >/dev/null || fail "case.scope granted expires"
if has web.acquire; then
    out=$(fx web.acquire url=http://127.0.0.1:9/ 2>&1) && fail "an expired authorization should refuse active steps"
    grep -qi expire <<<"$out" || fail "the refusal should name the expired authorization: $out"
    [ "$(fx case.custody last=1 | j 'd["entries"][0]["details"]["outcome"]')" = "refused" ] || fail "a refused active step is recorded"
fi
fx case.scope granted="$(date +%F)" expires="" >/dev/null || fail "case.scope restore the authorization"
[ "$(fx case.info | j 'd["summary"]["authorization_problem"]')" = "" ] || fail "the restored authorization should be current"
# ... and before it is granted
fx case.scope granted="$(python3 -c 'import datetime; print(datetime.date.today() + datetime.timedelta(days=30))')" >/dev/null \
    || fail "case.scope granted"
if has web.acquire; then
    out=$(fx web.acquire url=http://127.0.0.1:9/ 2>&1) && fail "an authorization not in force yet should refuse active steps"
    grep -qi "starts on" <<<"$out" || fail "the refusal should name the start of the authorization: $out"
    [ "$(fx case.custody last=1 | j 'd["entries"][0]["action"] + " " + d["entries"][0]["details"]["outcome"]')" = "web.acquire refused" ] \
        || fail "a refused active step is recorded"
fi
fx case.scope granted=2000-01-01 >/dev/null
# ... and on a closed case, which takes no more steps at all but its reopening (the lead's, with a reason)
out=$(NEBULA_ROLE=web fx case.update status=closed 2>&1) && fail "closing the case is the lead's"
fx case.update status=closed >/dev/null
# its custody log ends at the closing entry: what happens after it goes to the post-closure journal
CLOSED_HEAD=$(fx case.custody last=1 | j 'd["head"]["hash"]')
if has web.acquire; then
    out=$(fx web.acquire url=http://127.0.0.1:9/ 2>&1) && fail "a closed case should refuse active steps"
    grep -qi closed <<<"$out" || fail "the refusal should say the case is closed: $out"
fi
out=$(fx task.add title="After the close" 2>&1) && fail "a closed case should refuse task.add"
grep -q "the case is closed" <<<"$out" || fail "the refusal should say the case is closed: $out"
fx case.verify hash=false >/dev/null || fail "a closed case still verifies"
[ "$(fx case.custody last=1 | j 'd["head"]["hash"]')" = "$CLOSED_HEAD" ] || fail "nothing is appended to a closed case's custody log"
[ "$(fx case.custody after_close=true | j '[e["action"] + " " + e["details"]["outcome"] for e in d["entries"]][-2:]')" = '["task.add refused", "case.verify ok"]' ] \
    || fail "the refusal and the check are in the post-closure journal: $(fx case.custody after_close=true)"
[ "$(fx case.info | j 'd["summary"]["closed"]["custody_ends_at"]["hash"]')" = "$CLOSED_HEAD" ] || fail "case.info shows where the closed record ends"
[ "$(fx case.info | j 'd["summary"]["closed"]["after_close_last"]["action"]')" = "case.verify" ] || fail "case.info shows the journal"
fx case.verify hash=false | j 'd["after_close"][0]["ok"]' | grep -qx true || fail "case.verify checks the journal"
out=$(fx case.update status=open 2>&1) && fail "a closed case is reopened with a reason"
fx case.update status=open reason="the retest was approved" >/dev/null || fail "case.update reopen"
# reopening seals the journal into the custody log
[ "$(fx case.custody action=case.updated last=1 fields=details.after_close | j 'd["entries"][0]["details"]["after_close"]["entries"] >= 2')" = "true" ] \
    || fail "the reopening entry records the journal: $(fx case.custody action=case.updated last=1)"
fx case.verify hash=false | j 'd["after_close"][0]["file"]' | grep -q "after-close-" || fail "the sealed journal is kept and checked"
[ "$(fx case.info | j 'd["summary"]["authorization_problem"]')" = "" ] || fail "authorization should be current again"

# --- the scope is the lead's: an agent asks, it never widens it itself; a rule keeps its commas
out=$(NEBULA_ROLE=web fx case.scope add_hosts=evil.invalid 2>&1) && fail "an agent must not change the scope"
grep -q "ask the lead" <<<"$out" || fail "the refusal should send the agent to the lead: $out"
out=$(NEBULA_ROLE=lead fx case.scope reference=TICKET-9 2>&1) && fail "the lead changes the authorization only with the examiner's approval"
NEBULA_ROLE=lead NEBULA_APPROVAL=once fx case.scope reference=TICKET-1 >/dev/null || fail "the lead, with approval"
[ "$(fx case.custody last=1 | j 'd["entries"][0]["details"]["approval"]')" = "once" ] || fail "the approval is recorded"
fx case.scope add_rules="Testing only Monday to Friday, 09:00-18:00 BRT, never against production" >/dev/null || fail "case.scope add_rules"
[ "$(fx case.info | j '"Testing only Monday to Friday, 09:00-18:00 BRT, never against production" in d["scope"]["rules"]')" = "true" ] \
    || fail "a rule with commas is one rule: $(fx case.info | j 'd["scope"]["rules"]')"
out=$(fx case.scope add_hosts=0.0.0.0/0 2>&1) && fail "a host pattern that covers everything needs broad=true"
grep -q "broad" <<<"$out" || fail "the refusal should say why: $out"

# --- the machine form a harness uses: the method list, and one call with JSON in and out
fx methods > "$HOME/methods.json" || fail "methods"
[ "$(j '[m["tool"] for m in d if m["name"] == "case.adopt_state"]' < "$HOME/methods.json")" = '["case_adopt_state"]' ] || fail "methods lists case.adopt_state"
[ "$(j '{m["name"]: m["kind"] for m in d}["case.verify"]' < "$HOME/methods.json")" = "write" ] || fail "methods gives each method's kind"
[ "$(echo '{"title": "From JSON, with a comma"}' | fx call task.add | j 'd["ok"] and d["result"]["title"]')" = "From JSON, with a comma" ] \
    || fail "call task.add"
rc=0; out=$(echo '{"add_hosts": ["evil.invalid"]}' | NEBULA_ROLE=web fx call case.scope) || rc=$?
[ $rc = 3 ] && [ "$(j 'd["refused"]' <<<"$out")" = "true" ] || fail "a refused call exits 3 and says so: $rc $out"
rc=0; out=$(echo 'not json' | fx call task.add) || rc=$?
[ $rc = 2 ] || fail "parameters that are not one JSON object are bad usage: $rc $out"
[ "$(printf '' | fx call case.info | j 'd["result"]["info"]["id"]')" = "$ID" ] || fail "an empty stdin is no parameters"

# --- Android package names are case-sensitive: kept as given, compared exactly, checked for their syntax
fx case.scope add_packages=" com.Example.App " >/dev/null || fail "case.scope add_packages"
[ "$(fx case.info | j '[p for p in d["scope"]["targets"]["packages"]]')" = '["com.example.app", "com.Example.App"]' ] \
    || fail "packages should be kept as given: $(fx case.info | j 'd["scope"]["targets"]')"
out=$(fx case.scope add_packages=com.example-app 2>&1) && fail "a package name with a dash should be refused"
grep -q "not an Android package name" <<<"$out" || fail "the refusal should say why: $out"
fx case.scope remove_packages=com.Example.App >/dev/null || fail "case.scope remove_packages"

# --- the store's own custody entries mask credentials; the state files keep what was written
NEBULA_ROLE=web fx finding.add title="Session cookie: sid=e2eFINDINGcookie99 reused" summary="AKIAE2EFAKEFAKEFAKE1 in $JWT" \
    evidence="$E1" severity=info > "$HOME/f3.json" || fail "finding.add with credentials"
fx task.add title="Replay with $JWT" role=web >/dev/null || fail "task.add with credentials"
fx timeline.add time=2026-01-01T11:00:00Z description="Login sent Cookie: sid=e2eTIMELINEcookie7" source="$E1" >/dev/null \
    || fail "timeline.add with credentials"
for secret in e2eFINDINGcookie99 AKIAE2EFAKEFAKEFAKE1 eyJzdWIiOiJlMmUtc2VjcmV0In0 e2eTIMELINEcookie7; do
    if grep -q "$secret" "$CASE/custody.log"; then fail "custody.log holds a credential: $secret"; fi
done
grep -q e2eFINDINGcookie99 "$CASE/findings.json" || fail "findings.json should keep what was written"

# --- links in a derived artifact are recorded as links and never followed: nothing outside the case is hashed
mkdir -p "$HOME/.ssh" "$HOME/outside"
printf 'not a key: an e2e fixture\n' > "$HOME/.ssh/id_rsa"
fx derived.begin kind=unpack inputs="$E1" > "$HOME/d-links.json" || fail "derived.begin"
DL=$(j 'd["id"]' < "$HOME/d-links.json")
DDIR=$(j 'd["dir"]' < "$HOME/d-links.json")
case "$DDIR" in /*) ;; *) DDIR=$CASE/$DDIR ;; esac   # absolute, or relative to the case
printf 'inside\n' > "$DDIR/real.txt"
if ln -s "$HOME/.ssh/id_rsa" "$DDIR/id_rsa" 2>/dev/null && [ -L "$DDIR/id_rsa" ]; then
    ln -s "$HOME/outside" "$DDIR/outside"
    fx derived.seal id="$DL" > "$HOME/d-sealed.json" || fail "derived.seal with links"
    [ "$(j 'd["links"]' < "$HOME/d-sealed.json")" = "2" ] || fail "the seal should count the links: $(cat "$HOME/d-sealed.json")"
    grep -q "^# link \"id_rsa\" -> \"$HOME/.ssh/id_rsa\"$" "$DDIR/MANIFEST.sha256" || fail "the manifest should record the link: $(cat "$DDIR/MANIFEST.sha256")"
    if grep -q "$(sha256sum "$HOME/.ssh/id_rsa" | cut -d' ' -f1)" "$DDIR/MANIFEST.sha256"; then fail "a file outside the case was hashed"; fi
    # sha256sum checks the regular files and skips the link lines
    (cd "$DDIR" && sha256sum --check --strict --quiet MANIFEST.sha256) || fail "sha256sum should check the manifest"
    [ "$(fx case.verify | j 'd["ok"]')" = "true" ] || fail "an artifact with links should verify"
    ln -sfn "$HOME/outside" "$DDIR/id_rsa"
    [ "$(fx case.verify | j '[x["id"] for x in d["derived"] if not x["ok"]]')" = "[\"$DL\"]" ] || fail "a retargeted link must be reported"
    ln -sfn "$HOME/.ssh/id_rsa" "$DDIR/id_rsa"
    [ "$(fx case.verify | j 'd["ok"]')" = "true" ] || fail "the restored link should verify"
    out=$(fx evidence.add path="$DDIR/id_rsa" 2>&1) && fail "a link out of the case must not be acquired"
    grep -q "link leads it outside" <<<"$out" || fail "the refusal should say why: $out"
    [ "$(fx case.custody last=1 | j 'd["entries"][0]["details"]["outcome"]')" = "refused" ] || fail "the refusal is recorded as refused"
else
    fx derived.seal id="$DL" >/dev/null || fail "derived.seal"
fi

# --- values keep the type the method declares: a reference of digits stays text
for ref in 4711 0123; do
    fx case.scope reference=$ref >/dev/null || fail "case.scope reference=$ref"
    [ "$(fx case.info | j 'repr(d["scope"]["authorization"]["reference"])')" = "'$ref'" ] || fail "reference=$ref should stay text"
done
fx case.scope reference=TICKET-1 >/dev/null
out=$(fx case.custody last=abc 2>&1) && fail "a number parameter should refuse text"
grep -q "is a number" <<<"$out" || fail "the refusal should name the type: $out"

# --- integrity: everything verifies now
fx case.verify > "$HOME/verify.json" || fail "case.verify"
[ "$(j 'd["ok"]' < "$HOME/verify.json")" = "true" ] || fail "case.verify should pass: $(cat "$HOME/verify.json")"

# --- the dashboard and the report are valid views of the case
fx case.dashboard open=false >/dev/null || fail "case.dashboard"
[ -s "$CASE/.nebula/dashboard.neb" ] || fail "dashboard file"
# without a window it is still written, and the answer says it was not shown
fx case.dashboard > "$HOME/dash.json" || fail "case.dashboard without a window"
grep -q "not shown" <<<"$(j 'd["note"]' < "$HOME/dash.json")" || fail "case.dashboard should say it was not shown: $(cat "$HOME/dash.json")"
if has report.build; then
    fx report.build > "$HOME/report.json" || fail "report.build"
    REPORT=$(j 'd["path"]' < "$HOME/report.json")
    [ -s "$REPORT" ] || fail "report file"
    [ "$(j 'd["checker"]["errors"]' < "$HOME/report.json")" = "0" ] || fail "the report has view errors"
    grep -q "Numeric user ids" "$REPORT" || fail "the verified finding is missing from the report"
fi

# --- MCP: the same methods as tools, with the case taken from the environment
cd "$HOME"
printf '%s\n' \
    '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"e2e","version":"1"}}}' \
    '{"jsonrpc":"2.0","method":"notifications/initialized"}' \
    '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' \
    '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"case_info","arguments":{}}}' \
    | NEBULA_CASE=$CASE timeout 20 "$FX" mcp > "$HOME/mcp.out" || fail "mcp server"
python3 - "$HOME/mcp.out" "$ID" <<'EOF' || fail "mcp answers"
import json, sys
replies = {m["id"]: m for m in map(json.loads, open(sys.argv[1])) if "id" in m}
assert "forensic" in replies[1]["result"]["instructions"], "instructions"
names = {t["name"] for t in replies[2]["result"]["tools"]}
for n in ("case_create", "evidence_add", "finding_review", "case_verify", "case_dashboard", "case_secrets"):
    assert n in names, n
assert not replies[3]["result"].get("isError"), replies[3]
assert sys.argv[2] in replies[3]["result"]["content"][0]["text"], "case_info should describe the case from NEBULA_CASE"
EOF
# an empty case= is no case given: NEBULA_CASE still holds
[ "$(NEBULA_CASE=$CASE fx case.info case= | j 'd["dir"]')" = "$CASE" ] || fail "an empty case= should keep NEBULA_CASE"

# --- tampering is detected: an edited scope, an evidence copy changed with its record, a changed copy, then an edited
# custody entry
cd "$CASE"
[ "$(fx case.verify | j 'd["ok"]')" = "true" ] || fail "the case should verify before it is tampered with"
cp scope.json "$HOME/scope.bak"
python3 - scope.json <<'EOF'
import json, sys
s = json.load(open(sys.argv[1]))
s["targets"]["hosts"].append("evil.invalid")
json.dump(s, open(sys.argv[1], "w"), indent=4)
EOF
rc=0; fx case.verify > "$HOME/v-scope.json" || rc=$?
[ $rc = 4 ] || fail "case.verify exits 4 when the case does not verify (got $rc)"
[ "$(j 'd["ok"]' < "$HOME/v-scope.json")" = "false" ] || fail "an edited scope.json must fail verification"
[ "$(fx case.custody last=1 | j 'any("scope.json" in p for p in d["entries"][0]["details"]["problems"])')" = "true" ] \
    || fail "the check's entry lists what it found: $(fx case.custody last=1)"
out=$(fx case.scope add_hosts=img.example.com 2>&1) && fail "nothing is written over a state file changed outside nebula"
grep -q "changed outside nebula" <<<"$out" || fail "the refusal should say why: $out"
[ "$(j '[s["file"] for s in d["state"] if not s["ok"]]' < "$HOME/v-scope.json")" = '["scope.json"]' ] \
    || fail "verification should name scope.json: $(cat "$HOME/v-scope.json")"
if has web.acquire; then
    out=$(fx web.acquire url=http://evil.invalid/ 2>&1) && fail "an edited scope.json must not authorize anything"
    grep -q "scope.json" <<<"$out" || fail "the refusal should name scope.json: $out"
fi
# the lead takes it back: the recorded scope is put back and the edited one kept aside
NEBULA_ROLE=lead fx case.adopt_state file=scope.json reason="an edit by hand, not taken in" > "$HOME/adopted.json" || fail "case.adopt_state"
[ "$(j 'd["restored"]' < "$HOME/adopted.json")" = "true" ] || fail "scope.json is put back as recorded: $(cat "$HOME/adopted.json")"
grep -q evil.invalid "$CASE/$(j 'd["kept"]' < "$HOME/adopted.json")" || fail "the edited scope.json is kept"
if grep -q evil.invalid scope.json; then fail "the edit must not stay in scope.json"; fi
[ "$(fx case.verify hash=false | j 'd["ok"]')" = "true" ] || fail "the restored scope.json should verify"
REC=$(dirname "$EFILE")/.evidence.json
cp "$REC" "$HOME/record.bak"
cp "$EFILE" "$HOME/copy.bak"
chmod u+w "$REC" "$EFILE"
printf 'tampered' >> "$EFILE"
python3 - "$REC" "$EFILE" <<'EOF'
import hashlib, json, sys
r = json.load(open(sys.argv[1]))
data = open(sys.argv[2], "rb").read()
r["sha256"] = hashlib.sha256(data).hexdigest()
r["size"] = len(data)
json.dump(r, open(sys.argv[1], "w"), indent=4)
EOF
fx case.verify > "$HOME/v-record.json" && fail "case.verify should exit non-zero"
[ "$(j 'd["ok"]' < "$HOME/v-record.json")" = "false" ] || fail "an evidence copy changed with its record must fail verification"
[ "$(j '[e["id"] for e in d["evidence"] if not e["ok"]]' < "$HOME/v-record.json")" = "[\"$E1\"]" ] \
    || fail "verification should name $E1: $(cat "$HOME/v-record.json")"
cp "$HOME/record.bak" "$REC"
cp "$HOME/copy.bak" "$EFILE"
[ "$(fx case.verify | j 'd["ok"]')" = "true" ] || fail "the restored evidence should verify"
chmod u+w "$EFILE" && printf 'tampered' >> "$EFILE"
[ "$(fx case.verify | j 'd["ok"]')" = "false" ] || fail "a changed evidence copy must fail verification"
python3 - "$CASE/custody.log" <<'EOF'
import sys
lines = open(sys.argv[1]).read().splitlines()
lines[1] = lines[1].replace('"examiner"', '"intruder"', 1)
open(sys.argv[1], "w").write("\n".join(lines) + "\n")
EOF
[ "$(fx case.verify | j 'd["chain"]["ok"]')" = "false" ] || fail "an edited custody entry must break the chain"

# --- a link where a state file belongs is never written through, dangling or not
LC=$HOME/linkcase
fx case.create title="Links" dir="$LC" authorized_by="QA lead" reference=TICKET-3 open=false >/dev/null || fail "case.create (links)"
fx evidence.add case="$LC" path="$HOME/sample.txt" >/dev/null || fail "evidence.add (links)"
mkdir -p "$HOME/outside"
printf '{"orig": true}\n' > "$HOME/outside/victim.json"
ln -sf "$HOME/outside/victim.json" "$LC/tasks.json"
out=$(fx task.add case="$LC" title="through the link" 2>&1) && fail "a write through a state file that is a link must be refused"
grep -q "link" <<<"$out" || fail "the refusal should name the link: $out"
[ "$(cat "$HOME/outside/victim.json")" = '{"orig": true}' ] || fail "the link target was written: $(cat "$HOME/outside/victim.json")"
rm -f "$LC/findings.json"
ln -s "$HOME/outside/created-by-nebula.sh" "$LC/findings.json"
out=$(fx finding.add case="$LC" title='$(touch PWNED)' summary=x evidence=E-0001 2>&1) && fail "a write through a dangling link must be refused"
grep -q "link" <<<"$out" || fail "the refusal should name the link: $out"
[ ! -e "$HOME/outside/created-by-nebula.sh" ] || fail "a file was created through a dangling link"
[ "$(fx case.verify case="$LC" hash=false | j 'd["ok"]')" = "false" ] || fail "the links are reported"

# --- case.verify and a step recorded at the same time, in two processes: the check never sees a state file newer than
# the custody entry that vouches for it (a false failure the record would keep for good)
RC=$HOME/race-case
fx case.create title="Race" dir="$RC" authorized_by="QA lead" reference=TICKET-2 hosts=example.com open=false >/dev/null || fail "case.create (race)"
fx task.add case="$RC" title="Busy task" role=web >/dev/null || fail "task.add (race)"
(for i in $(seq 1 40); do fx task.update case="$RC" id=T-001 notes="pass $i" >/dev/null || echo "task.update $i failed"; done) > "$HOME/race-updates.txt" 2>&1 &
UPDATES=$!
# a failed check exits non-zero: its answer is kept all the same
(for i in $(seq 1 40); do (fx case.verify case="$RC" hash=false || true) | j 'd["ok"] or d["problems"]'; done) > "$HOME/race-verify.txt" 2>&1 &
VERIFIES=$!
wait "$UPDATES" || fail "the task.update loop failed"
wait "$VERIFIES" || fail "the case.verify loop failed"
[ ! -s "$HOME/race-updates.txt" ] || fail "task.update during the checks: $(head -3 "$HOME/race-updates.txt")"
[ "$(sort -u "$HOME/race-verify.txt")" = "true" ] || fail "case.verify failed while a step was recorded: $(grep -v '^true$' "$HOME/race-verify.txt" | head -3)"
[ "$(fx case.custody case="$RC" action=case.verify fields=details.result | j 'sum(1 for e in d["entries"] if not e["details"]["result"]["ok"])')" = "0" ] \
    || fail "a failed check is on the record"
[ "$(fx case.custody case="$RC" action=task.update | j 'd["matching"]')" = "40" ] || fail "every task.update is recorded"

echo "e2e forensics: ok"
