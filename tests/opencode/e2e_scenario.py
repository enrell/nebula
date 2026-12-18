# The fake model's script for tests/e2e_opencode.sh, read by fake_llm.py on every request.
#
# The user prompt of each `opencode run` names a script (E2E_*). The model answers with that script's tool calls, one
# step per request (as many steps as the conversation after the prompt already holds), then with a text that ends the
# run: "DONE <script>" followed by the tool results it saw, so the test can read what each step answered. Requests
# without tools (titles, summaries) get a plain text. A subagent runs in the background in opencode 2.5: its result
# reaches the parent as a <background-result> user message, which is not a new prompt.
#
# Values that change per run come from the environment fake_llm.py was started with: E2E_FX (the nebula-fx program),
# E2E_CASE (the case folder), E2E_PORT_FILE (where fake_llm.py wrote its port), LOGS (where the test leaves what a
# script needs: derived-setup.json) and XDG_DATA_HOME (opencode's data folder). A step may be a function of the tool
# results seen so far (their whole text), for an id a step before it returned.
import json
import os
import re


def port():
    try:
        with open(os.environ.get("E2E_PORT_FILE", "")) as f:
            return f.read().strip()
    except OSError:
        return "9"


def setup():
    try:
        with open(os.path.join(os.environ.get("LOGS", ""), "derived-setup.json")) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def begun(results):
    """The folder (relative to the case) and id of the artifact the first step began: {"dir": ..., "id": ...}."""
    text = results[0] if results else ""
    try:
        d = json.loads(text)
    except ValueError:
        m = re.search(r'"dir":\s*"([^"]+)"', text)
        d = {"dir": m.group(1) if m else "", "id": (re.search(r'"id":\s*"(D-\d+)"', text) or [None, "D-0000"])[1]}
    dir_ = d.get("dir", "")
    rel = (dir_ if not os.path.isabs(dir_) else os.path.relpath(dir_, os.environ.get("E2E_CASE", "."))) if dir_ else "derived/missing"
    return rel, d.get("id", "D-0000")


def scripts():
    fx = os.environ.get("E2E_FX", "nebula-fx")
    case = os.environ.get("E2E_CASE", ".")
    # the fake model's own server stands in for the target: its root is an address the case may request; a page no
    # record shows the client requesting is a lead, which nebula refuses (no scope rule allows leads in this case)
    root = "http://127.0.0.1:%s/" % port()
    page = root + "e2e-page.html"
    su = setup()
    data = os.environ.get("XDG_DATA_HOME", "/nonexistent")
    return {
        # what a session is offered: answered with the tool names, nothing called
        "E2E_TOOLS": [],
        # an examiner: a recorded step, its own shell, the blocks, a live step that waits for the examiner
        "E2E_WEB": [
            {"name": "nebula_timeline_add", "arguments": {"time": "2026-12-18T10:00:00Z", "description": "E2E timeline entry from opencode"}},
            {"name": "shell", "arguments": {"command": "mkdir -p work && env | grep '^NEBULA_' | sort > work/shell-env.txt; echo shell-ran", "description": "list the environment"}},
            {"name": "shell", "arguments": {"command": fx + " call case.info", "description": "call nebula-fx directly"}},
            {"name": "shell", "arguments": {"command": "curl -s http://127.0.0.1:9/", "description": "reach the target with curl"}},
            {"name": "webfetch", "arguments": {"url": "http://127.0.0.1:9/robots.txt"}},
            {"name": "nebula_web_acquire", "arguments": {"url": page, "description": "E2E live step"}},
        ],
        # an examiner whose shell looks outside the case (blocked), then works on the case's own files
        "E2E_OUTSIDE": [
            {"name": "shell", "arguments": {"command": "ls ~/.config", "description": "look at the home folder"}},
            {"name": "shell", "arguments": {"command": "find / -maxdepth 1 -name opt", "description": "look for tools"}},
            {"name": "shell", "arguments": {"command": "cat $HOME/AGENTS.md", "description": "read the examiner's notes"}},
            {"name": "shell", "arguments": {"command": "mkdir -p work && sha256sum case.json > work/sum.txt && echo summed", "description": "hash a case file"}},
        ],
        # live steps under --auto: the target's root runs; a lead is refused by nebula, and the agent is told why
        "E2E_ACTIVE": [
            {"name": "nebula_web_acquire", "arguments": {"url": root, "description": "E2E live step with --auto"}},
            {"name": "nebula_web_acquire", "arguments": {"url": page, "description": "E2E lead with --auto"}},
        ],
        # a session another opencode process worked on, going on in a new one
        "E2E_RESUMED": [
            {"name": "nebula_timeline_add", "arguments": {"time": "2026-12-18T12:00:00Z", "description": "E2E step of a resumed session"}},
        ],
        # the lead: edits of the record denied, notes allowed, a subagent that records a step
        "E2E_LEAD": [
            {"name": "write", "arguments": {"path": "evidence/planted.txt", "content": "planted"}},
            {"name": "write", "arguments": {"path": os.path.join(case, "evidence", "planted-abs.txt"), "content": "planted"}},
            {"name": "write", "arguments": {"path": "case.json", "content": "{}"}},
            {"name": "write", "arguments": {"path": "loose.md", "content": "outside notes/ and work/"}},
            {"name": "write", "arguments": {"path": "notes/lead.md", "content": "E2E lead notes\n"}},
            {"name": "subagent", "arguments": {"agent": "forensic/web", "description": "E2E subagent", "prompt": "E2E_CHILD record one step"}},
        ],
        "E2E_CHILD": [
            {"name": "nebula_timeline_add", "arguments": {"time": "2026-12-18T11:00:00Z", "description": "E2E timeline entry from a subagent"}},
        ],
        # an examiner's own derived artifact: begun, written with the edit tools, sealed; then neither it, another role's
        # open artifact nor an artifact's record can be written. Large results: the timeline (made large by the test)
        # and a long shell output stay in the case; opencode's own saved copies are not read.
        "E2E_DERIVED": [
            {"name": "nebula_derived_begin", "arguments": {"kind": "e2e", "inputs": [su.get("evidence", "E-0001")], "tool": "python3", "command": "python3 -I work/e2e.py"}},
            lambda r: {"name": "write", "arguments": {"path": begun(r)[0] + "/out.txt", "content": "E2E derived output\n"}},
            lambda r: {"name": "nebula_derived_seal", "arguments": {"id": begun(r)[1], "summary": "E2E output written with the edit tools"}},
            lambda r: {"name": "write", "arguments": {"path": begun(r)[0] + "/late.txt", "content": "after the seal"}},
            {"name": "write", "arguments": {"path": su.get("other", "derived/D-0000-x") + "/planted.txt", "content": "into another role's artifact"}},
            lambda r: {"name": "write", "arguments": {"path": begun(r)[0] + "/derived.json", "content": "{}"}},
            {"name": "nebula_timeline_list", "arguments": {}},
            {"name": "shell", "arguments": {"command": "seq 1 40000", "description": "a long output"}},
            {"name": "read", "arguments": {"path": os.path.join(data, "opencode", "tool-output", "tool_e2e_marker")}},
        ],
        # outside any case: nothing to do
        "E2E_PLAIN": [],
    }


def text_of(m):
    c = m.get("content")
    if isinstance(c, str):
        return c
    if isinstance(c, list):
        return " ".join(p.get("text", "") for p in c if isinstance(p, dict))
    return ""


def respond(body):
    if not body.get("tools"):
        return {"text": "E2E title"}
    msgs = body.get("messages", [])
    table = scripts()
    # the prompts of the run (a subagent's result comes back to its parent as a user message too: not a prompt)
    users = [
        i
        for i, m in enumerate(msgs)
        if m.get("role") == "user" and not text_of(m).lstrip().startswith("<background-result") and any(k in text_of(m) for k in table)
    ]
    if not users:
        return {"text": "DONE none []"}
    last = users[-1]
    prompt = text_of(msgs[last])
    key = next(k for k in sorted(table, key=len, reverse=True) if k in prompt)
    after = msgs[last + 1:]
    steps = sum(1 for m in after if m.get("role") == "assistant" and m.get("tool_calls"))
    script = table[key]
    if steps < len(script):
        step = script[steps]
        if callable(step):
            step = step([text_of(m) for m in after if m.get("role") == "tool"])
        return {"tool_calls": [step]}
    results = [text_of(m)[:600] for m in after if m.get("role") == "tool"]
    return {"text": "DONE %s %s" % (key, json.dumps(results))}
