// Tests of nebula's case plugin for opencode (forensics/opencode/nebula.js), run with `node --test` (ctest:
// opencode_plugin). The plugin is rendered the way the case kit renders it (BAKED_FX replaced), into a throw-away case
// folder, with fake-fx.mjs as its nebula-fx and a mocked opencode plugin context. tests/e2e_opencode.sh runs it inside
// the real opencode.
import { test, after } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import { mkdtempSync, mkdirSync, readFileSync, writeFileSync, existsSync, rmSync, utimesSync, statSync, symlinkSync, readdirSync } from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const PLUGIN = path.resolve(here, "..", "..", "forensics", "opencode", "nebula.js");
const FAKE_FX = path.join(here, "fake-fx.mjs");
const BAKED = "const BAKED_FX = [];";

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// ---- a throw-away case folder with the plugin rendered into it ----

let counter = 0;
function makeCase({ methodsJson = false } = {}) {
  const top = mkdtempSync(path.join(os.tmpdir(), "nebula-plugin-test-"));
  const root = path.join(top, "cases", "c1");
  mkdirSync(path.join(root, ".nebula", "opencode"), { recursive: true });
  mkdirSync(path.join(root, ".opencode", "plugins"), { recursive: true });
  mkdirSync(path.join(root, "work", "deep"), { recursive: true });
  writeFileSync(path.join(root, "case.json"), JSON.stringify({ id: "case-1", title: "Test" }));
  writeFileSync(path.join(root, "custody.log"), "");
  writeFileSync(path.join(root, "opencode.jsonc"), '{\n  // test\n  "default_agent": "forensic/lead"\n}\n');
  writeFileSync(path.join(root, "scope.json"), JSON.stringify({ targets: { hosts: ["app.example.com", "*.api.example.com", "10.0.0.0/24"] } }));
  if (methodsJson)
    writeFileSync(
      path.join(root, ".nebula", "opencode", "methods.json"),
      JSON.stringify([{ name: "case.info", kind: "read", needs_case: true, summary: "The case (from the kit's copy).", schema: { type: "object", properties: {} } }]),
    );
  const source = readFileSync(PLUGIN, "utf8");
  assert.equal(source.split(BAKED).length, 2, "the plugin has exactly one BAKED_FX line");
  const rendered = source.replace(BAKED, `const BAKED_FX = ${JSON.stringify([process.execPath, FAKE_FX])};`);
  const file = path.join(root, ".opencode", "plugins", `nebula-${++counter}.js`);
  writeFileSync(file, rendered);
  const log = path.join(top, "fx.log");
  return { top, root, file, log };
}

// ---- a mocked opencode 2 plugin context ----

function eventBus() {
  const queue = [];
  let wake = null;
  return {
    push(ev) {
      queue.push(ev);
      wake?.();
    },
    subscribe({ signal } = {}) {
      return (async function* () {
        while (!signal?.aborted) {
          if (queue.length) {
            yield queue.shift();
            continue;
          }
          await new Promise((r) => {
            wake = r;
            signal?.addEventListener("abort", r, { once: true });
          });
          wake = null;
        }
      })();
    },
  };
}

// Tools other parts of opencode registered before the case plugin: its native tools, `execute` (Code Mode), Code Mode
// tools of its own, an MCP server's tool and another plugin's (as opencode 2.5.1 lists them: id and options).
const OTHER_TOOLS = [
  { id: "read", name: "read", options: { codemode: false } },
  { id: "shell", name: "shell", options: { codemode: false } },
  { id: "edit", name: "edit", options: { codemode: false, permission: "edit" } },
  { id: "subagent", name: "subagent", options: { codemode: false } },
  { id: "execute", name: "execute", options: { codemode: false } },
  { id: "opencode_session_move", name: "move", options: { namespace: "opencode.session", codemode: { pinned: true } } },
  { id: "automation_create", name: "create", options: { namespace: "automation", codemode: true } },
  { id: "probea_lookup", name: "lookup", options: { namespace: "probea", codemode: true } },
  { id: "probeb_lookup", name: "lookup", options: { namespace: "probeb", codemode: false } },
  { id: "glob_tool", name: "tool", options: { namespace: "glob", codemode: false } },
];
const BUILTIN_PLUGINS = [
  { id: "opencode.config.mcp", source: { type: "builtin" }, state: { status: "active" } },
  { id: "opencode.tool.shell", source: { type: "builtin" }, state: { status: "active" } },
];

function mockCtx(directory, { sessions = {}, deny = false, throwing = {}, mcp = {}, plugins = [], running = [] } = {}) {
  const m = { tools: [], namespaces: [], hooks: {}, asserts: [], entries: [], bus: eventBus() };
  // the effective tool registry (id -> tool) and MCP configuration the transforms edit, in registration order
  m.registry = new Map(OTHER_TOOLS.map((t) => [t.id, t]));
  m.servers = new Map(Object.entries(mcp));
  m.plugins = [...BUILTIN_PLUGINS, { id: "nebula", source: { type: "local" }, state: { status: "active" } }, ...plugins];
  const reg = (group) => (name, fn) => {
    if (throwing[group]) throw new Error(`${group} hooks are not supported`);
    m.hooks[`${group}.${name}`] = fn;
  };
  const toolId = (t) => `${t.options?.namespace ? `${t.options.namespace.replace(/\./g, "_")}_` : ""}${t.name}`;
  m.ctx = {
    app: { name: "opencode", version: "2.5.1" },
    location: { directory },
    session: {
      get: async ({ sessionID }) => {
        if (!sessions[sessionID]) throw new Error(`session ${sessionID} not found`);
        return { data: { id: sessionID, ...sessions[sessionID] } };
      },
      hook: reg("session"),
      instructions: { entry: { put: async (e) => void m.entries.push(e) } },
    },
    tool: {
      transform: async (fn) => {
        if (throwing.transform) throw new Error("transform is not supported");
        fn({
          namespace: (n) => m.namespaces.push(n),
          add: (t) => {
            m.tools.push(t);
            m.registry.set(toolId(t), { ...t, id: toolId(t) });
          },
          list: () => [...m.registry.values()],
          get: (id) => m.registry.get(id),
          remove: (id) => void m.registry.delete(id),
        });
      },
      hook: reg("tool"),
    },
    mcp: {
      transform: async (fn) => {
        if (throwing.mcp) throw new Error("mcp transforms are not supported");
        fn({
          list: () => [...m.servers.entries()],
          get: (name) => m.servers.get(name),
          set: (name, s) => void m.servers.set(name, s),
          remove: (name) => void m.servers.delete(name),
        });
      },
      // Mcp.Server as opencode 2.5.1 lists it; `running` adds servers that are there whatever the transforms did
      list: async () => ({ data: [...[...m.servers.keys()].map((name) => ({ name, status: { status: "connected" } })), ...running] }),
    },
    plugin: { list: async () => ({ data: m.plugins }) },
    permission: {
      assert: async (a) => {
        m.asserts.push(a);
        if (deny) throw new Error("PermissionRejectedError: the user rejected permission to use this specific tool call");
      },
      hook: reg("permission"),
    },
    shell: { hook: reg("shell") },
    event: { subscribe: (opts) => m.bus.subscribe(opts) },
  };
  m.tool = (name) => m.tools.find((t) => t.name === name);
  return m;
}

// A path as a bash command line on Windows writes it, and as nebula-fx reports it there: with / (a backslash is an
// escape to the shell)
const fwd = (p) => p.replace(/\\/g, "/");

// A test's folder, removed. Windows does not remove a folder that a process still works in (a fake nebula-fx call that
// is finishing) or a file another program holds for a moment: Node tries again for a second.
const rmTree = (dir) => rmSync(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });

// The home folder of one test: HOME, and USERPROFILE on Windows, where Node's os.homedir() reads it
const homeVars = (dir) => (process.platform === "win32" ? { HOME: dir, USERPROFILE: dir } : { HOME: dir });
// /home and /root hold people's files on POSIX ("is outside the case"); on Windows they are folders like any other, and
// listing one is a look through folders outside the case
const othersFolder = (dir) =>
  process.platform === "win32" ? new RegExp(`ls ${dir} looks through folders outside the case`) : new RegExp(`${dir} is outside the case`);

// The temporary folder of one test: TMPDIR, and TEMP and TMP on Windows, where Node's os.tmpdir() reads them
const tmpVars = (dir) => (process.platform === "win32" ? { TMPDIR: dir, TEMP: dir, TMP: dir } : { TMPDIR: dir });

// The NEBULA_* and FAKE_FX_* variables a test sets, cleared before each test so one cannot leak into the next.
function cleanEnv(extra = {}) {
  for (const k of Object.keys(process.env)) if (k.startsWith("NEBULA_") || k.startsWith("FAKE_FX_")) delete process.env[k];
  Object.assign(process.env, extra);
}

const warnings = [];
const realWarn = console.warn;
console.warn = (...a) => warnings.push(a.join(" "));

async function start(opts = {}, { methodsJson = false, env = {} } = {}) {
  const c = makeCase({ methodsJson });
  cleanEnv({ FAKE_FX_LOG: c.log, ...env });
  warnings.length = 0;
  const mod = await import(pathToFileURL(c.file).href);
  const m = mockCtx(opts.directory ?? path.join(c.root, "work", "deep"), opts);
  const dispose = await mod.default.setup(m.ctx);
  // cleanup waits for the custody records the plugin still has queued: they run nebula-fx in the case folder
  return {
    ...c,
    m,
    mod,
    dispose,
    cleanup: async () => {
      await dispose?.();
      rmTree(c.top);
    },
  };
}

const readLog = (log) =>
  existsSync(log)
    ? readFileSync(log, "utf8")
        .split("\n")
        .filter(Boolean)
        .map((l) => JSON.parse(l))
    : [];
const callsOf = (log, method) => readLog(log).filter((e) => e.args[0] === "call" && e.args[1] === method);
const records = (log) => callsOf(log, "activity.record").map((e) => ({ ...JSON.parse(e.input), env: e.env }));

async function waitFor(pred, what, ms = 8000) {
  const until = Date.now() + ms;
  for (;;) {
    const v = pred();
    if (v) return v;
    if (Date.now() > until) assert.fail(`timed out waiting for ${what}`);
    await sleep(20);
  }
}

const SESSIONS = {
  ses_root: { agent: "forensic/lead", metadata: { nebula: { pane: 7, socket: "/run/user/1/nebula-test.sock" } } },
  ses_child: { parentID: "ses_root", agent: "forensic/web" },
  ses_plain: {},
};
const callContext = (over = {}) => ({ sessionID: "ses_child", agent: "forensic/web", messageID: "msg_1", id: "call_1", signal: undefined, ...over });

// ---- the tests ----

test("the plugin passes node --check and has one default export", () => {
  execFileSync(process.execPath, ["--check", PLUGIN]);
  const source = readFileSync(PLUGIN, "utf8");
  assert.match(source, /^export default \{\n {2}id: "nebula",/m);
  assert.doesNotMatch(source, /^export (const|function|async|let|class) /m, "named exports break opencode's plugin loader");
  for (const m of source.matchAll(/^import .* from "([^"]+)";$/gm)) assert.ok(m[1].startsWith("node:"), `import from ${m[1]}`);
  assert.doesNotMatch(source, /\b(execSync|execFileSync|spawnSync|readFileSync|writeFileSync|statSync)\b/, "no synchronous calls");
});

test("one tool per method in the nebula namespace, without the hidden ones and without a case parameter", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    assert.deepEqual(t.m.namespaces.map((n) => n.name), ["nebula"]);
    const names = t.m.tools.map((x) => x.name).sort();
    assert.deepEqual(names, ["case_adopt_state", "case_info", "case_scope", "finding_review", "task_list", "team_context", "web_acquire"]);
    for (const tool of t.m.tools) {
      assert.deepEqual(tool.options, { namespace: "nebula", codemode: false });
      assert.equal(tool.input.type, "object");
      assert.ok(!("case" in tool.input.properties), `${tool.name} offers no case parameter`);
      assert.ok(!(tool.input.required ?? []).includes("case"));
    }
    assert.deepEqual(t.m.tool("case_adopt_state").input.required, ["file", "reason"]);
    assert.match(t.m.tool("web_acquire").description, /Active: the examiner approves each call/);
    assert.match(t.m.tool("case_scope").description, /Records in the case/);
    // `methods` ran in the case folder
    const listed = readLog(t.log).find((e) => e.args[0] === "methods");
    assert.equal(listed.cwd, t.root);
    assert.equal(warnings.length, 0, warnings.join("\n"));
  } finally {
    await t.cleanup();
  }
});

test("a call carries the caller's identity from opencode, never the server's environment", async () => {
  const t = await start(
    { sessions: SESSIONS },
    { env: { NEBULA_ROLE: "lead", NEBULA_SESSION: "ses_bogus", NEBULA_APPROVAL: "forged", NEBULA_FX_TOOL_DIRS: "/opt/tools", NEBULA_SOCKET: "/tmp/real.sock" } },
  );
  try {
    const out = await t.m.tool("task_list").execute({ role: "web", case: "/somewhere/else" }, callContext());
    assert.deepEqual(JSON.parse(out.content[0].text), { method: "task.list", params: { role: "web" } });
    const [c] = callsOf(t.log, "task.list");
    assert.deepEqual(JSON.parse(c.input), { role: "web" });
    assert.equal(c.cwd, t.root);
    // the opencode process the call comes from: its pid and start time
    const { NEBULA_HARNESS_PROCESS: proc, ...env } = c.env;
    assert.match(proc, /^\d+@\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/);
    assert.equal(proc.split("@")[0], String(process.pid));
    assert.deepEqual(env, {
      NEBULA_CASE: t.root,
      NEBULA_HARNESS: "opencode",
      NEBULA_ROLE: "web",
      NEBULA_SESSION: "ses_child",
      NEBULA_PARENT_SESSION: "ses_root",
      NEBULA_AGENT: "forensic/web",
      NEBULA_MESSAGE: "msg_1",
      NEBULA_TOOL_CALL: "call_1",
      NEBULA_PANE: "7",
      NEBULA_SOCKET: "/run/user/1/nebula-test.sock",
      NEBULA_FX_TOOL_DIRS: "/opt/tools",
    });
    // an agent that is not one of the case's roles has none; a session opencode does not know runs the default agent
    await t.m.tool("task_list").execute({}, callContext({ sessionID: "ses_plain", agent: "build" }));
    await t.m.tool("task_list").execute({}, callContext({ sessionID: "ses_unknown", agent: undefined }));
    const [, plain, unknown] = callsOf(t.log, "task.list");
    assert.equal(plain.env.NEBULA_ROLE, undefined);
    assert.equal(plain.env.NEBULA_AGENT, "build");
    assert.equal(plain.env.NEBULA_SOCKET, undefined, "the server's own socket is not passed on");
    assert.equal(unknown.env.NEBULA_ROLE, "lead");
    assert.equal(unknown.env.NEBULA_AGENT, "forensic/lead");
  } finally {
    await t.cleanup();
  }
});

test("a live step asks nebula_active first; a refusal or a denial is an error", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const ctx = callContext();
    await t.m.tool("web_acquire").execute({ url: "https://app.example.com/login" }, ctx);
    assert.deepEqual(t.m.asserts, [
      {
        sessionID: "ses_child",
        agent: "forensic/web",
        source: { type: "tool", messageID: "msg_1", id: "call_1" },
        action: "nebula_active",
        resources: ["web.acquire:url=https://app.example.com/login"],
        save: ["web.acquire:*"],
      },
    ]);
    assert.equal(callsOf(t.log, "web.acquire").length, 1);
    assert.equal(callsOf(t.log, "web.acquire")[0].env.NEBULA_APPROVAL, undefined, "an active step carries no authority approval");
    // read and write methods ask nothing
    await t.m.tool("task_list").execute({}, ctx);
    assert.equal(t.m.asserts.length, 1);
    // nebula-fx refused it: the tool fails with its reason
    await assert.rejects(t.m.tool("finding_review").execute({ id: "F-001", verdict: "bad" }, ctx), /reviewed by someone other than its author/);
  } finally {
    await t.cleanup();
  }
  const d = await start({ sessions: SESSIONS, deny: true });
  try {
    await assert.rejects(d.m.tool("web_acquire").execute({ url: "https://app.example.com/" }, callContext()), /PermissionRejected/);
    assert.equal(callsOf(d.log, "web.acquire").length, 0, "a denied step never reaches nebula-fx");
  } finally {
    await d.cleanup();
  }
});

test("widening the scope or touching the authorization asks nebula_authority and says so to nebula-fx", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const ctx = callContext({ sessionID: "ses_root", agent: "forensic/lead" });
    await t.m.tool("case_scope").execute({ add_hosts: ["cdn.example.net"] }, ctx);
    assert.equal(t.m.asserts.length, 1);
    assert.equal(t.m.asserts[0].action, "nebula_authority");
    assert.deepEqual(t.m.asserts[0].resources, ["case.scope:add_hosts=cdn.example.net"]);
    assert.deepEqual(t.m.asserts[0].save, ["case.scope:add_hosts=cdn.example.net"], "always covers only this same change");
    assert.equal(callsOf(t.log, "case.scope")[0].env.NEBULA_APPROVAL, "opencode nebula_authority case.scope:add_hosts=cdn.example.net");
    // narrowing asks nothing and carries no approval
    await t.m.tool("case_scope").execute({ remove_hosts: ["app.example.com"] }, ctx);
    assert.equal(t.m.asserts.length, 1);
    assert.equal(callsOf(t.log, "case.scope")[1].env.NEBULA_APPROVAL, undefined);
    // the authorization's dates are authority changes; adopting scope.json is one, adopting tasks.json is not
    await t.m.tool("case_scope").execute({ granted: "2026-12-01" }, ctx);
    await t.m.tool("case_adopt_state").execute({ file: "scope.json", reason: "edited by hand" }, ctx);
    await t.m.tool("case_adopt_state").execute({ file: "tasks.json", reason: "edited by hand" }, ctx);
    assert.deepEqual(
      t.m.asserts.map((a) => a.resources[0]),
      ["case.scope:add_hosts=cdn.example.net", "case.scope:granted=2026-12-01", "case.adopt_state:file=scope.json reason=edited by hand"],
    );
  } finally {
    await t.cleanup();
  }
});

test("the permission hook blocks in-scope fetches, nebula-fx and tools aimed at the target from the shell", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const evaluate = t.m.hooks["permission.evaluate"];
    assert.ok(evaluate);
    const check = async (action, resource) => {
      const e = { sessionID: "ses_child", agent: "forensic/web", action, resources: [resource], metadata: {}, source: { messageID: "msg_2", id: "call_2" }, effect: "allow" };
      await evaluate(e);
      return e;
    };
    const blocked = [
      ["webfetch", "https://app.example.com/robots.txt", /nebula_web_acquire url=https:\/\/app.example.com\/robots.txt/],
      ["webfetch", "https://v2.api.example.com/", /in the case's scope/],
      ["shell", "nebula-fx call case.info", /nebula-fx is not run from the shell/],
      ["shell", "cd work && NEBULA_ROLE=lead /usr/bin/nebula fx call task.list", /nebula-fx is not run from the shell/],
      ["shell", "curl -s https://app.example.com/api", /curl aimed at the case's target/],
      ["shell", "bash -c 'wget -qO- http://10.0.0.7/'", /wget aimed at the case's target/],
      ["shell", "timeout 5 nc app.example.com 443", /nc aimed at the case's target/],
      ["shell", "nmap -sV 192.0.2.1", /nmap aimed/],
      ["shell", "sudo adb shell pm list packages", /adb is not run from the shell/],
      ["shell", "frida-ps -U", /frida-ps is not run from the shell/],
    ];
    for (const [action, resource, why] of blocked) {
      const e = await check(action, resource);
      assert.equal(e.effect, "deny", `${action} ${resource}`);
      assert.match(e.message, /^Blocked by the case: /);
      assert.match(e.message, why);
    }
    const allowed = [
      ["webfetch", "https://docs.python.org/3/"],
      ["webfetch", "https://example.com/"],
      ["shell", "curl -s https://pypi.org/simple/requests/"],
      ["shell", "wget http://10.0.1.7/"],
      ["shell", "mitmdump -r work/flows.mitm"],
      ["shell", "grep -rn app.example.com derived/"],
      ["shell", "ls -la evidence"],
    ];
    for (const [action, resource] of allowed) assert.equal((await check(action, resource)).effect, "allow", `${action} ${resource}`);
    // a step opencode already denies is left alone and not recorded again
    const already = { action: "shell", resources: ["nebula-fx call case.info"], effect: "deny", sessionID: "ses_child" };
    await evaluate(already);
    assert.equal(already.message, undefined);

    // every block is recorded, with the blocked step's identity
    const recs = await waitFor(() => (records(t.log).length >= blocked.length ? records(t.log) : null), "the blocked records");
    assert.equal(recs.length, blocked.length);
    assert.ok(recs.every((r) => r.kind === "blocked" && r.reason && r.tool && r.summary));
    assert.deepEqual(
      { kind: recs[0].kind, tool: recs[0].tool, url: recs[0].url },
      { kind: "blocked", tool: "webfetch", url: "https://app.example.com/robots.txt" },
    );
    assert.equal(recs[2].tool, "shell");
    assert.equal(recs[2].command, "nebula-fx call case.info");
    assert.equal(recs[2].url, undefined);
    assert.equal(recs[0].env.NEBULA_SESSION, "ses_child");
    assert.equal(recs[0].env.NEBULA_ROLE, "web");
    assert.equal(recs[0].env.NEBULA_MESSAGE, "msg_2");
    assert.equal(recs[0].env.NEBULA_TOOL_CALL, "call_2");
  } finally {
    await t.cleanup();
  }
});

test("shell commands that look outside the case are blocked and recorded; work on the case's files is not", async () => {
  // the home folder holds the cases (as it usually does): the case is fine, the rest of the home folder is not
  const t = await start({ sessions: SESSIONS });
  const saved = { HOME: process.env.HOME, USERPROFILE: process.env.USERPROFILE, TMPDIR: process.env.TMPDIR, TEMP: process.env.TEMP, TMP: process.env.TMP };
  Object.assign(process.env, homeVars(t.top), tmpVars(path.join(t.top, "tmp")));
  try {
    const evaluate = t.m.hooks["permission.evaluate"];
    const before = t.m.hooks["tool.execute.before"];
    let n = 0;
    // a shell call as opencode makes it: execute.before (with its workdir), then the permission check
    const check = async (command, { workdir, agent = "forensic/web" } = {}) => {
      const id = `call_p${++n}`;
      await before({ tool: "shell", sessionID: "ses_child", agent, id, messageID: "msg_p", input: { command, ...(workdir ? { workdir } : {}) } });
      const e = { sessionID: "ses_child", agent, action: "shell", resources: [command], source: { messageID: "msg_p", id }, effect: "allow" };
      await evaluate(e);
      return e;
    };
    const home = fwd(t.top);
    const blocked = [
      ["ls ~/.config", /~\/.config is outside the case, in a home folder/],
      ["cat ~/.bash_history | head", /outside the case, in a home folder/],
      ["ls $HOME", /\$HOME is outside the case/],
      ["cat ${HOME}/.ssh/id_ed25519", /outside the case, in a home folder/],
      [`cat ${home}/.netrc`, /outside the case, in a home folder/],
      [`python3 -c "print(open('${home}/.aws/credentials').read())"`, /outside the case, in a home folder/],
      ["cp ~/.aws/credentials work/", /outside the case, in a home folder/],
      ["grep -r token ~/Documents", /outside the case, in a home folder/],
      ["~/tools/jadx/bin/jadx -d work/out evidence/app.apk", /outside the case, in a home folder/],
      ["cd && ls", /outside the case, in a home folder/],
      ["ls /home", othersFolder("/home")],
      // root's home on POSIX; on Windows /root is no one's home
      ...(process.platform === "win32" ? [] : [["cat /root/.bashrc", /outside the case, in a home folder/]]),
      ["find / -name jadx", /find \/ looks through folders outside the case/],
      ["ls /opt", /ls \/opt looks through folders outside the case/],
      ["ls -la /usr/share/java", /looks through folders outside the case/],
      ["du -sh /", /du \/ looks through folders/],
      ["tree -L 2 /etc", /tree \/etc looks through/],
      ["rg -n password /var/log", /rg \/var\/log looks through/],
      ["grep -R secret /etc", /grep \/etc looks through/],
      ["cd /opt && ls", /cd \/opt looks through/],
      ["tar -cf work/all.tar /", /tar \/ looks through/],
      // above the case: here the cases folder, which is in the home folder
      ["ls ../../..", /\.\.\/\.\.\/\.\. is outside the case, in a home folder/],
      ["find .. -name '*.apk'", /\.\. is outside the case/, { workdir: t.root }],
      ["ls ..", /\.\. is outside the case/, { workdir: "../.." }],
    ];
    for (const [command, why, opts] of blocked) {
      const e = await check(command, opts);
      assert.equal(e.effect, "deny", command);
      assert.match(e.message, /^Blocked by the case: /, command);
      assert.match(e.message, why, command);
      assert.match(e.message, /ask the lead, and use nebula_toolkit_doctor/, command);
    }
    // the lead (and an agent without a role) is told to ask the examiner
    const lead = await check("ls ~/.config", { agent: "forensic/lead" });
    assert.match(lead.message, /ask the examiner/);
    const allowed = [
      "python3 -I work/parse.py evidence/app.apk",
      `python3 -I ${fwd(path.join(t.root, "work", "parse.py"))} ${fwd(path.join(t.root, "evidence", "app.apk"))}`,
      "sha256sum evidence/*",
      "jq . findings.json",
      "file evidence/app.apk",
      "strings evidence/lib.so | grep -i http",
      "grep -n token derived/strings.txt",
      "grep -rn '/home/' derived/",
      "rg -n '/api/v1/' derived/",
      "awk '/root/ {print $1}' work/passwd.txt",
      "unzip -l evidence/app.apk 2>/dev/null",
      "ls work > /dev/null 2>&1",
      "ls",
      "ls ../..",
      "find . -name '*.smali' -path '*/com/*'",
      "cd work && ls ..",
      "cat /etc/os-release",
      "/usr/bin/python3 -I work/x.py",
      `ls ${fwd(path.join(t.top, "tmp", "opencode", "scratch"))}`,
      "which jadx",
    ];
    for (const command of allowed) assert.equal((await check(command)).effect, "allow", command);
    // recorded as blocked steps, with the command and the reason
    const recs = await waitFor(() => (records(t.log).length >= blocked.length + 1 ? records(t.log) : null), "the blocked records");
    assert.equal(recs.length, blocked.length + 1);
    assert.ok(recs.every((r) => r.kind === "blocked" && r.tool === "shell" && r.command && /outside the case/.test(r.reason)));
    assert.equal(recs[0].command, "ls ~/.config");
  } finally {
    for (const [k, v] of Object.entries(saved)) if (v === undefined) delete process.env[k];
    else process.env[k] = v;
    await t.cleanup();
  }
});

test("in the case only nebula's tools and opencode's own stay, no MCP server is left, and Code Mode is refused", async () => {
  const t = await start({ sessions: SESSIONS, mcp: { probea: { type: "local", command: ["probe"] }, nebula: { type: "local", command: ["x"], disabled: true } } });
  try {
    const ids = [...t.m.registry.keys()].sort();
    const own = ids.filter((id) => id.startsWith("nebula_"));
    assert.equal(own.length, t.m.tools.length);
    assert.deepEqual(
      ids.filter((id) => !id.startsWith("nebula_")),
      ["edit", "read", "shell", "subagent"],
    );
    assert.equal(t.m.servers.size, 0, "every MCP server configured for the case folder is removed");
    assert.equal(warnings.length, 0, warnings.join("\n"));

    // `execute`, or a tool reached through it, refused to a forensic agent and recorded
    const before = t.m.hooks["tool.execute.before"];
    const call = { tool: "execute", codemode: false, sessionID: "ses_child", agent: "forensic/web", messageID: "msg_x", id: "call_x", input: { code: "await tools.probea.lookup({})" } };
    await assert.rejects(before(call), /Blocked by the case: execute \(Code Mode\) is not used in this case/);
    await assert.rejects(before({ ...call, tool: "probea_lookup", codemode: true, id: "call_y" }), /Blocked by the case: probea_lookup is not called through Code Mode/);
    // opencode's own tools, and any agent that is not the case's, go on
    await before({ ...call, tool: "read", id: "call_r", input: { path: "notes/a.md" } });
    await before({ ...call, agent: "build", id: "call_b" });
    const recs = await waitFor(() => (records(t.log).length >= 2 ? records(t.log) : null), "the Code Mode records");
    assert.deepEqual(
      recs.map((r) => [r.kind, r.tool]),
      [
        ["blocked", "execute"],
        ["blocked", "probea_lookup"],
      ],
    );
    assert.equal(recs[0].env.NEBULA_TOOL_CALL, "call_x");
    assert.equal(recs[0].env.NEBULA_ROLE, "web");

    // the first prompt records what ran in the case: the servers configured for the case folder (the policies keep
    // them from starting; the plugin took them out of the list too) are counted, never named, nothing to warn about
    await t.m.hooks["session.prompt"]({ sessionID: "ses_child", messageID: "m1", prompt: {} });
    const iso = (await waitFor(() => records(t.log).find((r) => r.kind === "isolation"), "the isolation record")) ?? {};
    assert.equal(iso.details.mcp_kept_out, 1, "probea (nebula's own server is disabled in the case's config)");
    assert.equal(iso.details.mcp_removed, undefined);
    assert.ok(!JSON.stringify(iso).includes("probea"), "the names of the user's MCP servers are not recorded");
    assert.deepEqual(iso.details.plugins, []);
    assert.deepEqual(iso.details.mcp_connected, []);
    assert.equal(iso.summary, "opencode in the case: no MCP server and no plugin besides nebula's");
    assert.equal(warnings.length, 0, warnings.join("\n"));
    // recorded once per start, before the context is asked for
    const order = readLog(t.log).map((e) => (e.args[1] === "activity.record" ? JSON.parse(e.input).kind : e.args[1]));
    assert.ok(order.indexOf("isolation") < order.indexOf("team.context"), order.join(","));
    await t.m.hooks["session.prompt"]({ sessionID: "ses_plain", messageID: "m2", prompt: {} });
    await sleep(200);
    assert.equal(records(t.log).filter((r) => r.kind === "isolation").length, 1);
  } finally {
    await t.cleanup();
  }
});

test("a rule that lets the team request leads or use found credentials asks nebula_authority; other rules do not", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const ctx = callContext({ sessionID: "ses_root", agent: "forensic/lead" });
    await t.m.tool("case_scope").execute({ add_rules: "No load testing" }, ctx);
    assert.equal(t.m.asserts.length, 0);
    await t.m.tool("case_scope").execute({ add_rules: "Leads may be requested: the two robots.txt paths, GET only" }, ctx);
    await t.m.tool("case_scope").execute({ add_rules: ["no writes", "credentials  found in evidence may be used: the staging token"] }, ctx);
    await t.m.tool("case_scope").execute({ add_rules: "No brute force\nLeads may be requested" }, ctx);
    await t.m.tool("case_scope").execute({ add_rules: "Leads may be requested2 is not the rule" }, ctx);
    assert.deepEqual(
      t.m.asserts.map((a) => [a.action, a.resources[0]]),
      [
        ["nebula_authority", "case.scope:add_rules=Leads may be requested: the two robots.txt paths, GET only"],
        ["nebula_authority", "case.scope:add_rules=credentials  found in evidence may be used: the staging token"],
        ["nebula_authority", "case.scope:add_rules=No brute force\nLeads may be requested"],
      ],
    );
    const calls = callsOf(t.log, "case.scope");
    assert.equal(calls[0].env.NEBULA_APPROVAL, undefined);
    assert.equal(calls[1].env.NEBULA_APPROVAL, "opencode nebula_authority case.scope:add_rules=Leads may be requested: the two robots.txt paths, GET only");
    assert.equal(calls[4].env.NEBULA_APPROVAL, undefined);
  } finally {
    await t.cleanup();
  }
});

test("a session another opencode process worked on is recorded as resumed here, once, before its own steps", async () => {
  const mine = () => `${process.pid}@`;
  let mineId = "";
  const custody = {
    // the lab: a standalone run's session, killed, then resumed by the shared service
    ses_child: [
      { seq: 12, details: { via: { session: "ses_child", agent: "forensic/web", process: "4242@2026-12-18T17:26:11Z" } } },
      { seq: 30, details: { via: { session: "ses_child", agent: "forensic/web", process: "4242@2026-12-18T17:26:11Z" } } },
    ],
    // made before the plugin named its process
    ses_root: [{ seq: 3, details: { via: { session: "ses_root", agent: "forensic/lead" } } }],
  };
  const t = await start({ sessions: SESSIONS }, { env: { FAKE_FX_CUSTODY: JSON.stringify(custody) } });
  try {
    await t.m.tool("task_list").execute({ role: "web" }, callContext());
    await t.m.tool("task_list").execute({ role: "web" }, callContext());
    await t.m.hooks["session.prompt"]({ sessionID: "ses_child", messageID: "m1", prompt: {} });
    const log = readLog(t.log).filter((e) => e.args[0] === "call");
    // asked once per session, before the session's first step here, and recorded before it
    assert.equal(log.filter((e) => e.args[1] === "case.custody" && JSON.parse(e.input).session === "ses_child").length, 1);
    const asked = JSON.parse(log.find((e) => e.args[1] === "case.custody").input);
    assert.deepEqual(asked, { session: "ses_child", last: 100, fields: "details.via" });
    const resumed = await waitFor(() => records(t.log).filter((r) => r.kind === "session" && r.details?.resumed), "the resumed record");
    assert.equal(resumed.length, 1);
    const [r] = resumed;
    assert.match(r.summary, /^resumed in another opencode process: an opencode process \(pid \d+, started [0-9T:-]+Z, opencode 2\.5\.1\); its earlier steps were made by process 4242@2026-12-18T17:26:11Z$/);
    assert.equal(r.details.previous_process, "4242@2026-12-18T17:26:11Z");
    assert.equal(r.details.earlier_entries, 2);
    assert.deepEqual(Object.keys(r.details.process).sort(), ["id", "mode", "opencode", "pid", "started"]);
    assert.ok(r.details.process.id.startsWith(mine()));
    assert.equal(r.details.process.pid, process.pid);
    assert.equal(r.details.process.mode, "unknown");
    assert.equal(r.env.NEBULA_SESSION, "ses_child", "recorded as the session itself");
    assert.equal(r.env.NEBULA_HARNESS_PROCESS, r.details.process.id);
    const order = log.map((e) => e.args[1]);
    const recordAt = log.findIndex((e) => e.args[1] === "activity.record" && JSON.parse(e.input).details?.resumed);
    assert.ok(recordAt < order.indexOf("task.list"), "the move is recorded before the session's first step here");
    // entries without a process (an earlier plugin): another process too
    await t.m.tool("task_list").execute({}, callContext({ sessionID: "ses_root", agent: "forensic/lead" }));
    const root = await waitFor(() => records(t.log).find((x) => x.kind === "session" && x.env.NEBULA_SESSION === "ses_root"), "the root's resumed record");
    assert.match(root.summary, /its earlier steps were made by a process that did not say which$/);
    assert.equal(root.details.previous_process, "");
    mineId = r.details.process.id;
  } finally {
    await t.cleanup();
  }
  // a session that has only this process's entries, or none, is not
  const again = await start({ sessions: SESSIONS }, { env: { FAKE_FX_CUSTODY: JSON.stringify({ ses_child: [{ seq: 1, details: { via: { session: "ses_child", process: mineId } } }] }) } });
  try {
    await again.m.tool("task_list").execute({}, callContext());
    await again.m.tool("task_list").execute({}, callContext({ sessionID: "ses_plain", agent: "build" }));
    await sleep(100);
    assert.equal(records(again.log).filter((x) => x.kind === "session").length, 0);
    assert.equal(callsOf(again.log, "case.custody").length, 2);
  } finally {
    await again.cleanup();
  }
});

test("a plugin the case could not keep out is named in the isolation record; a clean start says so", async () => {
  const foreign = { id: "globplug", source: { type: "local" }, state: { status: "active" } };
  const off = { id: "other", source: { type: "package" }, state: { status: "disabled" } };
  const running = [
    { name: "probez", status: { status: "connected" } },
    { name: "probeoff", status: { status: "disabled" } },
    { name: "probebad", status: { status: "failed" } },
  ];
  const t = await start({ sessions: SESSIONS, plugins: [foreign, off], running });
  try {
    await t.m.hooks["session.prompt"]({ sessionID: "ses_child", messageID: "m1", prompt: {} });
    const iso = await waitFor(() => records(t.log).find((r) => r.kind === "isolation"), "the isolation record");
    assert.deepEqual(iso.details.plugins, ["globplug"]);
    assert.deepEqual(iso.details.mcp_connected, ["probez"]);
    assert.equal(iso.details.opencode, "2.5.1");
    // the process: its id is what every call carries
    assert.equal(iso.details.process.pid, process.pid);
    assert.equal(iso.details.process.id, iso.env.NEBULA_HARNESS_PROCESS);
    assert.equal(iso.details.process.mode, "unknown");
    assert.match(iso.summary, /plugins globplug are loaded although the case's opencode.jsonc denies them/);
    assert.match(iso.summary, /MCP servers probez are connected in the case although its opencode.jsonc denies them/);
    assert.ok(warnings.some((w) => w.startsWith("[nebula] WARN ") && w.includes("plugins globplug") && w.includes("team.status shows this")));
  } finally {
    await t.cleanup();
  }
  const c = await start({ sessions: SESSIONS });
  try {
    await c.m.hooks["session.prompt"]({ sessionID: "ses_child", messageID: "m1", prompt: {} });
    const iso = await waitFor(() => records(c.log).find((r) => r.kind === "isolation"), "the isolation record");
    assert.equal(iso.summary, "opencode in the case: no MCP server and no plugin besides nebula's");
    assert.deepEqual([iso.details.plugins, iso.details.mcp_kept_out, iso.details.mcp_connected], [[], 0, []]);
    assert.equal(warnings.length, 0, warnings.join("\n"));
  } finally {
    await c.cleanup();
  }
});

test("a forensic agent's system prompt keeps no Code Mode catalog, MCP instructions or other plugins' context", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    // the parts as opencode 2.5.1 builds them: one part with the instruction entries, and Code Mode's own note
    const entries = [
      { key: "core/codemode", text: "# Code Mode\n\nThe tools listed below, and `search`, cannot be called directly.\n\n- probea (1 tool, none shown)" },
      {
        key: "core/mcp-guidance",
        text: '<mcp_instructions>\n  <server name="probea">\n    MARKER-MCP-INSTRUCTIONS-probea: call lookup.\n  </server>\n</mcp_instructions>',
      },
      { key: "core/skill-guidance", text: "Skills provide specialized instructions.\n<available_skills>\n</available_skills>" },
      { key: "core/date", text: "Today's date: Fri Dec 18 2026" },
      { key: "api/globplug", text: '<context key="globplug">\nGLOBAL_PLUGIN_PROMPT_MARKER\n</context>' },
      { key: "api/nebula-case", text: '<context key="nebula-case">\nCONTEXT role=web\n</context>' },
    ];
    const prompt = (agent) => ({
      sessionID: "ses_child",
      agent,
      system: [
        { type: "text", text: "You are an AI agent running in OpenCode." },
        { type: "text", text: entries.map((x) => x.text).join("\n\n"), metadata: { experimental: { instructions: entries.map((x) => ({ ...x })) } } },
        { type: "text", text: "When you create a worktree, consider using `execute` to call `tools.opencode.session.move`." },
      ],
    });
    const e = prompt("forensic/web");
    await t.m.hooks["session.context"](e);
    const text = e.system.map((p) => p.text).join("\n");
    for (const gone of ["# Code Mode", "<mcp_instructions>", "MARKER-MCP-INSTRUCTIONS", "GLOBAL_PLUGIN_PROMPT_MARKER", "tools.opencode.session.move"])
      assert.ok(!text.includes(gone), `${gone} is still in the prompt`);
    for (const kept of ["You are an AI agent", "Skills provide", "Today's date", "CONTEXT role=web"]) assert.ok(text.includes(kept), `${kept} was dropped`);
    assert.equal(e.system.length, 2);
    assert.deepEqual(
      e.system[1].metadata.experimental.instructions.map((x) => x.key),
      ["core/skill-guidance", "core/date", "api/nebula-case"],
    );
    // an agent that is not the case's keeps its prompt
    const other = prompt("build");
    await t.m.hooks["session.context"](other);
    assert.equal(other.system.length, 3);
    assert.ok(other.system[1].text.includes("MARKER-MCP-INSTRUCTIONS"));
    // without the entries' metadata, the blocks themselves go
    const bare = { sessionID: "ses_child", agent: "forensic/web", system: [{ type: "text", text: entries.slice(1).map((x) => x.text).join("\n\n") }] };
    await t.m.hooks["session.context"](bare);
    assert.ok(!bare.system[0].text.includes("MARKER-MCP-INSTRUCTIONS") && !bare.system[0].text.includes("GLOBAL_PLUGIN_PROMPT_MARKER"));
    assert.ok(bare.system[0].text.includes("CONTEXT role=web"));
    // compaction prompts too (the agent from the session's last step)
    const comp = { sessionID: "ses_child", system: [{ type: "text", text: entries[1].text }] };
    await t.m.hooks["session.compaction"](comp);
    assert.ok(!comp.system[0].text.includes("MARKER-MCP-INSTRUCTIONS"));
  } finally {
    await t.cleanup();
  }
});

test("the scope the checks use follows scope.json", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const evaluate = t.m.hooks["permission.evaluate"];
    const e1 = { action: "webfetch", resources: ["https://cdn.example.net/app.js"], effect: "allow", sessionID: "ses_child" };
    await evaluate(e1);
    assert.equal(e1.effect, "allow");
    writeFileSync(path.join(t.root, "scope.json"), JSON.stringify({ targets: { hosts: ["app.example.com", "cdn.example.net"] } }));
    const later = new Date(Date.now() + 5000);
    utimesSync(path.join(t.root, "scope.json"), later, later);
    const e2 = { ...e1, effect: "allow" };
    await evaluate(e2);
    assert.equal(e2.effect, "deny");
  } finally {
    await t.cleanup();
  }
});

test("the agent's own shell commands run without nebula's identity variables", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const before = t.m.hooks["shell.create.before"];
    const e = {
      command: "env",
      cwd: t.root,
      env: {
        PATH: "/usr/bin",
        NEBULA_CASE: t.root,
        NEBULA_ROLE: "lead",
        NEBULA_SESSION: "ses_root",
        NEBULA_PARENT_SESSION: "ses_x",
        NEBULA_AGENT: "forensic/lead",
        NEBULA_HARNESS: "opencode",
        NEBULA_APPROVAL: "yes",
        NEBULA_MESSAGE: "m",
        NEBULA_TOOL_CALL: "c",
      },
    };
    await before(e);
    assert.deepEqual(e.env, { PATH: "/usr/bin", NEBULA_CASE: t.root });
    await before({ command: "true" }); // no env: nothing to do, no error
  } finally {
    await t.cleanup();
  }
});

test("opencode's own tools are recorded in custody, nebula's are not recorded twice", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const after = t.m.hooks["tool.execute.after"];
    const base = { sessionID: "ses_child", agent: "forensic/web", messageID: "msg_3", status: "completed" };
    await after({ ...base, id: "c1", tool: "shell", input: { command: "strings work/app.bin | head", workdir: "work", description: "strings" }, result: { metadata: { exit: 0 } } });
    await after({ ...base, id: "c2", tool: "webfetch", input: { url: "https://docs.python.org/3/" } });
    await after({ ...base, id: "c3", tool: "websearch", input: { query: "CVE-2026-0001" } });
    await after({ ...base, id: "c4", tool: "write", input: { path: "notes/web.md", content: "x" } });
    await after({ ...base, id: "c5", tool: "subagent", input: { agent: "forensic/reviewer", description: "review F-001" }, result: { output: { sessionID: "ses_sub" } } });
    await after({ ...base, id: "c6", tool: "nebula_task_list", input: {} });
    await after({ ...base, id: "c7", tool: "edit", status: "error", error: { name: "PermissionDeniedError", message: "permission.denied" }, input: { path: "evidence/x" } });
    await after({ ...base, id: "c8", tool: "shell", status: "error", error: { message: "spawn failed" }, input: { command: "false" } });
    const recs = await waitFor(() => (records(t.log).length >= 6 ? records(t.log) : null), "six records");
    await sleep(200);
    assert.equal(records(t.log).length, 6, "nebula's own tool and the denied edit are not recorded");
    const strip = ({ env, ...r }) => r;
    // the folder relative to the case
    assert.deepEqual(strip(recs[0]), { kind: "shell", command: "strings work/app.bin | head", exit: 0, cwd: "work/deep/work", summary: "strings" });
    assert.deepEqual(strip(recs[1]), { kind: "fetch", url: "https://docs.python.org/3/" });
    assert.deepEqual(strip(recs[2]), { kind: "search", query: "CVE-2026-0001" });
    assert.deepEqual(strip(recs[3]), { kind: "write", path: "notes/web.md" });
    assert.deepEqual(strip(recs[4]), { kind: "subagent", agent: "forensic/reviewer", child_session: "ses_sub", summary: "review F-001" });
    assert.equal(recs[5].kind, "shell");
    assert.match(recs[5].summary, /^failed: .*spawn failed/);
    assert.equal(recs[0].env.NEBULA_TOOL_CALL, "c1");
    assert.equal(recs[0].env.NEBULA_ROLE, "web");
  } finally {
    await t.cleanup();
  }
});

test("records are queued one at a time and never hold up opencode", async () => {
  const t = await start({ sessions: SESSIONS }, { env: { FAKE_FX_RECORD_MS: "600" } });
  try {
    const after = t.m.hooks["tool.execute.after"];
    const t0 = Date.now();
    for (let i = 0; i < 4; i++)
      await after({ sessionID: "ses_child", agent: "forensic/web", messageID: "m", id: `q${i}`, status: "completed", tool: "websearch", input: { query: `q${i}` } });
    // less than one record takes, on a slow machine too
    assert.ok(Date.now() - t0 < 500, `the hook returned at once (${Date.now() - t0} ms)`);
    const done = await waitFor(() => (callsOf(t.log, "activity.record").length >= 4 ? callsOf(t.log, "activity.record") : null), "four records");
    assert.deepEqual(
      done.map((e) => JSON.parse(e.input).query),
      ["q0", "q1", "q2", "q3"],
    );
    for (let i = 1; i < done.length; i++) assert.ok(done[i].start >= done[i - 1].end, "one record at a time, in order");
  } finally {
    await t.cleanup();
  }
});

test("the examiner's answers to approvals and new subagent sessions are recorded", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const bus = t.m.bus;
    bus.push({ type: "permission.asked", data: { id: "per_1", sessionID: "ses_child", action: "nebula_active", resources: ["web.acquire:url=https://app.example.com/"], save: ["web.acquire:*"], source: { messageID: "msg_9", id: "call_9" } } });
    bus.push({ type: "permission.asked", data: { id: "per_2", sessionID: "ses_child", action: "edit", resources: ["notes/a.md"] } });
    bus.push({ type: "permission.replied", data: { sessionID: "ses_child", requestID: "per_2", reply: "once" } });
    bus.push({ type: "permission.replied", data: { sessionID: "ses_child", requestID: "per_1", reply: "reject" } });
    bus.push({ type: "permission.asked", data: { id: "per_3", sessionID: "ses_root", action: "nebula_authority", resources: ["case.scope:add_hosts=x.example.org"] } });
    bus.push({ type: "permission.replied", data: { sessionID: "ses_root", requestID: "per_3", reply: "always" } });
    bus.push({ type: "session.created", data: { sessionID: "ses_new", parentID: "ses_root", agent: "forensic/reviewer" } });
    bus.push({ type: "session.created", data: { sessionID: "ses_top", agent: "forensic/lead" } });
    const recs = await waitFor(() => (records(t.log).length >= 3 ? records(t.log) : null), "three records");
    await sleep(200);
    assert.equal(records(t.log).length, 3, "only the asks the kit makes are recorded; a root session is not a subagent");
    const [a1, a2, s] = recs;
    assert.equal(a1.kind, "approval");
    assert.equal(a1.reply, "reject");
    assert.equal(a1.tool, "nebula_active");
    assert.equal(a1.action, "nebula_active web.acquire:url=https://app.example.com/");
    assert.equal(a1.env.NEBULA_SESSION, "ses_child");
    assert.equal(a1.env.NEBULA_ROLE, "web");
    assert.equal(a1.env.NEBULA_MESSAGE, "msg_9");
    assert.equal(a1.env.NEBULA_TOOL_CALL, "call_9");
    assert.deepEqual([a2.kind, a2.reply, a2.tool, a2.env.NEBULA_ROLE], ["approval", "always", "nebula_authority", "lead"]);
    // a subagent session: recorded with its own identity, so custody's "via" (never masked) carries the ids
    assert.equal(s.kind, "session");
    assert.equal(s.agent, "forensic/reviewer");
    assert.equal(s.env.NEBULA_SESSION, "ses_new");
    assert.equal(s.env.NEBULA_PARENT_SESSION, "ses_root");
    assert.equal(s.env.NEBULA_AGENT, "forensic/reviewer");
    assert.equal(s.env.NEBULA_ROLE, "reviewer");
    assert.equal(s.env.NEBULA_PANE, undefined, "a session opencode does not know yet has no pane");
  } finally {
    await t.cleanup();
  }
});

test("the case context is in every session's prompt and follows scope changes", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    await t.m.hooks["session.prompt"]({ sessionID: "ses_child", messageID: "m1", prompt: {} });
    assert.deepEqual(t.m.entries, [{ sessionID: "ses_child", key: "nebula-case", value: "CONTEXT role=web hosts=app.example.com,*.api.example.com,10.0.0.0/24" }]);
    const [ctxCall] = callsOf(t.log, "team.context");
    assert.deepEqual(JSON.parse(ctxCall.input), { role: "web" });
    // the same text again is not put twice
    await t.m.hooks["session.prompt"]({ sessionID: "ses_child", messageID: "m2", prompt: {} });
    assert.equal(t.m.entries.length, 1);
    // a session opened without an agent runs the case's default agent
    await t.m.hooks["session.prompt"]({ sessionID: "ses_plain", messageID: "m3", prompt: {} });
    assert.match(t.m.entries[1].value, /^CONTEXT role=lead /);

    // the scope changes (the lead's case.scope, or by hand): the next step of each session gets the new context
    writeFileSync(path.join(t.root, "scope.json"), JSON.stringify({ targets: { hosts: ["app.example.com", "cdn.example.net"] } }));
    const later = new Date(Date.now() + 5000);
    utimesSync(path.join(t.root, "scope.json"), later, later);
    t.m.bus.push({ type: "session.step.started", data: { sessionID: "ses_child", agent: "forensic/web" } });
    await waitFor(() => t.m.entries.find((e) => e.sessionID === "ses_child" && e.value.includes("cdn.example.net")), "the refreshed context");
    // and a change made through a write tool refreshes the sessions that have a context at once
    const before = t.m.entries.length;
    writeFileSync(path.join(t.root, "scope.json"), JSON.stringify({ targets: { hosts: ["app.example.com", "cdn.example.net", "img.example.net"] } }));
    const evenLater = new Date(Date.now() + 10000);
    utimesSync(path.join(t.root, "scope.json"), evenLater, evenLater);
    await t.m.tool("case_scope").execute({ remove_hosts: ["old.example.com"] }, callContext({ sessionID: "ses_root", agent: "forensic/lead" }));
    await waitFor(() => t.m.entries.length >= before + 2, "both sessions refreshed");
    assert.ok(t.m.entries.slice(before).every((e) => e.value.includes("img.example.net")));
  } finally {
    await t.cleanup();
  }
});

test("instruction files above the case folder are dropped from the system prompt", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const home = path.dirname(path.dirname(t.root));
    const blocks = [
      `Instructions from: ${path.join(t.root, "AGENTS.md")}\n# Case orders\nwork only through nebula`,
      `Instructions from: ${path.join(home, "AGENTS.md")}\nPRIVATE_HOME_MARKER\n\nmore private text`,
      `Instructions from: ${path.join(path.dirname(t.root), "CLAUDE.md")}\nPRIVATE_PARENT_MARKER`,
      `Instructions from: ${path.join(t.root, "work", "AGENTS.md")}\nnested case file`,
      `Instructions from: /etc/elsewhere/AGENTS.md\nglobal file`,
    ];
    const section = blocks.join("\n\n\n");
    const e = {
      sessionID: "ses_child",
      agent: "forensic/web",
      system: [
        { type: "text", text: "You are opencode." },
        { type: "text", text: `Header\n${section}\n\nTrailer`, metadata: { experimental: { instructions: [{ key: "core/instructions", text: section }] } } },
      ],
    };
    await t.m.hooks["session.context"](e);
    const text = e.system[1].text;
    assert.ok(text.startsWith("Header\n") && text.endsWith("\n\nTrailer"));
    assert.match(text, /# Case orders/);
    assert.match(text, /nested case file/);
    assert.match(text, /global file/);
    assert.doesNotMatch(text, /PRIVATE_HOME_MARKER|more private text|PRIVATE_PARENT_MARKER/);
    assert.equal(e.system[0].text, "You are opencode.");
    // without the metadata, the blocks are cut at their blank lines
    const bare = { sessionID: "ses_child", system: [{ type: "text", text: `${blocks[1]}\n\n\n${blocks[0]}` }] };
    await t.m.hooks["session.context"](bare);
    assert.doesNotMatch(bare.system[0].text, /PRIVATE_HOME_MARKER/);
    assert.match(bare.system[0].text, /# Case orders/);
    // compaction prompts too
    const comp = { sessionID: "ses_child", system: [{ type: "text", text: blocks[2] }] };
    await t.m.hooks["session.compaction"](comp);
    assert.doesNotMatch(comp.system[0].text, /PRIVATE_PARENT_MARKER/);
  } finally {
    await t.cleanup();
  }
});

test("setup never throws: a broken nebula-fx leaves one tool that says why", async () => {
  // nebula-fx crashes and the kit has no copy of the method list
  const t = await start({ sessions: SESSIONS }, { env: { FAKE_FX_BROKEN: "1" } });
  try {
    assert.deepEqual(t.m.tools.map((x) => x.name), ["unavailable"]);
    const out = await t.m.tool("unavailable").execute({}, callContext());
    assert.match(out.content[0].text, /nebula's case tools are not available: nebula-fx \(.*\) did not list its methods/);
    assert.match(out.content[0].text, /Segmentation fault/);
    assert.ok(warnings.some((w) => w.startsWith("[nebula] WARN ") && w.includes("only nebula_unavailable")));
    // the context still reaches the prompt, as a fallback that keeps the rules
    await t.m.hooks["session.prompt"]({ sessionID: "ses_child" });
    assert.match(t.m.entries[0].value, /^nebula could not give this case's context/);
    assert.match(t.m.entries[0].value, /never edit evidence\//);
  } finally {
    await t.cleanup();
  }
  // the kit's copy of the method list stands in
  const k = await start({ sessions: SESSIONS }, { methodsJson: true, env: { FAKE_FX_BROKEN: "1" } });
  try {
    assert.deepEqual(k.m.tools.map((x) => x.name), ["case_info"]);
    assert.ok(warnings.some((w) => w.includes("using the kit's copy of the method list")));
  } finally {
    await k.cleanup();
  }
  // NEBULA_FX names a program that is not there
  const n = await start({ sessions: SESSIONS }, { env: { NEBULA_FX: "/nonexistent/nebula-fx" } });
  try {
    assert.deepEqual(n.m.tools.map((x) => x.name), ["unavailable"]);
    const out = await n.m.tool("unavailable").execute({}, callContext());
    assert.match(out.content[0].text, /\/nonexistent\/nebula-fx was not found/);
  } finally {
    await n.cleanup();
  }
  // an opencode without some of the hooks, and one whose tool registry throws
  const h = await start({ sessions: SESSIONS, throwing: { permission: true, shell: true, transform: true } });
  try {
    assert.equal(h.m.tools.length, 0);
    assert.ok(warnings.some((w) => w.includes("registering nebula's tools failed")));
    assert.ok(warnings.some((w) => w.includes("the evaluate hook could not be registered")));
    assert.ok(h.m.hooks["session.prompt"], "the other hooks are still registered");
  } finally {
    await h.cleanup();
  }
});

test("outside a case folder the plugin does nothing", async () => {
  const top = mkdtempSync(path.join(os.tmpdir(), "nebula-plugin-test-"));
  try {
    cleanEnv();
    warnings.length = 0;
    const c = makeCase();
    const mod = await import(pathToFileURL(c.file).href);
    const m = mockCtx(top);
    assert.equal(await mod.default.setup(m.ctx), undefined);
    assert.equal(m.tools.length, 0);
    assert.equal(Object.keys(m.hooks).length, 0);
    assert.ok(warnings.some((w) => w.includes("is not inside a nebula case")));
    rmTree(c.top);
  } finally {
    rmTree(top);
  }
});

// HOME, TMPDIR and XDG_DATA_HOME of one test (the plugin reads them when it checks), put back after it
function withEnv(vars) {
  const saved = {};
  for (const k of Object.keys(vars)) saved[k] = process.env[k];
  Object.assign(process.env, vars);
  return () => {
    for (const [k, v] of Object.entries(saved))
      if (v === undefined) delete process.env[k];
      else process.env[k] = v;
  };
}

// A shell call as opencode 2.5.1 makes it: execute.before with the whole command (and its folder), then the permission
// check with the command in pieces (its scanner splits at ; && || and |)
function shellChecker(t, { agent = "forensic/web", sessionID = "ses_child" } = {}) {
  let n = 0;
  return async (command, { workdir = t.root, who = agent } = {}) => {
    const id = `call_s${++n}`;
    await t.m.hooks["tool.execute.before"]({ tool: "shell", sessionID, agent: who, id, messageID: "msg_s", input: { command, workdir } });
    const pieces = command.split(/\s*(?:;|&&|\|\||\|)\s*/).filter(Boolean);
    const e = { sessionID, agent: who, action: "shell", resources: pieces, source: { messageID: "msg_s", id }, effect: "allow" };
    await t.m.hooks["permission.evaluate"](e);
    return e;
  };
}

test("the shell screen reads a command as the shell does: quoted text, patterns, filters, programs and here-documents are not paths", async () => {
  const t = await start({ sessions: SESSIONS });
  const restore = withEnv({ ...homeVars(t.top), ...tmpVars(path.join(t.top, "tmp")) });
  try {
    const check = shellChecker(t);
    const home = fwd(t.top);
    // the commands the second lab's agents were wrongly stopped at (opencode 2.5.1, a real model)
    const lab = [
      `jq -r '.findings[] | select(.review_stale != null and .review_stale != false) | .id' findings.json; echo "---tasks---"; jq -r '.tasks[] | [.id, .role, .status, .title, (.result // ""), (.reason // "")] | @tsv' tasks.json; echo "---reports---"; ls -la reports 2>/dev/null || echo "no reports dir"`,
      `jq -r '.findings[] | select(.id >= "F-013") | "=== " + .id + " [" + .severity + "/" + .confidence + "] " + .category + "\n" + .summary + "\n"' findings.json`,
      `jq -r '.. | objects | select(.id? == "F-004") | .summary? // empty' reports/report-20261218-1553.json | head -20; echo "---"; grep -n "lume" reports/report-20261218-1553.neb | head -20`,
      `grep -n "apktool\\|never contacted\\|no runtime or device\\|test account\\|recording proxy\\|export unavailable" reports/report-20261218-1556.neb | cut -c1-180; echo "---json limitations keys---"; python3 - <<'PY'
import json
j=json.load(open('reports/report-20261218-1556.json'))
print(list(j['limitations'].keys()))
for k,v in j['limitations'].items():
    if isinstance(v,list) and k not in ('evidence','derived'):
        for it in v:
            s=json.dumps(it)
            if any(x in s.lower() for x in ('mitmdump','jadx','apktool','runtime','out-of-scope','opencode','export','recording')):
                print(k, ':', s[:300])
PY`,
      `grep -n "f8ea7861\\|3629aac4\\|a50bbb16\\|ce80eaf3\\|8332ccc1\\|2a2e68dd" reports/report-20261218-1558.neb; echo "rc=$?"; echo "---F-004 section---"; awk '/^### F-004 /{f=1} f&&/^### F-008 /{exit} f{print NR": "$0}' reports/report-20261218-1558.neb | cut -c1-300; echo "---F-023 section---"; awk '/^### F-023 /{f=1} f&&/^### F-008 /{exit} f{print NR": "$0}' reports/report-20261218-1558.neb | cut -c1-400`,
    ];
    const allowed = [
      ...lab,
      `cd derived/D-0010-dex-inspect && cat > dex_inspect.py <<'PYEOF'\nimport sys\nprint(open(sys.argv[1], 'rb').read(4))\nPYEOF\npython3 dex_inspect.py ../../evidence/app.apk`,
      `cat <<'EOF' > work/howto.txt\nnot run: ls ~/.config; find / -name jadx; nebula-fx call case.info\nEOF`,
      "echo 'nebula-fx call case.info is not run from here' > work/howto.txt",
      `echo "see ~/.config and $HOME in the docs"`,
      "grep -c 'sk_live' derived/strings.txt",
      "sed -n '/\\/home\\//p' work/paths.txt",
      "awk -F / '{print $NF}' work/paths.txt",
      "cut -d / -f 2 work/paths.txt",
      "rg -t js '/api/' derived/",
      "grep -rn -e '/etc/passwd' -e '/root/' derived/",
      "find . -path '/home/*' -name '*.so'",
      "jq --arg home ~ -r '.a' findings.json",
      `python3 - <<'PY'\nprint("mitmdump -r x; adb shell")\nPY`,
      `python3 -c "import json; print(json.load(open('findings.json'))['findings'][0]['id'])"`,
      "ls -la reports 2>/dev/null || echo 'no reports dir'",
      "printf '%s\\n' \"$HOME\" > /dev/null",
      "for f in derived/*/MANIFEST.sha256; do head -3 \"$f\"; done",
      "x=$(ls work | wc -l); echo $x",
      "ls work >/dev/null 2>&1 && echo ok",
      // a here-string is text on standard input, not a file
      'grep -c ssh <<< "$HOME/.ssh is where keys live"',
      "cat <<< '~/.ssh/id_rsa'",
      "echo \"a/b\" | tr / _",
      "sed -i 's#/home/u#~#g' work/paths.txt",
    ];
    for (const command of allowed) {
      const e = await check(command);
      assert.equal(e.effect, "allow", `${command}\n${e.message}`);
    }
    const blocked = [
      // the lab's real look outside the case (an SDK folder in the home folder)
      [`ls ${home}/Android/Sdk/build-tools/37.0.0/ | head -50; command -v dexdump; command -v apkanalyzer; ${home}/Android/Sdk/cmdline-tools/latest/bin/apkanalyzer --help 2>&1 | head -20`, /~\/Android\/Sdk\/build-tools\/37.0.0\/ is outside the case, in a home folder/],
      ["bash <<'EOF'\nls ~/.ssh\nEOF", /~\/.ssh is outside the case/],
      ["cat > work/x.txt <<EOF\n$(cat ~/.netrc)\nEOF", /~\/.netrc is outside the case/],
      ["x=$(ls ~/.aws)", /~\/.aws is outside the case/],
      ['bash <<< "ls ~/.ssh"', /~\/.ssh is outside the case/],
      ['read -r a <<< "$(cat ~/.netrc)"', /~\/.netrc is outside the case/],
      ["echo `ls ~/.gnupg`", /~\/.gnupg is outside the case/],
      ["f=~/.netrc; cat $f", /^Blocked by the case: ~\/.netrc is outside the case/],
      ["jq -n --rawfile k ~/.ssh/id_rsa '$k'", /~\/.ssh\/id_rsa is outside the case/],
      ["tar czf work/x.tgz ~/Documents", /~\/Documents is outside the case/],
      ["grep -r token /etc", /grep \/etc looks through folders outside the case/],
      ["ls / | head", /ls \/ looks through folders outside the case/],
      ['eval "cat ~/.bash_history"', /~\/.bash_history is outside the case/],
      ['for f in ~/.ssh/*; do cat "$f"; done', /~\/.ssh\/\* is outside the case/],
      ["find . -exec cat ~/.ssh/id_rsa \\;", /~\/.ssh\/id_rsa is outside the case/],
      ["sh -c 'cd /opt && ls'", /cd \/opt looks through folders outside the case/],
      ["cat < ~/.netrc", /~\/.netrc is outside the case/],
      [`node -e "require('fs').readFileSync('${home}/.npmrc')"`, /~\/.npmrc is outside the case/],
      ["perl -ne 'print' ~/.bash_history", /~\/.bash_history is outside the case/],
      ['ls "/opt"', /ls \/opt looks through folders outside the case/],
      ['rg token "$HOME/.config"', /\$HOME\/.config is outside the case/],
      ["echo hi > ~/x.txt", /~\/x.txt is outside the case/],
      ["sudo -u root ls /root", othersFolder("/root")],
      ["chmod -R 755 /", /chmod \/ looks through folders outside the case/],
      ['bash -lc "nebula-fx call case.info"', /nebula-fx is not run from the shell/],
      ["python3 -c 'print(1)'; mitmdump -w work/flows.mitm", /mitmdump aimed at the case's target/],
      ["echo ok | xargs -I{} curl -s https://app.example.com/{}", /curl aimed at the case's target/],
    ];
    for (const [command, why] of blocked) {
      const e = await check(command);
      assert.equal(e.effect, "deny", command);
      assert.match(e.message, why, command);
      assert.ok(!e.message.includes(t.top) && !e.message.includes(home), `the message names the home folder as ~: ${e.message}`);
    }
    // recorded with the whole command as the agent wrote it (opencode checked it in pieces), without the home folder
    const recs = await waitFor(() => (records(t.log).length >= blocked.length ? records(t.log) : null), "the blocked records");
    assert.equal(recs[0].command, blocked[0][0].split(home).join("~"));
    assert.match(recs[0].command, /; command -v dexdump; command -v apkanalyzer; ~\/Android/);
    assert.ok(recs.every((r) => !JSON.stringify(r).replace(JSON.stringify(r.env), "").includes(t.top)), "no record names the home folder");
  } finally {
    restore();
    await t.cleanup();
  }
});

test("a program the toolkit knows runs by its own path, with the case's files; its folder is not listed", async () => {
  const t = await start({ sessions: SESSIONS });
  const sdk = fwd(path.join(t.top, "Android", "Sdk"));
  const apkanalyzer = `${sdk}/cmdline-tools/latest/bin/apkanalyzer`;
  const aapt2 = `${sdk}/build-tools/37.0.0/aapt2`;
  for (const f of [apkanalyzer, aapt2, path.join(sdk, "build-tools", "37.0.0", "dexdump")]) {
    mkdirSync(path.dirname(f), { recursive: true });
    writeFileSync(f, "#!/bin/sh\n", { mode: 0o755 });
  }
  const tools = [
    { tool: "apkanalyzer", found: true, status: "ok", path: apkanalyzer },
    { tool: "aapt2", found: true, status: "ok", path: aapt2 },
    { tool: "jadx", found: false, status: "missing" },
  ];
  const restore = withEnv({ ...homeVars(t.top), ...tmpVars(path.join(t.top, "tmp")), FAKE_FX_TOOLS: JSON.stringify(tools) });
  try {
    const check = shellChecker(t);
    const allowed = [
      `${apkanalyzer} manifest print evidence/app.apk`,
      "~/Android/Sdk/cmdline-tools/latest/bin/apkanalyzer --help 2>&1 | head -20",
      "$HOME/Android/Sdk/build-tools/37.0.0/aapt2 dump badging evidence/app.apk",
      `timeout 120 ${aapt2} dump permissions ${fwd(path.join(t.root, "evidence", "app.apk"))} > work/perms.txt`,
      `command -v dexdump; ${apkanalyzer} --help 2>&1 | head -20`,
      `JAVA_OPTS=-Xmx2g sh ${apkanalyzer} apk summary evidence/app.apk`,
    ];
    for (const command of allowed) {
      const e = await check(command);
      assert.equal(e.effect, "allow", `${command}\n${e.message}`);
    }
    const blocked = [
      ["ls ~/Android/Sdk/build-tools/37.0.0/", /The toolkit already knows aapt2 there: run it by the path nebula_toolkit_doctor gives \(~\/Android\/Sdk\/build-tools\/37.0.0\/aapt2\)/],
      ["ls ~/Android/Sdk/cmdline-tools/latest/bin | head", /The toolkit already knows apkanalyzer there/],
      ["find ~/Android/Sdk -name dexdump", /~\/Android\/Sdk is outside the case/],
      [`${aapt2} dump badging ~/Downloads/other.apk`, /~\/Downloads\/other.apk is outside the case/],
      [`cat ${apkanalyzer}`, /~\/Android\/Sdk\/cmdline-tools\/latest\/bin\/apkanalyzer is outside the case/],
      ["~/Android/Sdk/build-tools/37.0.0/dexdump -d evidence/classes.dex", /dexdump is outside the case/],
    ];
    for (const [command, why] of blocked) {
      const e = await check(command);
      assert.equal(e.effect, "deny", command);
      assert.match(e.message, why, command);
    }
    // the toolkit is asked once (without versions: only where the programs are), never the user's configuration
    const asked = callsOf(t.log, "toolkit.doctor");
    assert.equal(asked.length, 1);
    assert.deepEqual(JSON.parse(asked[0].input), { versions: false });
  } finally {
    restore();
    await t.cleanup();
  }
});

test("a large tool result stays in the case: the agent gets its head and where the rest is, and custody its hash", async () => {
  const t = await start({ sessions: SESSIONS });
  try {
    const after = t.m.hooks["tool.execute.after"];
    const base = { sessionID: "ses_child", agent: "forensic/web", messageID: "msg_r", status: "completed" };
    const big = JSON.stringify({ entries: Array.from({ length: 3000 }, (_, i) => ({ seq: i, action: "derived.begun", by: "web" })) }, null, 2);
    assert.ok(big.length > 100 * 1024);
    const e1 = { ...base, id: "call_big", tool: "nebula_case_custody", input: {}, result: { content: [{ type: "text", text: big }] } };
    await after(e1);
    const text = e1.result.content[0].text;
    assert.equal(e1.result.content.length, 1);
    assert.ok(Buffer.byteLength(text) < 20 * 1024, `${text.length}`);
    assert.ok(big.startsWith(text.split("\n\n[nebula:")[0]), "the head of the result");
    const m = /The whole result is kept in the case at (\.nebula\/results\/\d{8}T\d{6}Z-nebula_case_custody-call_big\.json): read it with the read tool \(offset and limit\) or search it with grep; a narrower call/.exec(text);
    assert.ok(m, text.slice(-400));
    assert.match(text, /\[nebula: this result is \d+ KiB in \d+ lines, more than a tool result carries; shown: lines 1-\d+\./);
    const file = path.join(t.root, m[1]);
    assert.equal(e1.result.metadata.truncated, true, "opencode does not cut it again (nor save it in its data folder)");
    assert.equal(e1.result.metadata.outputPath, file);
    assert.equal(readFileSync(file, "utf8"), big);
    if (process.platform !== "win32") {
      // owner-only (Windows has no such mode bits: the profile folder's access rules apply)
      assert.equal(statSync(file).mode & 0o777, 0o600);
      assert.equal(statSync(path.dirname(file)).mode & 0o777, 0o700);
    }
    const rec = await waitFor(() => records(t.log).find((r) => r.kind === "result"), "the result record");
    assert.deepEqual(
      { tool: rec.tool, path: rec.path, details: rec.details },
      { tool: "nebula_case_custody", path: m[1], details: { bytes: Buffer.byteLength(big), lines: big.split("\n").length, sha256: createHash("sha256").update(big).digest("hex") } },
    );
    assert.equal(rec.env.NEBULA_TOOL_CALL, "call_big");

    // within the limits: marked whole, so that opencode never cuts it into its own data folder
    const e2 = { ...base, id: "call_small", tool: "read", input: { path: "notes/a.md" }, result: { content: [{ type: "text", text: "short" }], metadata: { preview: "x" } } };
    await after(e2);
    assert.deepEqual(e2.result, { content: [{ type: "text", text: "short" }], metadata: { preview: "x", truncated: false } });
    // a tool that cut its result itself is left alone
    const own = { content: [{ type: "text", text: big }], metadata: { truncated: true } };
    const e3 = { ...base, id: "call_cut", tool: "read", input: {}, result: own };
    await after(e3);
    assert.equal(e3.result, own);
    // over the line limit (short lines), as text; other parts of the result stay
    const lines = Array.from({ length: 2500 }, (_, i) => `line ${i}`).join("\n");
    const image = { type: "file", mime: "image/png", url: "data:image/png;base64,AAAA" };
    const e4 = { ...base, id: "call_web", tool: "webfetch", input: { url: "https://docs.python.org/3/" }, result: { content: [{ type: "text", text: lines }, image] } };
    await after(e4);
    assert.match(e4.result.content[0].text, /^line 0\nline 1\n[\s\S]*\[nebula: this result is \d+ KiB in 2500 lines[\s\S]*at \.nebula\/results\/\d{8}T\d{6}Z-webfetch-call_web\.txt: read it with the read tool \(offset and limit\) or search it with grep\.\]$/);
    assert.deepEqual(e4.result.content[1], image);
    // long lines (a timeline with long descriptions) are cut in the head, so that it shows more than one of them
    const long = JSON.stringify([1, 2, 3, 4].map((i) => ({ id: `V-000${i}`, description: `${i} ${"x".repeat(25000)}` })), null, 2);
    const e8 = { ...base, id: "call_tl", tool: "nebula_timeline_list", input: {}, result: { content: [{ type: "text", text: long }] } };
    await after(e8);
    const head8 = e8.result.content[0].text;
    assert.match(head8, /shown: lines 1-\d+, long lines cut at 2000 characters\. The whole result/);
    for (const id of ["V-0001", "V-0002", "V-0003", "V-0004"]) assert.ok(head8.includes(id), id);
    assert.ok(head8.includes(`"description": "1 ${"x".repeat(1900)}`) && head8.includes("x [...]"));
    // a failed call is left alone
    const e5 = { ...base, id: "call_err", tool: "nebula_case_custody", status: "error", error: { message: "x" }, input: {} };
    await after(e5);
    assert.equal(e5.result, undefined);

    // the shell: the whole output opencode's shell saved in its data folder is copied into the case; the result names
    // the copy
    const dataOut = path.join(t.top, "data", "opencode", "shell", "proj1", "sh_0001.out");
    mkdirSync(path.dirname(dataOut), { recursive: true });
    const whole = Array.from({ length: 30000 }, (_, i) => String(i + 1)).join("\n") + "\n";
    writeFileSync(dataOut, whole);
    const note = `1\n2\n[lines 1001-29000 of 30000 cut (155 KB); full output saved to ${dataOut}]`;
    const e6 = {
      ...base,
      id: "call_seq",
      tool: "shell",
      input: { command: "seq 30000", description: "count" },
      result: { content: [{ type: "text", text: note }], metadata: { status: "completed", truncated: true, exit: 0 }, output: { exitCode: 0, fullOutputPath: dataOut, output: note } },
    };
    await after(e6);
    const shown = e6.result.content[0].text;
    const copy = /full output saved to (\.nebula\/results\/\d{8}T\d{6}Z-shell-call_seq\.out)\]$/.exec(shown);
    assert.ok(copy, shown);
    assert.ok(!shown.includes(dataOut) && !e6.result.output.output.includes(dataOut));
    assert.equal(e6.result.output.fullOutputPath, path.join(t.root, copy[1]));
    assert.equal(readFileSync(path.join(t.root, copy[1]), "utf8"), whole);
    if (process.platform !== "win32") assert.equal(statSync(path.join(t.root, copy[1])).mode & 0o777, 0o600);   // no mode bits on Windows
    assert.equal(e6.result.metadata.exit, 0);
    const kept = await waitFor(() => records(t.log).find((r) => r.kind === "result" && r.tool === "shell"), "the shell result record");
    assert.deepEqual(kept.details, { bytes: Buffer.byteLength(whole), sha256: createHash("sha256").update(whole).digest("hex") });
    assert.equal(kept.path, copy[1]);
    // a short shell output (nothing saved) is left as it is
    const e7 = { ...base, id: "call_ls", tool: "shell", input: { command: "ls" }, result: { content: [{ type: "text", text: "a\n" }], metadata: { truncated: false, exit: 0 }, output: { exitCode: 0, output: "a\n" } } };
    const before7 = JSON.stringify(e7.result);
    await after(e7);
    assert.equal(JSON.stringify(e7.result), before7);
    assert.deepEqual(readdirSync(path.join(t.root, ".nebula", "results")).length, 4);
  } finally {
    await t.cleanup();
  }
});

test("an agent writes into the open derived artifact its role began, and nowhere else in derived/", async () => {
  const t = await start({ sessions: SESSIONS });
  const folder = (id, kind) => path.join(t.root, "derived", `${id}-${kind}`);
  const items = {
    "D-0001": { id: "D-0001", kind: "tshark", status: "open", begun_by: "web", path: folder("D-0001", "tshark") },
    "D-0002": { id: "D-0002", kind: "apk", status: "sealed", begun_by: "web", path: folder("D-0002", "apk") },
    "D-0003": { id: "D-0003", kind: "notes", status: "open", begun_by: "mobile-static", path: folder("D-0003", "notes") },
    "D-0004": { id: "D-0004", kind: "script", status: "sealed", failed: true, begun_by: "web", path: folder("D-0004", "script") },
    "D-0005": { id: "D-0005", kind: "pcap", status: "open", begun_by: "web", begun_session: "ses_other", path: folder("D-0005", "pcap") },
  };
  for (const d of Object.values(items)) mkdirSync(d.path, { recursive: true });
  symlinkSync(path.join(t.root, "notes"), path.join(folder("D-0001", "tshark"), "out"));
  const restore = withEnv({ ...homeVars(t.top), FAKE_FX_DERIVED: JSON.stringify(items) });
  try {
    const evaluate = t.m.hooks["permission.evaluate"];
    let n = 0;
    // edit resources are relative to opencode's folder (here work/deep in the case)
    const rel = (p) => path.relative(path.join(t.root, "work", "deep"), path.join(t.root, p));
    const edit = async (files, { agent = "forensic/web", sessionID = "ses_child", effect = "ask" } = {}) => {
      const e = { sessionID, agent, action: "edit", resources: files.map(rel), metadata: {}, source: { messageID: "msg_e", id: `call_e${++n}` }, effect };
      await evaluate(e);
      return e;
    };
    for (const files of [["derived/D-0001-tshark/conv.txt"], ["derived/D-0001-tshark/sub/deeper/x.json"], ["derived/D-0001-tshark/a.txt", "derived/D-0001-tshark/b.txt"]]) {
      const e = await edit(files);
      assert.equal(e.effect, "allow", `${files}: ${e.message}`);
    }
    const denied = [
      [["derived/D-0002-apk/AndroidManifest.xml"], /D-0002 is sealed: a sealed or failed artifact never changes/],
      [["derived/D-0004-script/out.txt"], /D-0004 is failed/],
      [["derived/D-0003-notes/x.md"], /D-0003 was begun by mobile-static, not by the web role: write only into an artifact you began \(derived_begin\), and ask the lead about this one/],
      [["derived/D-0005-pcap/x.md"], /D-0005 was begun in another web session/],
      [["derived/D-0001-tshark/derived.json"], /derived\/D-0001-tshark\/derived.json is the artifact's own record/],
      [["derived/D-0001-tshark/MANIFEST.sha256"], /the artifact's own record/],
      [["derived/loose.txt"], /derived\/loose.txt is not in an artifact's folder/],
      [["derived/D-0009-gone/x.txt"], /nebula could not say whether D-0009 is open \(no derived artifact D-0009 in this case\)/],
      [["derived/D-0001-tshark/out/planted.md"], /derived\/D-0001-tshark\/out\/planted.md leads out of the artifact's folder \(a link\)/],
      [["derived/D-0001-tshark/ok.txt", "derived/D-0002-apk/x.txt"], /D-0002 is sealed/],
    ];
    for (const [files, why] of denied) {
      const e = await edit(files);
      assert.equal(e.effect, "deny", `${files}`);
      assert.match(e.message, /^Blocked by the case: /);
      assert.match(e.message, why, `${files}`);
      assert.ok(!e.message.includes(t.top), e.message);
    }
    // an agent without a role, and the lead, write into no artifact (the lead is told to ask the examiner)
    assert.match((await edit(["derived/D-0001-tshark/x.txt"], { agent: "build", sessionID: "ses_plain" })).message, /not by this agent/);
    assert.match((await edit(["derived/D-0001-tshark/x.txt"], { agent: "forensic/lead", sessionID: "ses_root" })).message, /not by the lead role: .* ask the examiner/);
    // what opencode already decided, and edits outside derived/, are not this check's
    for (const [files, effect] of [[["derived/D-0001-tshark/x.txt"], "deny"], [["notes/a.md"], "allow"], [["notes/a.md"], "ask"], [["work/x"], "ask"]]) {
      const e = await edit(files, { effect });
      assert.equal(e.effect, effect, `${files} ${effect}`);
      assert.equal(e.message, undefined);
    }
    assert.ok(!existsSync(path.join(t.root, "notes", "planted.md")));
    // each refusal recorded, with the file relative to the case
    const recs = await waitFor(() => (records(t.log).length >= denied.length + 2 ? records(t.log) : null), "the blocked edits");
    assert.ok(recs.every((r) => r.kind === "blocked" && r.tool === "edit" && r.path.startsWith("derived/")), JSON.stringify(recs.map((r) => r.path)));
    assert.equal(recs[0].path, "derived/D-0002-apk/AndroidManifest.xml");
    // nebula says whether each artifact is open, once per check
    assert.ok(callsOf(t.log, "derived.get").every((c) => /^\{"id":"D-\d{4}"\}$/.test(c.input)));
  } finally {
    restore();
    await t.cleanup();
  }
});

test("opencode's own copies of tool results (its data folder) are not read in the case", async () => {
  const t = await start({ sessions: SESSIONS });
  const data = path.join(t.top, "data");
  const restore = withEnv({ ...homeVars(t.top), XDG_DATA_HOME: data });
  try {
    const evaluate = t.m.hooks["permission.evaluate"];
    const e = { sessionID: "ses_child", agent: "forensic/web", action: "external_directory", resources: [path.join(data, "opencode", "tool-output", "*")], source: { messageID: "m", id: "c1" }, effect: "ask" };
    await evaluate(e);
    assert.equal(e.effect, "deny");
    assert.match(e.message, /^Blocked by the case: ~\/data\/opencode\/tool-output\/\* is opencode's own copy of tool results, outside the case: a large result is kept in the case under \.nebula\/results\//);
    const other = { ...e, resources: ["/etc/*"], effect: "ask", message: undefined };
    await evaluate(other);
    assert.equal(other.effect, "ask");
    const rec = await waitFor(() => records(t.log).find((r) => r.kind === "blocked"), "the record");
    assert.equal(rec.tool, "external_directory");
    assert.equal(rec.path, "~/data/opencode/tool-output/*");
  } finally {
    restore();
    await t.cleanup();
  }
});

test("teardown stops the event stream", async () => {
  const t = await start({ sessions: SESSIONS });
  assert.equal(typeof t.dispose, "function");
  const done = t.dispose();
  t.m.bus.push({ type: "session.created", data: { sessionID: "ses_late", parentID: "ses_root", agent: "forensic/web" } });
  await sleep(300);
  assert.equal(records(t.log).length, 0);
  await done;
  rmTree(t.top);
});

after(() => {
  console.warn = realWarn;
  cleanEnv();
});
