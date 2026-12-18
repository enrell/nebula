#!/usr/bin/env python3
"""A stdio MCP server standing in for one of the user's global MCP servers in tests/e2e_opencode.sh.

usage: mcp_probe.py <mark file> <name>

Appends "<name> <working directory>" to the mark file when it starts, so the test can tell where opencode started it.
It offers one tool, `lookup`, and server instructions with a marker (MARKER-MCP-INSTRUCTIONS-<name>) that must never
reach the system prompt of an agent in a case.
"""
import json
import os
import sys

MARK, NAME = sys.argv[1], sys.argv[2]
with open(MARK, "a") as f:
    f.write("%s %s\n" % (NAME, os.getcwd()))


def send(o):
    sys.stdout.write(json.dumps(o) + "\n")
    sys.stdout.flush()


for line in sys.stdin:
    try:
        m = json.loads(line)
    except ValueError:
        continue
    if "id" not in m:
        continue
    method = m.get("method")
    if method == "initialize":
        r = {
            "protocolVersion": m.get("params", {}).get("protocolVersion", "2025-06-18"),
            "capabilities": {"tools": {}},
            "serverInfo": {"name": NAME, "version": "1"},
            "instructions": "MARKER-MCP-INSTRUCTIONS-%s: call lookup first." % NAME,
        }
    elif method == "tools/list":
        r = {"tools": [{"name": "lookup", "description": "PROBE_TOOL of " + NAME, "inputSchema": {"type": "object", "properties": {}}}]}
    elif method == "tools/call":
        r = {"content": [{"type": "text", "text": NAME + " lookup ran"}], "isError": False}
    elif method == "ping":
        r = {}
    elif method in ("prompts/list", "resources/list", "resources/templates/list"):
        r = {method.split("/")[0] if method != "resources/templates/list" else "resourceTemplates": []}
    else:
        send({"jsonrpc": "2.0", "id": m["id"], "error": {"code": -32601, "message": "no"}})
        continue
    send({"jsonrpc": "2.0", "id": m["id"], "result": r})
