// A stand-in for nebula-fx in tests/opencode/plugin.test.mjs: answers `methods` and `call <method>` the way nebula-fx
// does (one JSON document on stdout; exit 0, 3 refused, 1 error) and appends every invocation to $FAKE_FX_LOG as one JSON
// line: {args, input, env (the NEBULA_* variables it got), cwd, start, end}.
import { appendFileSync, readFileSync } from "node:fs";
import path from "node:path";

const start = Date.now();
const args = process.argv.slice(2);
const chunks = [];
for await (const c of process.stdin) chunks.push(c);
const input = Buffer.concat(chunks).toString("utf8");
const env = {};
for (const [k, v] of Object.entries(process.env)) if (k.startsWith("NEBULA_")) env[k] = v;

const prop = (description, type = "string") => ({ type, description });
const caseProp = { case: prop("case directory") };
const METHODS = [
  { name: "case.create", kind: "write", needs_case: false, summary: "Creates a case.", schema: { type: "object", properties: { title: prop("t"), ...caseProp }, required: ["title"] } },
  { name: "case.info", kind: "read", needs_case: true, summary: "The case.", schema: { type: "object", properties: { ...caseProp } } },
  {
    name: "case.scope",
    kind: "write",
    needs_case: true,
    summary: "Changes the scope.",
    schema: {
      type: "object",
      properties: { add_hosts: prop("hosts", "array"), remove_hosts: prop("hosts", "array"), granted: prop("date"), broad: prop("b", "boolean"), ...caseProp },
    },
  },
  { name: "case.adopt_state", kind: "write", needs_case: true, summary: "Adopts a state file.", schema: { type: "object", properties: { file: prop("f"), reason: prop("r"), ...caseProp }, required: ["file", "reason", "case"] } },
  { name: "activity.record", kind: "write", needs_case: true, summary: "The harness's record.", schema: { type: "object", properties: { kind: prop("k"), ...caseProp }, required: ["kind"] } },
  { name: "task.list", kind: "read", needs_case: true, summary: "The board.", schema: { type: "object", properties: { role: prop("role"), ...caseProp } } },
  { name: "finding.review", kind: "write", needs_case: true, summary: "Reviews a finding.", schema: { type: "object", properties: { id: prop("id"), verdict: prop("v"), notes: prop("n"), ...caseProp }, required: ["id", "verdict"] } },
  { name: "web.acquire", kind: "active", needs_case: true, summary: "Acquires a URL.", schema: { type: "object", properties: { url: prop("url"), ...caseProp }, required: ["url"] } },
  { name: "team.context", kind: "read", needs_case: true, summary: "The case context.", schema: { type: "object", properties: { role: prop("role"), ...caseProp } } },
];

let out;
let code = 0;
if (process.env.FAKE_FX_BROKEN) {
  process.stderr.write("Segmentation fault (core dumped)\n");
  out = "";
  code = 139;
} else if (args[0] === "methods") {
  out = JSON.stringify(METHODS);
} else if (args[0] === "call") {
  const params = input.trim() ? JSON.parse(input) : {};
  const method = args[1];
  if (method === "finding.review" && params.verdict === "bad") {
    out = JSON.stringify({ ok: false, refused: true, error: "refused: a finding is reviewed by someone other than its author" });
    code = 3;
  } else if (method === "toolkit.doctor") {
    // the toolkit's programs a test names (FAKE_FX_TOOLS: [{tool, found, status, path}])
    out = JSON.stringify({ ok: true, result: { found: 0, missing: 0, tools: JSON.parse(process.env.FAKE_FX_TOOLS ?? "[]") } });
  } else if (method === "derived.get") {
    // the derived artifacts a test names (FAKE_FX_DERIVED: {"D-0001": {id, status, begun_by, path, ...}})
    const all = JSON.parse(process.env.FAKE_FX_DERIVED ?? "{}");
    if (all[params.id]) out = JSON.stringify({ ok: true, result: all[params.id] });
    else {
      out = JSON.stringify({ ok: false, refused: false, error: `no derived artifact ${params.id} in this case` });
      code = 1;
    }
  } else if (method === "case.custody") {
    // the custody entries of the sessions a test names (FAKE_FX_CUSTODY: {"ses_x": [{seq, details: {via}}]}), by session=
    const all = JSON.parse(process.env.FAKE_FX_CUSTODY ?? "null");
    out = JSON.stringify({ ok: true, result: all ? { entries: all[params.session] ?? [] } : { method, params } });
  } else if (method === "team.context") {
    let hosts = [];
    try {
      hosts = JSON.parse(readFileSync(path.join(env.NEBULA_CASE ?? ".", "scope.json"), "utf8")).targets.hosts;
    } catch {
      // no scope
    }
    out = JSON.stringify({ ok: true, result: { text: `CONTEXT role=${params.role ?? "-"} hosts=${hosts.join(",")}` } });
  } else {
    if (method === "activity.record") await new Promise((r) => setTimeout(r, Number(process.env.FAKE_FX_RECORD_MS ?? 0)));
    out = JSON.stringify({ ok: true, result: { method, params } });
  }
} else {
  out = JSON.stringify({ ok: false, refused: false, error: "usage" });
  code = 2;
}
if (process.env.FAKE_FX_LOG)
  appendFileSync(process.env.FAKE_FX_LOG, JSON.stringify({ args, input, env, cwd: process.cwd(), start, end: Date.now() }) + "\n");
if (out) process.stdout.write(out + "\n");
process.exitCode = code;
