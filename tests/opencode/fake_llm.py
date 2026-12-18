#!/usr/bin/env python3
"""A fake OpenAI-compatible model for the opencode tests: 127.0.0.1 only, no network.

usage: fake_llm.py <scenario.py> <requests.jsonl> <port file>

Every request is appended to requests.jsonl (headers without credentials, and the body). The answer comes from the
scenario file, read again on every request, whose respond(body) returns {"text": "..."} or
{"tool_calls": [{"name": ..., "arguments": {...}}]}. The port it listens on is written to the port file once it is
ready, so the caller can wait for that file.
"""
import itertools
import json
import os
import sys
import time
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SCENARIO, LOG, PORT_FILE = sys.argv[1], sys.argv[2], sys.argv[3]
counter = itertools.count(1)


def decide(body):
    ns = {"__file__": SCENARIO}
    try:
        with open(SCENARIO) as f:
            exec(compile(f.read(), SCENARIO, "exec"), ns)
        return ns["respond"](body)
    except Exception:
        return {"text": "scenario error: " + traceback.format_exc()}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _log(self, entry):
        with open(LOG, "a") as f:
            f.write(json.dumps(entry) + "\n")

    def _send(self, code, obj):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path.rstrip("/").endswith("/models"):
            return self._send(200, {"object": "list", "data": [{"id": "fake-1", "object": "model", "owned_by": "fake"}]})
        self._send(404, {"error": {"message": "not found"}})

    def do_POST(self):
        n = next(counter)
        length = int(self.headers.get("content-length") or 0)
        raw = self.rfile.read(length) if length else b""
        try:
            body = json.loads(raw or b"{}")
        except ValueError:
            body = {"_raw": raw.decode("utf-8", "replace")}
        headers = {k.lower(): v for k, v in self.headers.items() if k.lower() not in ("authorization", "api-key", "x-api-key")}
        self._log({"n": n, "t": time.time(), "path": self.path, "headers": headers, "body": body})
        if not self.path.rstrip("/").endswith("/chat/completions"):
            return self._send(404, {"error": {"message": "unsupported path " + self.path}})
        answer = decide(body)
        self._log({"n": n, "response": answer})
        calls = answer.get("tool_calls") or []
        text = answer.get("text", "")
        cid = "chatcmpl-%d" % n
        model = body.get("model", "fake-1")
        usage = {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}
        if not body.get("stream"):
            msg = {"role": "assistant", "content": text if not calls else (text or None)}
            if calls:
                msg["tool_calls"] = [{"id": "call_%d_%d" % (n, i), "type": "function",
                                      "function": {"name": c["name"], "arguments": json.dumps(c["arguments"])}} for i, c in enumerate(calls)]
            return self._send(200, {"id": cid, "object": "chat.completion", "created": int(time.time()), "model": model,
                                    "choices": [{"index": 0, "message": msg, "finish_reason": "tool_calls" if calls else "stop"}],
                                    "usage": usage})
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.send_header("cache-control", "no-cache")
        self.send_header("connection", "close")
        self.end_headers()

        def event(obj):
            self.wfile.write(b"data: " + json.dumps(obj).encode() + b"\n\n")
            self.wfile.flush()

        base = {"id": cid, "object": "chat.completion.chunk", "created": int(time.time()), "model": model}
        event({**base, "choices": [{"index": 0, "delta": {"role": "assistant", "content": ""}, "finish_reason": None}]})
        if text:
            event({**base, "choices": [{"index": 0, "delta": {"content": text}, "finish_reason": None}]})
        for i, c in enumerate(calls):
            event({**base, "choices": [{"index": 0, "delta": {"tool_calls": [{"index": i, "id": "call_%d_%d" % (n, i), "type": "function",
                   "function": {"name": c["name"], "arguments": json.dumps(c["arguments"])}}]}, "finish_reason": None}]})
        event({**base, "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls" if calls else "stop"}]})
        event({**base, "choices": [], "usage": usage})
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()
        self.close_connection = True


if __name__ == "__main__":
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    tmp = PORT_FILE + ".part"
    with open(tmp, "w") as f:
        f.write(str(server.server_address[1]))
    os.replace(tmp, PORT_FILE)
    server.serve_forever()
