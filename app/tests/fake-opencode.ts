// A stand-in for `opencode serve` (the v2 API nebula uses), for end-to-end tests, screenshots and benchmarks: sessions,
// the event stream, prompts answered by a script (reasoning, tool calls, streamed text, a permission request), the
// diff of what an agent changed, skills, models, and generate. Like a real agent it calls nebula's MCP tools (the URL
// nebula gives it) to post live entries and catalog entries.
//   bun tests/fake-opencode.ts --port 4999 [--speed 1] [--password pw]
import { model, picture, sound } from './make-media';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

import { fileURLToPath } from 'node:url';

type Json = Record<string, any>;

const arg = (n: string, d: string) => {
  const i = process.argv.indexOf(n);
  return i > 0 ? process.argv[i + 1] : d;
};
const PORT = Number(arg('--port', '4999'));
const SPEED = Number(arg('--speed', '1'));
const PASSWORD = arg('--password', '');

let seq = 0;
const id = (p: string) => `${p}_${Date.now().toString(36)}${(seq++).toString(36).padStart(4, '0')}${Math.random().toString(36).slice(2, 8)}`;
const now = () => Date.now();
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms / SPEED));

interface Session {
  id: string;
  title: string;
  model: Json | null;
  metadata: Json;
  directory: string;
  messages: Json[];
  inbox: Json[];
  instructions: Record<string, string>;
  running: boolean;
  interrupted: boolean;
  /** a command it waits for: lets it go on in the background */
  release?: (() => void) | null;
  form?: { id: string; resolve: (v: unknown) => void } | null;
  permission: { id: string; resolve: (d: string) => void } | null;
  rules?: Json[];
  diff: Json[];
  turns: number;
  parentID?: string;
  created?: number;
  archived?: boolean;
}

const sessions = new Map<string, Session>();
// opencode's commands: its own and one of the folder's
const commands = [
  { name: 'review', description: 'review changes [commit|branch|pr], defaults to uncommitted', template: 'Review the uncommitted changes. $ARGUMENTS' },
  { name: 'nreview', description: 'Review a file the nebula way', template: 'Review $ARGUMENTS carefully, the way the case asks.' },
];
let mcpUrl = '';
const streams = new Set<ReadableStreamDefaultController<Uint8Array>>();
const enc = new TextEncoder();

function emit(type: string, data: Json) {
  const line = enc.encode(`event: message\ndata: ${JSON.stringify({ type, data })}\n\n`);
  for (const s of streams) {
    try {
      s.enqueue(line);
    } catch {
      streams.delete(s);
    }
  }
}

const models = [
  { id: 'deepseek-v4.1-flash-free', modelID: 'deepseek-v4.1-flash-free', providerID: 'opencode', name: 'DeepSeek V4.1 Flash', enabled: true, cost: [{ input: 0, output: 0 }], limit: { context: 128000, output: 8192 }, capabilities: { tools: true, input: ['text', 'image'], output: ['text'] }, variants: [{ id: 'low', settings: {} }, { id: 'high', settings: {} }, { id: 'max', settings: {} }] },
  { id: 'big-pickle', modelID: 'big-pickle', providerID: 'opencode', name: 'Big Pickle', enabled: true, cost: [{ input: 0, output: 0 }], limit: { context: 200000, output: 16000 }, capabilities: { tools: true, input: ['text'], output: ['text'] } },
  { id: 'claude-sonnet-5-5', modelID: 'claude-sonnet-5-5', providerID: 'anthropic', name: 'Claude Sonnet 5.5', enabled: true, cost: [{ input: 3, output: 15 }], limit: { context: 1000000, output: 64000 } },
  { id: 'qwen3.8-27b', modelID: 'qwen3.8-27b', providerID: 'lmstudio', name: 'Qwen3.8 27B (local)', enabled: true, cost: [{ input: 0, output: 0 }], limit: { context: 131072, output: 8192 } },
];
// what opencode keeps about providers: keys and sign-ins, the person's global configuration, and MCP servers
const CONFIG = arg('--config', '') || join(mkdtempSync(join(tmpdir(), 'fake-opencode-')), 'opencode');
mkdirSync(CONFIG, { recursive: true });
const credentials: { id: string; integration: string; label: string }[] = [];
const deepseek = { id: 'deepseek-flash', modelID: 'deepseek-flash', providerID: 'deepseek', name: 'DeepSeek Flash', enabled: true, cost: [{ input: 0.15, output: 0.6, cache: { read: 0.003, write: 0 } }], limit: { context: 1048576, output: 393216 }, capabilities: { tools: true, input: ['text', 'image'], output: ['text'] }, variants: [{ id: 'low' }, { id: 'high' }] };
const integrations: Json[] = [
  { id: 'deepseek', name: 'DeepSeek', methods: [{ type: 'key' }, { type: 'env', names: ['DEEPSEEK_API_KEY'] }] },
  { id: 'litellm', name: 'LiteLLM', methods: [{ type: 'key', label: 'LiteLLM API key', form: [{ key: 'baseURL', title: 'LiteLLM proxy URL', required: true, type: 'string', placeholder: 'e.g. http://localhost:4000' }] }] },
  { id: 'xai', name: 'xAI', methods: [{ type: 'key' }, { id: 'device', type: 'oauth', label: 'SuperGrok Subscription' }] },
  { id: 'opencode', name: 'OpenCode', methods: [{ type: 'key', label: 'API key (service account)' }] },
  { id: 'anthropic', name: 'Anthropic', methods: [{ type: 'key' }] },
];
const attempts = new Map<string, { integration: string; polls: number }>();
const servers = new Map<string, Json>();
function custom(): Json {
  const f = ['opencode.jsonc', 'opencode.json'].map((n) => join(CONFIG, n)).find(existsSync);
  try {
    return f ? (JSON.parse(readFileSync(f, 'utf8').replace(/^\s*\/\/.*$/gm, '')).providers ?? {}) : {};
  } catch {
    return {};
  }
}
const chatModels = () => [
  ...models,
  ...(credentials.some((c) => c.integration === 'deepseek') ? [deepseek] : []),
  ...Object.entries(custom()).flatMap(([providerID, p]) => Object.entries((p as Json).models ?? {}).map(([mid, x]) => ({ id: mid, modelID: mid, providerID, name: (x as Json).name ?? mid, enabled: true, cost: [], limit: (x as Json).limit ?? { context: 0, output: 0 }, capabilities: (x as Json).capabilities, variants: [] }))),
];
const integration = (i: Json) => ({ ...i, connections: credentials.filter((c) => c.integration === i.id).map((c) => ({ type: 'credential', id: c.id, label: c.label, method: 'key' })) });
function connected(i: string) {
  const name = integrations.find((x) => x.id === i)?.name ?? i;
  credentials.push({ id: id('cred'), integration: i, label: name });
  for (const [, m] of servers) if (m.integrationID === i) m.status = { status: 'connected' };
  emit('integration.updated', {});
  emit('model.updated', {});
}

const skills = [
  { id: 'frida', name: 'frida', description: 'Observe an Android app at runtime with Frida: hooks, traces, no bypasses', path: '/skills/frida/SKILL.md', content: '' },
  { id: 'proxy', name: 'proxy', description: 'Capture and compare HTTP traffic through mitmproxy', path: '/skills/proxy/SKILL.md', content: '' },
  { id: 'ghidra', name: 'ghidra', description: 'Decompile native libraries headlessly and read the result', path: '/skills/ghidra/SKILL.md', content: '' },
  { id: 'grafana', name: 'grafana', description: "Read a Grafana dashboard's panels and alert state", path: '/skills/grafana/SKILL.md', content: '' },
  { id: 'gitlab', name: 'gitlab', description: 'Open merge requests and follow pipelines on GitLab', path: '/skills/gitlab/SKILL.md', content: '' },
];

async function mcp(session: string, name: string, args: Json): Promise<string | undefined> {
  if (!mcpUrl) return;
  try {
    const r = await fetch(mcpUrl, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ jsonrpc: '2.0', id: ++seq, method: 'tools/call', params: { name, arguments: args, _meta: { 'ai.opencode/sessionID': session } } }),
    });
    return ((await r.json()) as Json).result?.content?.[0]?.text;
  } catch {
    // nebula is gone: the script goes on
  }
}

// What an agent does with a prompt: chosen by the words of its goal and of the message
function script(s: Session, text: string) {
  const goal = (s.instructions['nebula-goal'] ?? '').toLowerCase() + ' ' + text.toLowerCase();
  if (/native|libsession|ghidra|biblioteca|hmac/.test(goal)) return 'native';
  if (/load|carga|grafana|production|produção|measure/.test(goal)) return 'load';
  return 'login';
}

const SCRIPTS: Record<string, { live: [string, string][]; tool: [string, Json, string]; answer: string; catalog: [string, string, Json][]; diff?: Json }> = {
  login: {
    live: [
      ['Comparing the refresh request of the app with the scraper\'s', 'trying'],
      ['Refresh without x-device-sig returns 401 with an empty body', 'failed'],
    ],
    tool: ['bash', { command: 'rg -n "x-device-sig" captures/refresh-app.har captures/refresh-scraper.har' }, 'captures/refresh-app.har:412:        "name": "x-device-sig",\ncaptures/refresh-app.har:413:        "value": "9c41b0e2…e07a"'],
    answer:
      'The scraper\'s refresh fails because it never sends **`x-device-sig`**. The app adds it to every `POST /auth/refresh`; without it the API answers `401` with an empty body.\n\n- The value changes per installation, not per request\n- It is computed in `libsession.so` (`Java_com_lume_Session_sign`)\n\n```http\nPOST /auth/refresh HTTP/2\nx-device-sig: 9c41b0e2…e07a\n```\n\nShould **B** find how the value is derived, or should I try to reproduce it here?',
    catalog: [
      ['route', 'login', { method: 'POST', path: '/auth/login', order: 1, requires: 'username, password, device_id', status: 200 }],
      ['route', 'me', { method: 'GET', path: '/v2/me', order: 2, requires: 'access_token', status: 200 }],
      ['route', 'feed', { method: 'GET', path: '/v2/feed', order: 3, requires: 'access_token', status: 200 }],
      ['route', 'refresh', { method: 'POST', path: '/auth/refresh', order: 4, requires: 'session_id + x-device-sig', status: 401 }],
      ['credential', 'test-account', { value: 'lume.tester+04@example.com', where: 'login form', role: 'tester' }],
      ['credential', 'session_id', { value: 's%3A9f2c7d1e0a8b4c6f2e9d3a1b5c7e41ab', where: 'cookie', expires: 'in 7 days' }],
      ['token', 'access_token', { value: 'eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiJ1XzQ4MjEzIiwic2NvcGUiOiJmZWVkIHByb2ZpbGUiLCJkaWQiOiJhODFmLTMzYzAiLCJpYXQiOjE3OTc2NjQwMDAsImV4cCI6MTc5NzY2NDYwMH0.c2lnbmF0dXJl', where: 'Authorization: Bearer', expires: '10 minutes after login' }],
      ['request', '1201', { method: 'POST', path: '/auth/refresh', status: 200, latency_ms: 88, source: 'app', analyzed: true, time: '14:22:07', headers: { 'user-agent': 'Lume/4.2 (Android 14)', authorization: 'Bearer eyJhbGciOi…', 'x-app-version': '4.2.1', 'x-device-sig': '9c41b0e2…e07a', cookie: 'session_id=s%3A9f2c…41ab' }, body: '{"grant":"refresh"}' }],
      ['request', '1203', { method: 'POST', path: '/auth/refresh', status: 401, latency_ms: 41, source: 'scraper', analyzed: true, note: 'missing x-device-sig', time: '14:22:31', headers: { 'user-agent': 'Lume/4.2 (Android 14)', authorization: 'Bearer eyJhbGciOi…', 'x-app-version': '4.2.1', cookie: 'session_id=s%3A9f2c…41ab' }, body: '{"grant":"refresh"}' }],
      ['request', '1204', { method: 'GET', path: '/v2/feed?cursor=…', status: 401, latency_ms: 39, source: 'scraper', time: '14:22:32', headers: { 'user-agent': 'Lume/4.2 (Android 14)', authorization: 'Bearer eyJhbGciOi…' } }],
      ['request', '1206', { method: 'POST', path: '/v2/telemetry', status: 204, latency_ms: 52, source: 'app' }],
      ['hypothesis', 'missing-header', { text: 'The 401 comes from the missing x-device-sig header', state: 'confirmed', evidence: 'requests 1201 and 1203' }],
      ['hypothesis', 'rate-limit', { text: 'The 401 is a rate limit per IP', state: 'rejected' }],
    ],
    diff: { file: 'scraper/session.py', patch: '@@ -40,6 +40,7 @@ class Session:\n     def refresh(self):\n-        headers = self.base_headers()\n+        headers = self.base_headers()\n+        headers["x-device-sig"] = self.device_sig()\n         r = self.post("/auth/refresh", headers=headers)\n         r.raise_for_status()\n         return r.json()["token"]\n', additions: 2, deletions: 1, status: 'modified' },
  },
  native: {
    live: [
      ['Looking for where x-device-sig is built in libsession.so', 'trying'],
      ['Found Java_com_lume_Session_sign: an HMAC-SHA256', 'ok'],
      ['Following the key derivation from ANDROID_ID', 'trying'],
    ],
    tool: ['bash', { command: 'rizin -qc "izz~device-sig; afl~sign" lib/arm64-v8a/libsession.so' }, '0x0003a8f0  "x-device-sig"\n0x00012c40    48 860  sym.Java_com_lume_Session_sign'],
    answer:
      'The signature is an **HMAC-SHA256** over `device_id + timestamp`. The key is derived from `ANDROID_ID` and a 32-byte constant in `.rodata`:\n\n```c\nkey = sha256(android_id || CONST);\nsig = hmac_sha256(key, device_id || ts);\n```\n\nI am checking the derivation on the emulator before I call it confirmed.',
    catalog: [
      ['protection', 'request-signing', { what: 'x-device-sig on refresh', how: 'HMAC-SHA256(key, device_id + ts)', where: 'libsession.so', state: 'understood' }],
      ['protection', 'certificate-pinning', { what: 'OkHttp CertificatePinner', where: 'com.lume.net.Client', state: 'identified' }],
      ['protection', 'emulator-detection', { what: 'reads ro.kernel.qemu', where: 'com.lume.guard.Env', state: 'identified' }],
      ['crypto', 'x-device-sig', { what: 'refresh signature', algorithm: 'HMAC-SHA256', key: 'sha256(ANDROID_ID + CONST)', where: 'Java_com_lume_Session_sign', state: 'understood' }],
      ['hypothesis', 'key-from-android-id', { text: 'The HMAC key derives only from ANDROID_ID', state: 'open' }],
    ],
    diff: { file: 'notes/sign.md', patch: '@@ -1,3 +1,5 @@\n # x-device-sig\n-origin unknown\n+HMAC-SHA256(key, device_id + ts)\n+key = sha256(ANDROID_ID + CONST)\n+Checked on the emulator: pending\n', additions: 3, deletions: 1, status: 'modified' },
  },
  load: {
    live: [
      ['Running the 15-minute load test through the proxy', 'trying'],
      ['Success at 100% until minute 10, then 62%', 'failed'],
    ],
    tool: ['bash', { command: 'k6 run --duration 15m --vus 20 load/refresh.js' }, 'checks.........................: 81.04% ✓ 4052 ✗ 948\nhttp_req_duration..............: p(50)=143ms p(95)=412ms'],
    answer:
      'The local load test confirms it: success stays at **100%** until the token expires at minute 10, then drops to **62%**. Every failure is a `401` on `/auth/refresh`.\n\n| window | success | p50 |\n|---|---|---|\n| 0–10 min | 100% | 143 ms |\n| 10–15 min | 62% | 41 ms |\n\nI will run it again once **A** fixes the refresh.',
    catalog: [
      ['measurement', 'load-01', { name: 'Success rate · load test 01, without the header', unit: '%', x_unit: 'min', where: 'local', summary: '500 req over 15 min, 20 VUs, through the proxy', series: { success: [[0, 100], [2, 100], [4, 100], [6, 100], [8, 100], [10, 99], [11, 70], [12, 63], [13, 62], [14, 61], [15, 62]] } }],
      ['measurement', 'latency-01', { name: 'Latency · load test 01', unit: 'ms', x_unit: 'min', where: 'local', series: { p50: [[0, 140], [3, 146], [6, 139], [9, 144], [10, 120], [11, 45], [13, 41], [15, 40]], p95: [[0, 380], [3, 410], [6, 398], [9, 405], [10, 300], [11, 90], [13, 88], [15, 86]] } }],
      ['hypothesis', 'fix-restores', { text: 'With the header, success stays at 100% for 15 minutes', state: 'open' }],
    ],
  },
};

// Two subagents, as opencode 2.6 runs them: the parent calls the subagent tool twice, each call starts a child session
// that works in the background, opencode's job events say when each one runs and ends, and each result comes back to
// the parent as a background-result message, which starts its next turn.
async function runSubagents(s: Session) {
  s.running = true;
  s.turns++;
  const sid = s.id;
  emit('session.execution.started', { sessionID: sid });
  const msg = id('msg');
  const started = now();
  const content: Json[] = [];
  emit('session.step.started', { sessionID: sid, assistantMessageID: msg, agent: 'build', model: s.model ?? models[0] });
  const kids: [Session, string][] = [];
  for (const description of ['Find the signing key', 'Capture the app refresh']) {
    const call = id('call');
    const input = { agent: 'general', description, prompt: `${description}, then report what you found in one line.` };
    emit('session.tool.input.started', { sessionID: sid, assistantMessageID: msg, id: call, name: 'subagent' });
    emit('session.tool.called', { sessionID: sid, assistantMessageID: msg, id: call, input, executed: false });
    const kid: Session = { id: id('ses'), title: description, model: s.model, metadata: {}, directory: s.directory, messages: [], inbox: [], instructions: {}, running: true, interrupted: false, permission: null, diff: [], turns: 1, parentID: sid };
    sessions.set(kid.id, kid);
    emit('session.created', { sessionID: kid.id, parentID: sid, title: description, agent: 'general', model: s.model ?? { id: models[0].id, providerID: 'opencode' } });
    const out = `The subagent is working in the background (sessionID: ${kid.id}). You will receive a <background-result kind="subagent"> message when it goes idle.`;
    emit('session.tool.success', { sessionID: sid, assistantMessageID: msg, id: call, content: [{ type: 'text', text: out }] });
    content.push({ type: 'tool', id: call, name: 'subagent', state: { status: 'completed', input, content: [{ type: 'text', text: out }] }, time: { created: now(), completed: now() } });
    emit('experimental.job.updated', { info: { kind: 'subagent', id: kid.id, sessionID: sid, status: 'running', title: description, time: { started: now() }, childSessionID: kid.id, agent: 'General', description } });
    kids.push([kid, description]);
  }
  const launched = 'I launched two subagents: one looks for the signing key, the other captures the app refresh. I will tell you what they find.';
  emit('session.text.started', { sessionID: sid, assistantMessageID: msg, ordinal: 1 });
  emit('session.text.ended', { sessionID: sid, assistantMessageID: msg, ordinal: 1, text: launched });
  content.push({ type: 'text', text: launched });
  finish(s, msg, content, started, false);

  await Promise.all(
    kids.map(async ([kid, description], i) => {
      const prompt = `You are a subagent spawned by another session.\n${description}, then report what you found in one line.`;
      const inbox = id('msg');
      emit('session.inbox.enqueued', { sessionID: kid.id, inboxID: inbox, item: { type: 'user', payload: { text: prompt }, delivery: 'steer' } });
      emit('session.inbox.delivered', { sessionID: kid.id, inboxID: inbox });
      kid.messages.push({ id: inbox, type: 'user', time: { created: now() }, text: prompt });
      emit('session.execution.started', { sessionID: kid.id });
      const kmsg = id('msg');
      const kstart = now();
      emit('session.step.started', { sessionID: kid.id, assistantMessageID: kmsg, agent: 'general', model: s.model ?? models[0] });
      await sleep(600 + i * 500);
      const call = id('call');
      const cmd = i === 0 ? 'rizin -qc "afl~sign" lib/arm64-v8a/libsession.so' : 'mitmdump -nr captures/refresh-app.flow';
      emit('session.tool.input.started', { sessionID: kid.id, assistantMessageID: kmsg, id: call, name: 'bash' });
      emit('session.tool.called', { sessionID: kid.id, assistantMessageID: kmsg, id: call, input: { command: cmd }, executed: true });
      await sleep(400);
      emit('session.tool.success', { sessionID: kid.id, assistantMessageID: kmsg, id: call, content: [{ type: 'text', text: 'ok' }] });
      const answer = i === 0 ? 'The key is sha256(ANDROID_ID + a constant in .rodata).' : 'The app sends x-device-sig on every refresh.';
      emit('session.text.started', { sessionID: kid.id, assistantMessageID: kmsg, ordinal: 1 });
      emit('session.text.ended', { sessionID: kid.id, assistantMessageID: kmsg, ordinal: 1, text: answer });
      const tokens = { input: 3000, output: 40, reasoning: 0, cache: { read: 0, write: 0 } };
      emit('session.step.ended', { sessionID: kid.id, assistantMessageID: kmsg, finish: 'stop', cost: 0, tokens });
      kid.messages.push({ id: kmsg, type: 'assistant', time: { created: kstart, completed: now() }, agent: 'general', content: [{ type: 'tool', id: call, name: 'bash', state: { status: 'completed', input: { command: cmd }, content: [{ type: 'text', text: 'ok' }] } }, { type: 'text', text: answer }], tokens });
      emit('session.execution.succeeded', { sessionID: kid.id });
      kid.running = false;
      emit('experimental.job.updated', { info: { kind: 'subagent', id: kid.id, sessionID: sid, status: 'completed', title: description, time: { started: kstart, completed: now() }, childSessionID: kid.id, agent: 'General', description } });
      const result = id('msg');
      const text = `<background-result kind="subagent" sessionID="${kid.id}" state="completed" description="${description}">\n${answer}\n</background-result>`;
      emit('session.inbox.enqueued', { sessionID: sid, inboxID: result, item: { type: 'synthetic', payload: { text, description, metadata: { source: 'subagent', childID: kid.id, agent: 'General', state: 'completed' } }, delivery: 'steer' } });
      emit('session.inbox.delivered', { sessionID: sid, inboxID: result });
      s.messages.push({ id: result, type: 'synthetic', time: { created: now() }, text, description, metadata: { source: 'subagent', childID: kid.id } });
    }),
  );
  // a command it left running in the background comes back too: one long line, with no spaces to break it at
  const cmd = `python3 -c "import json;print(json.dumps(['${'RECYCLE_SAME_DEVICE,FRESH_SENSOR_PER_AVAILABILITY,'.repeat(12)}']))"`;
  const result = id('msg');
  const text = `<background-result kind="shell" state="completed" description="${cmd.replace(/"/g, '&quot;')}">\n["RECYCLE_SAME_DEVICE", "..."]\n</background-result>`;
  emit('session.inbox.enqueued', { sessionID: sid, inboxID: result, item: { type: 'synthetic', payload: { text, description: cmd, metadata: { source: 'shell' } }, delivery: 'steer' } });
  emit('session.inbox.delivered', { sessionID: sid, inboxID: result });
  s.messages.push({ id: result, type: 'synthetic', time: { created: now() }, text, description: cmd, metadata: { source: 'shell' } });
}

// background jobs: a shell command the agent leaves running, printing as it goes, until it ends or is cancelled
type Job = { info: Json; shell: { id: string; output: string }; lost?: boolean; timer?: ReturnType<typeof setInterval> };
const jobs = new Map<string, Job>();
const shells = new Map<string, Job['shell']>();

function runInBackground(s: Session, text: string) {
  const script = /lost|missed/.test(text);
  const job: Job = {
    info: { kind: 'shell', id: id('job'), sessionID: s.id, status: 'running', title: 'load test ramp', time: { started: now() }, shellID: id('sh'), command: script ? "cat > /tmp/opencode/probe.py <<'PY'\n#!/usr/bin/env python3\nimport json, os\nprint(os.getcwd())\nPY\npython3 /tmp/opencode/probe.py" : "python3 /tmp/opencode/run_ramp.py --stages '200:180,500:180,1000:600' > /tmp/opencode/ramp.log 2>&1" },
    shell: { id: '', output: '' },
  };
  job.shell.id = job.info.shellID;
  jobs.set(job.info.id, job);
  shells.set(job.shell.id, job.shell);
  emit('experimental.job.updated', { info: job.info });
  // a script written and run, that goes the way the message says: "lost", its opencode died and the job stays as
  // running; "missed", it ends and the event of its end is never seen
  if (/lost|missed/.test(text)) {
    if (/missed/.test(text)) setTimeout(() => finishJob(job, 'completed', false), 1500);
    else job.lost = true;
    return;
  }
  let n = 0;
  job.timer = setInterval(() => {
    n++;
    job.shell.output += `stage ${n <= 3 ? 200 : 500} rpm · minute ${n} · 200 OK ${(90 - n).toFixed(1)}%\n`;
    if (n >= 120) finishJob(job, 'completed');
  }, 400);
}

// a command that holds its agent until it is stopped, or sent to the background
async function runHeld(s: Session) {
  s.running = true;
  s.interrupted = false;
  s.turns++;
  const sid = s.id;
  const [msg, call, started] = [id('msg'), id('call'), now()];
  const command = 'make -C firmware all && ./firmware/tools/check-image.sh build/firmware.bin';
  emit('session.execution.started', { sessionID: sid });
  emit('session.step.started', { sessionID: sid, assistantMessageID: msg, agent: 'build', model: s.model ?? models[0] });
  emit('session.tool.input.started', { sessionID: sid, assistantMessageID: msg, id: call, name: 'shell' });
  emit('session.tool.called', { sessionID: sid, assistantMessageID: msg, id: call, input: { command, description: 'Build the firmware' }, executed: false });
  let moved = false;
  s.release = () => (moved = true);
  while (!moved && !s.interrupted) await sleep(40);
  s.release = null;
  const content: Json[] = [];
  if (!moved) return finish(s, msg, content, started, true);
  const job: Job = { info: { kind: 'shell', id: id('sh'), sessionID: sid, status: 'running', title: command, time: { started }, shellID: '', command }, shell: { id: '', output: 'CC main.o\nCC radio.o\n' } };
  job.info.shellID = job.shell.id = job.info.id;
  jobs.set(job.info.id, job);
  shells.set(job.shell.id, job.shell);
  emit('experimental.job.updated', { info: job.info });
  const out = 'The command is running in the background.';
  emit('session.tool.success', { sessionID: sid, assistantMessageID: msg, id: call, content: [{ type: 'text', text: out }] });
  content.push({ type: 'tool', id: call, name: 'shell', state: { status: 'completed', input: { command }, content: [{ type: 'text', text: out }] }, time: { created: started, completed: now() } });
  const note = id('msg');
  const text = `User requested that active blocking work be moved to the background.\n\nBackgrounded work:\n- shell: ${command}\n\nThe backgrounded work is still unfinished. Move on to other work if you can.`;
  emit('session.inbox.enqueued', { sessionID: sid, inboxID: note, item: { type: 'synthetic', payload: { text }, delivery: 'steer' } });
  emit('session.inbox.delivered', { sessionID: sid, inboxID: note });
  const words = 'The build goes on by itself. Meanwhile I read the image check.';
  emit('session.text.started', { sessionID: sid, assistantMessageID: msg, ordinal: 0 });
  emit('session.text.ended', { sessionID: sid, assistantMessageID: msg, ordinal: 0, text: words });
  content.push({ type: 'text', text: words });
  return finish(s, msg, content, started, false);
}

function finishJob(job: Job, status: string, told = true) {
  clearInterval(job.timer);
  if (job.info.status !== 'running') return;
  job.info = { ...job.info, status, time: { ...job.info.time, completed: now() } };
  if (told) emit('experimental.job.updated', { info: job.info });
}

// An agent of the board: what it does is chosen by words of the task's goal. `careless`: its first try breaks the check;
// `hopeless`: every try does; `picky`: the reviewer sends the first good one back; `silent`: the reviewer has to be asked
// twice for a verdict; `asks`: the implementer has a question first.
const CARD = {
  title: 'Accept trailing commas in lists',
  goal: 'The parser stops at a comma before a closing bracket. Lists written over several lines end with one, so files people already have do not load.',
  plan: '1. In `src/parse.js`, let `list()` see the closing bracket after a comma and end there.\n2. Keep two commas in a row an error: they hide a missing value.\n\nNothing else calls `list()`, so the change stays in one function.',
  criteria: ['A list that ends with a comma parses to the same value as one without it', 'Two commas in a row are still an error'],
  files: ['src/parse.js', 'test/parse.test.js'],
  risks: 'A file that relied on the error to be noticed now loads.',
};
const PARSER = (extra: string) => `// Reads a list: [1, 2, 3]
export function list(text) {
  const items = [];
  let at = 1;
  while (at < text.length) {
    if (text[at] === ']') return items;
    const end = next(text, at);
    items.push(text.slice(at, end).trim());
    at = end + 1;
  }
  throw new Error('the list is not closed');
}
${extra}`;

async function runRole(s: Session, text: string) {
  s.running = true;
  s.interrupted = false;
  s.turns++;
  const sid = s.id;
  const role = s.instructions['nebula-role'];
  const goal = (s.instructions['nebula-goal'] ?? '').toLowerCase();
  const msg = id('msg');
  const started = now();
  const content: Json[] = [];
  let ordinal = 0;
  const say = async (words: string) => {
    const at = ordinal++;
    emit('session.text.started', { sessionID: sid, assistantMessageID: msg, ordinal: at });
    for (const w of words.match(/.{1,14}/gs) ?? []) {
      if (s.interrupted) break;
      emit('session.text.delta', { sessionID: sid, assistantMessageID: msg, ordinal: at, delta: w });
      await sleep(16);
    }
    emit('session.text.ended', { sessionID: sid, assistantMessageID: msg, ordinal: at, text: words });
    content.push({ type: 'text', text: words });
  };
  const tool = async (name: string, input: Json, output: string, ms = 500) => {
    const call = id('call');
    emit('session.tool.input.started', { sessionID: sid, assistantMessageID: msg, id: call, name });
    emit('session.tool.called', { sessionID: sid, assistantMessageID: msg, id: call, input, executed: true });
    await sleep(ms);
    emit('session.tool.success', { sessionID: sid, assistantMessageID: msg, id: call, content: [{ type: 'text', text: output }], executed: true });
    content.push({ type: 'tool', id: call, name, state: { status: 'completed', input, content: [{ type: 'text', text: output }] }, time: { created: now() - ms, completed: now() } });
  };
  emit('session.execution.started', { sessionID: sid });
  emit('session.step.started', { sessionID: sid, assistantMessageID: msg, agent: 'build', model: s.model ?? models[0] });
  await sleep(200);
  emit('session.step.first-token', { sessionID: sid, assistantMessageID: msg });
  const file = join(s.directory, 'src/parse.js');
  if (/make the art and the sound/.test(role)) {
    await tool('bash', { command: 'python tools/draw_hills.py' }, 'art/hills.png', 700);
    mkdirSync(join(s.directory, 'art'), { recursive: true });
    writeFileSync(join(s.directory, 'art/hills.png'), picture(0.8));
    await mcp(sid, 'nebula_report', { summary: 'The hills of the first level, drawn in the palette the title screen has.', verify: 'Open the game: they are behind the figure.', commit: 'Hills for the first level' });
    await say('The hills are in `art/hills.png` and behind the first level.');
  } else if (/You plan this task/.test(role)) {
    await tool('read', { filePath: 'src/parse.js' }, PARSER(''));
    await say('`list()` in `src/parse.js` reads an item after every comma, so a comma before the bracket makes it look for one that is not there. Nothing else calls it.');
    await mcp(sid, 'nebula_task', CARD);
    await say('I wrote the card: one function changes, and two commas in a row stay an error. Approve it on the board when it says what you want.');
  } else if (/You review one task/.test(role)) {
    await tool('bash', { command: 'git diff main...HEAD' }, 'diff --git a/src/parse.js b/src/parse.js', 900);
    // what a reviewer writes must not stay
    writeFileSync(join(s.directory, 'left-by-reviewer.txt'), 'x');
    const code = existsSync(file) ? readFileSync(file, 'utf8') : '';
    if (goal.includes('silent') && s.turns === 1) await say('It looks fine to me.');
    else {
      const count = Number(/## Acceptance criteria\n((?:\d+\. .*\n?)+)/.exec(s.messages.map((x) => x.text).join('\n'))?.[1].trim().split('\n').length ?? 0);
      const bad = goal.includes('picky') && !code.includes('two commas');
      const told = await mcp(sid, 'nebula_review', {
        verdict: bad ? 'changes' : 'approve',
        summary: bad ? 'A trailing comma works, but two commas in a row are now accepted too.' : 'Both criteria hold: the trailing comma ends the list, and two commas in a row still throw.',
        criteria: Array.from({ length: count }, (_, i) => ({ met: !(bad && i === count - 1), note: bad && i === count - 1 ? '`[1,,2]` returns an empty item' : 'covered by the new test in test/parse.test.js' })),
        findings: bad ? [{ severity: 'must', file: 'src/parse.js', line: 7, text: 'An empty item is pushed for `[1,,2]`. Throw when the item is empty and a comma follows.' }] : [{ severity: 'nit', file: 'src/parse.js', line: 4, text: '`at` could be named for what it holds.' }],
      });
      await say(told ?? 'nebula did not answer');
    }
  } else {
    await mcp(sid, 'nebula_live', { text: 'Reading how lists are parsed', state: 'trying' });
    await tool('read', { filePath: 'src/parse.js' }, PARSER(''), 700);
    if (goal.includes('asks') && s.turns === 1) {
      await say('Should two commas in a row stay an error?');
      return finish(s, msg, content, started, s.interrupted);
    }
    const broken = goal.includes('hopeless') || (goal.includes('careless') && s.turns === 1);
    const kept = existsSync(file) ? readFileSync(file, 'utf8') : '';
    const extra = [broken ? '// broken\n' : '', /reviewed your work/.test(text) || kept.includes('two commas') ? '// two commas in a row are an error\n' : '', /The user looked/.test(text) ? '// as the user asked\n' : ''].join('');
    if (!s.interrupted) {
      mkdirSync(join(s.directory, 'test'), { recursive: true });
      mkdirSync(join(s.directory, 'src'), { recursive: true });
      writeFileSync(file, PARSER(extra));
      writeFileSync(join(s.directory, 'test/parse.test.js'), "import { list } from '../src/parse.js';\n\ntest('a comma before the bracket', () => {\n  expect(list('[1, 2,]')).toEqual(['1', '2']);\n});\n");
      await tool('edit', { filePath: 'src/parse.js' }, 'edited', 900);
    }
    if (!s.interrupted) {
      await mcp(sid, 'nebula_live', { text: 'A comma before the bracket ends the list', state: 'ok' });
      if (!(goal.includes('forgetful') && s.turns === 1)) await mcp(sid, 'nebula_report', { summary: 'A comma before the closing bracket now ends the list. The check is in `list()`, where the item is read; nothing else changed.', verify: 'Run the tests, or load a file whose lists end with a comma.', commit: 'Accept trailing commas in lists\n\nLists written over several lines end with one.' });
      await say('Done: a list may end with a comma now, and there is a test for it.');
    }
  }
  return finish(s, msg, content, started, s.interrupted);
}

/** an agent that makes things: files in its folder, named in its answer */
async function runMaker(s: Session) {
  s.running = true;
  s.interrupted = false;
  s.turns++;
  const sid = s.id;
  const msg = id('msg');
  const started = now();
  emit('session.execution.started', { sessionID: sid });
  emit('session.step.started', { sessionID: sid, assistantMessageID: msg, agent: 'build', model: s.model ?? models[0] });
  await sleep(300);
  mkdirSync(join(s.directory, 'dusk'), { recursive: true });
  writeFileSync(join(s.directory, 'dusk/hills.png'), picture());
  writeFileSync(join(s.directory, 'dusk/note.wav'), sound());
  writeFileSync(join(s.directory, 'dusk/gem.glb'), model());
  const words = 'The scene is in `dusk/hills.png`: three rows of hills, the sun low on the right.\n\nThe note is in `dusk/note.wav`, and the gem the figure looks for is in [dusk/gem.glb](dusk/gem.glb).';
  emit('session.text.started', { sessionID: sid, assistantMessageID: msg, ordinal: 0 });
  for (const w of words.match(/.{1,14}/gs) ?? []) {
    emit('session.text.delta', { sessionID: sid, assistantMessageID: msg, ordinal: 0, delta: w });
    await sleep(30);
  }
  emit('session.text.ended', { sessionID: sid, assistantMessageID: msg, ordinal: 0, text: words });
  return finish(s, msg, [{ type: 'text', text: words }], started, s.interrupted);
}

async function run(s: Session, text: string) {
  if (/You (plan|review) (this|one) task|nebula's board/.test(s.instructions['nebula-role'] ?? '') && !s.parentID) return runRole(s, text);
  if (/hills at dusk/i.test(text) && !s.parentID) return runMaker(s);
  if (/subagents?/i.test(text) && !s.parentID) return runSubagents(s);
  if (/wait for the build/i.test(text) && !s.parentID) return runHeld(s);
  if (/in the background/i.test(text) && !s.parentID) runInBackground(s, text);
  s.running = true;
  s.interrupted = false;
  s.turns++;
  const sc = SCRIPTS[script(s, text)];
  const sid = s.id;
  emit('session.execution.started', { sessionID: sid });
  const msg = id('msg');
  const content: Json[] = [];
  const started = now();
  emit('session.step.started', { sessionID: sid, assistantMessageID: msg, agent: 'build', model: s.model ?? models[0] });
  await sleep(250);
  emit('session.step.first-token', { sessionID: sid, assistantMessageID: msg });
  await mcp(sid, 'nebula_live', { text: sc.live[0][0], state: sc.live[0][1] });

  // reasoning
  const thought = 'The examiner wants to know why this fails. I should compare the two captures first, then look at where the value comes from.';
  emit('session.reasoning.started', { sessionID: sid, assistantMessageID: msg, ordinal: 0 });
  for (const w of thought.match(/.{1,18}/g) ?? []) {
    emit('session.reasoning.delta', { sessionID: sid, assistantMessageID: msg, ordinal: 0, delta: w });
    await sleep(30);
  }
  emit('session.reasoning.ended', { sessionID: sid, assistantMessageID: msg, ordinal: 0, text: thought });
  content.push({ type: 'reasoning', text: thought });

  // a tool call
  const [tname, tinput, tout] = sc.tool;
  const call = id('call');
  emit('session.tool.input.started', { sessionID: sid, assistantMessageID: msg, id: call, name: tname });
  await sleep(150);
  emit('session.tool.called', { sessionID: sid, assistantMessageID: msg, id: call, input: tinput, executed: true });
  await sleep(700);
  if (s.interrupted) return finish(s, msg, content, started, true);
  emit('session.tool.success', { sessionID: sid, assistantMessageID: msg, id: call, content: [{ type: 'text', text: tout }], executed: true });
  content.push({ type: 'tool', id: call, name: tname, state: { status: 'completed', input: tinput, content: [{ type: 'text', text: tout }] }, time: { created: now() - 700, completed: now() } });

  // a permission, when the message asks for something risky
  if (/deploy|delete|rm -rf|push|permission/i.test(text)) {
    const req = id('per');
    const decision = await new Promise<string>((resolve) => {
      s.permission = { id: req, resolve };
      emit('permission.asked', { id: req, sessionID: sid, action: 'bash', resources: ['git push origin fix/refresh-signature'], message: 'Push the branch with the fix' });
    });
    s.permission = null;
    emit('permission.replied', { sessionID: sid, requestID: req, reply: decision });
  }

  // a key it does not have: it asks nebula for it, and says what it was told
  const key = /needs the key (\w+)/i.exec(text)?.[1];
  if (key) {
    const told = (await mcp(sid, 'nebula_env_request', { name: key, reason: 'To call the API this task is about. It only needs to read.', link: 'https://example.com/keys' })) ?? 'no answer';
    emit('session.text.started', { sessionID: sid, assistantMessageID: msg, ordinal: 7 });
    emit('session.text.ended', { sessionID: sid, assistantMessageID: msg, ordinal: 7, text: `nebula said: ${told}` });
    content.push({ type: 'text', text: `nebula said: ${told}` });
  }

  // a question with options, when the message asks for one
  if (/ask me first/i.test(text)) {
    const form = id('frm');
    const answer = await new Promise<unknown>((resolve) => {
      s.form = { id: form, resolve };
      emit('form.created', { form: { id: form, sessionID: sid, title: 'Before I start', fields: [{ key: 'device', type: 'string', title: 'Which device should it use?', options: [{ value: 'emulator', label: 'The emulator', description: 'API 36, rooted' }, { value: 'phone', label: 'The phone' }], custom: true }] } });
    });
    s.form = null;
    emit(answer ? 'form.replied' : 'form.cancelled', { sessionID: sid, id: form, answer });
  }

  // a playbook the examiner started: the agent marks its steps as it goes
  if (/^Start the playbook/.test(text) && s.instructions['nebula-playbook']) {
    await mcp(sid, 'nebula_playbook_step', { step: 1, state: 'now' });
    await sleep(300);
    await mcp(sid, 'nebula_playbook_step', { step: 1, state: 'done', note: 'checked' });
    await mcp(sid, 'nebula_playbook_step', { step: 2, state: 'now' });
  }

  // catalog entries, one by one, like an agent that records as it goes
  for (const [kind, key, fields] of sc.catalog) {
    await mcp(sid, 'nebula_catalog_put', { kind, key, fields });
    await sleep(40);
  }
  for (const [t, st] of sc.live.slice(1)) {
    await sleep(200);
    await mcp(sid, 'nebula_live', { text: t, state: st });
  }
  if (sc.diff && !s.diff.some((d) => d.file === sc.diff!.file)) s.diff.push(sc.diff);

  // the answer, streamed
  emit('session.text.started', { sessionID: sid, assistantMessageID: msg, ordinal: 1 });
  for (const w of sc.answer.match(/.{1,12}/gs) ?? []) {
    if (s.interrupted) break;
    emit('session.text.delta', { sessionID: sid, assistantMessageID: msg, ordinal: 1, delta: w });
    await sleep(18);
  }
  emit('session.text.ended', { sessionID: sid, assistantMessageID: msg, ordinal: 1, text: sc.answer });
  content.push({ type: 'text', text: sc.answer });
  return finish(s, msg, content, started, s.interrupted);
}

function finish(s: Session, msg: string, content: Json[], started: number, interrupted: boolean) {
  const tokens = { input: 4200 + s.turns * 900, output: 380, reasoning: 64, cache: { read: 0, write: 0 } };
  emit('session.step.ended', { sessionID: s.id, assistantMessageID: msg, finish: 'stop', cost: 0, tokens });
  s.messages.push({ id: msg, type: 'assistant', time: { created: started, completed: now() }, agent: 'build', model: s.model ?? { id: models[0].id, providerID: 'opencode' }, content, finish: 'stop', cost: 0, tokens });
  emit(interrupted ? 'session.execution.interrupted' : 'session.execution.succeeded', { sessionID: s.id, reason: interrupted ? 'user' : undefined });
  s.running = false;
  // what waited in the inbox runs next
  const next = s.inbox.shift();
  if (next) void deliver(s, next);
}

// files as opencode stores them with the message: the content as base64, its type, where it came from
function storedFiles(files?: Json[]) {
  if (!files?.length) return undefined;
  return files.map((f: Json) => {
    const uri: string = f.uri;
    const inline = uri.match(/^data:([^;,]+)(?:;base64)?,(.*)$/s);
    if (inline) return { data: inline[2], mime: inline[1], source: { type: 'inline' }, name: f.name, ...(f.mention ? { mention: f.mention } : {}) };
    let text = '';
    try {
      text = readFileSync(fileURLToPath(uri), 'utf8');
    } catch {}
    return { data: Buffer.from(text).toString('base64'), mime: 'text/plain', source: { type: 'uri', uri }, name: f.name, ...(f.mention ? { mention: f.mention } : {}) };
  });
}

async function deliver(s: Session, item: Json) {
  emit('session.inbox.delivered', { sessionID: s.id, inboxID: item.id });
  s.messages.push({ id: item.id, type: item.type, time: item.time, text: item.payload.text, description: item.payload.description, skills: item.payload.skills, files: item.payload.files });
  if (item.type === 'user') await run(s, item.payload.text);
}

function json(v: unknown, status = 200) {
  return new Response(JSON.stringify(v), { status, headers: { 'content-type': 'application/json' } });
}
const notFound = (what: string) => json({ _tag: 'SessionNotFoundError', sessionID: what, message: `no session ${what}` }, 404);

function summary(s: Session) {
  const sc = SCRIPTS[script(s, '')];
  const doing: Record<string, string> = {
    login: "Comparing the app's refresh with the scraper's. The app sends x-device-sig and the scraper does not; without it the API answers 401. Waiting for you to decide who finds where the value comes from.",
    native: 'Reading libsession.so. The request signature is an HMAC-SHA256 over device_id and a timestamp; now following how the key is derived from ANDROID_ID.',
    load: 'Ran the 15-minute load test through the proxy: success holds at 100% until minute 10, then falls to 62%. Waiting for the refresh fix to run it again.',
  };
  const title: Record<string, string> = { login: 'Refresh 401', native: 'libsession signature', load: 'Refresh load test' };
  return JSON.stringify({ title: title[script(s, '')], doing: s.turns ? doing[script(s, '')] : `Getting started on: ${s.instructions['nebula-goal'] ?? 'its goal'}`, live: sc.live.slice(0, 2).map(([text, state]) => ({ text, state })) });
}

Bun.serve({
  port: PORT,
  hostname: '127.0.0.1',
  idleTimeout: 0,
  async fetch(req) {
    const url = new URL(req.url);
    const p = url.pathname;
    if (PASSWORD && req.headers.get('authorization') !== `Basic ${btoa(`opencode:${PASSWORD}`)}`) return json({ _tag: 'UnauthorizedError', message: 'unauthorized' }, 401);
    const body = req.method === 'GET' || req.method === 'DELETE' ? {} : await req.json().catch(() => ({}));
    let m: RegExpMatchArray | null;

    // what an agent could read of its own environment
    if (p === '/fake/tools') return json({ url: mcpUrl });
    if (p === '/api/info') return json({ version: '2.5.1-fake', pid: process.pid, urls: [], paths: { tmp: '/tmp' } });
    if (p === '/api/event') {
      let ctl!: ReadableStreamDefaultController<Uint8Array>;
      const stream = new ReadableStream<Uint8Array>({
        start(c) {
          ctl = c;
          streams.add(c);
          c.enqueue(enc.encode(`event: message\ndata: ${JSON.stringify({ type: 'server.connected', data: { stream: 'events' } })}\n\n`));
        },
        cancel() {
          streams.delete(ctl);
        },
      });
      return new Response(stream, { headers: { 'content-type': 'text/event-stream', 'cache-control': 'no-cache' } });
    }
    if (p === '/api/session/active') return json({ data: Object.fromEntries([...sessions.values()].filter((x) => x.running).map((x) => [x.id, {}])) });
    if (p === '/api/experimental/job') {
      const st = url.searchParams.get('status');
      // like opencode: what finished leaves the list, and one whose opencode died stays in it as running for ever
      return json({ data: [...jobs.values()].map((j) => j.info).filter((i) => i.status === 'running' && (!st || i.status === st)) });
    }
    if ((m = p.match(/^\/api\/experimental\/job\/([^/]+)\/cancel$/)) && req.method === 'POST') {
      const j = jobs.get(m[1]);
      // the same answer whether there was something to stop or not
      if (j?.lost) shells.delete(j.shell.id);
      else if (j) finishJob(j, 'cancelled');
      return new Response(null, { status: 204 });
    }
    // nothing to let go is no error
    if ((m = p.match(/^\/api\/session\/([^/]+)\/background$/)) && req.method === 'POST') {
      sessions.get(m[1])?.release?.();
      return new Response(null, { status: 204 });
    }
    if ((m = p.match(/^\/api\/shell\/([^/]+)$/))) {
      const j = [...jobs.values()].find((x) => x.shell.id === m![1]);
      if (!j || !shells.has(m[1])) return json({ _tag: 'ShellNotFoundError', message: `no shell ${m[1]}` }, 404);
      const st = { running: 'running', completed: 'exited', cancelled: 'killed' }[j.info.status as string];
      return json({ location: { directory: '/' }, data: { id: m[1], status: st, command: j.info.command, time: j.info.time } });
    }
    if ((m = p.match(/^\/api\/shell\/([^/]+)\/output$/))) {
      const sh = shells.get(m[1]);
      if (!sh) return json({ _tag: 'ShellNotFoundError', message: `no shell ${m[1]}` }, 404);
      const bytes = Buffer.from(sh.output);
      const cursor = Math.min(Number(url.searchParams.get('cursor') ?? '0'), bytes.length);
      const limit = Number(url.searchParams.get('limit') ?? '65536');
      const part = bytes.subarray(cursor, cursor + limit);
      return json({ location: { directory: '/' }, data: { output: part.toString(), cursor: cursor + part.length, size: bytes.length, truncated: false } });
    }
    if (p === '/api/command') return json({ location: { directory: url.searchParams.get('directory') ?? '/' }, data: commands.map(({ name, description }) => ({ name, description })) });
    if ((m = p.match(/^\/api\/session\/([^/]+)\/command$/)) && req.method === 'POST') {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      const c = commands.find((x) => x.name === body.name);
      if (!c) return json({ _tag: 'CommandNotFoundError', message: `no command ${body.name}` }, 404);
      // as opencode does: the message the command expands to, as the examiner's
      const item = { id: id('msg'), sessionID: s.id, time: { created: now() }, type: 'user', payload: { text: c.template.replace('$ARGUMENTS', body.text ?? '').trim(), files: storedFiles(body.files) }, delivery: 'queue' };
      const { id: _inbox, ...announced } = item;
      emit('session.inbox.enqueued', { sessionID: s.id, inboxID: item.id, item: announced });
      if (!s.running) void deliver(s, item);
      else s.inbox.push(item);
      return new Response(null, { status: 204 });
    }
    if (p === '/api/skill') return json({ location: { directory: url.searchParams.get('directory') ?? '/' }, data: skills });
    if (p === '/api/model') return json({ location: { directory: '/' }, data: chatModels() });
    if (p === '/api/config') return json([{ type: 'directory', path: CONFIG }]);
    if (p === '/api/provider') return json({ data: [{ id: 'opencode', integrationID: 'opencode', name: 'OpenCode', activation: 'enabled' }, { id: 'lmstudio', name: 'LM Studio', activation: 'enabled' }, ...credentials.map((c) => ({ id: c.integration, integrationID: c.integration, name: c.label, activation: 'auto' })), ...Object.entries(custom()).map(([k, v]) => ({ id: k, name: (v as Json).name, activation: 'enabled' }))] });
    if (p === '/api/integration') return json({ data: [...integrations, ...Object.entries(custom()).map(([k, v]) => ({ id: k, name: (v as Json).name, methods: [{ type: 'key' }] }))].map(integration) });
    if ((m = p.match(/^\/api\/integration\/([^/]+)$/))) {
      const i = integrations.find((x) => x.id === m![1]);
      return i ? json({ data: integration(i) }) : json({ _tag: 'NotFound', message: 'no integration' }, 404);
    }
    if ((m = p.match(/^\/api\/integration\/([^/]+)\/connect\/key$/)) && req.method === 'POST') {
      if (body.key === 'bad') return json({ _tag: 'InvalidRequestError', message: 'this key was refused' }, 400);
      connected(m[1]);
      return new Response(null, { status: 204 });
    }
    if ((m = p.match(/^\/api\/integration\/([^/]+)\/connect\/oauth$/)) && req.method === 'POST') {
      const attemptID = id('att');
      attempts.set(attemptID, { integration: m[1], polls: 0 });
      return json({ data: { attemptID, url: 'https://example.com/authorize', instructions: 'Enter the code ABCD-1234', mode: 'auto', time: { created: now(), expires: now() + 600000 } } });
    }
    if ((m = p.match(/^\/api\/integration\/([^/]+)\/connect\/oauth\/([^/]+)(\/complete)?$/))) {
      const a = attempts.get(m[2]);
      if (!a) return json({ _tag: 'NotFound', message: 'no attempt' }, 404);
      if (req.method === 'DELETE') return attempts.delete(m[2]), new Response(null, { status: 204 });
      if (++a.polls === 2) connected(a.integration);
      return json({ data: { status: a.polls >= 2 ? 'complete' : 'pending', time: {} } });
    }
    if ((m = p.match(/^\/api\/credential\/([^/]+)$/)) && req.method === 'DELETE') {
      const at = credentials.findIndex((c) => c.id === m![1]);
      if (at >= 0) credentials.splice(at, 1);
      emit('model.updated', {});
      return new Response(null, { status: 204 });
    }
    if (p === '/api/mcp') return json({ data: [...servers].map(([name, x]) => ({ name, status: x.status, integrationID: x.integrationID })) });
    if (p === '/api/model/default') return json({ location: { directory: '/' }, data: models[0] });
    if ((m = p.match(/^\/api\/experimental\/mcp\/([^/]+)$/))) {
      if (req.method === 'DELETE') return servers.delete(m[1]), new Response(null, { status: 204 });
      if (!body.config) return json({ _tag: 'InvalidRequestError', message: 'Missing key\n  at ["config"]' }, 400);
      if (m[1] === 'nebula') mcpUrl = body.config.url;
      const own = `mcp_${m[1]}`;
      const signin = body.config.type === 'remote' && m[1] !== 'nebula' && !credentials.some((c) => c.integration === own);
      if (signin && !integrations.some((i) => i.id === own)) integrations.push({ id: own, name: m[1], methods: [{ id: 'oauth', type: 'oauth', label: 'Sign in' }] });
      servers.set(m[1], { config: body.config, status: signin ? { status: 'needs_auth', error: 'sign in' } : { status: 'connected' }, integrationID: own });
      return new Response(null, { status: 204 });
    }
    if (p === '/api/session' && req.method === 'POST') {
      const s: Session = { id: id('ses'), title: body.title ?? '', created: now(), model: body.model ?? null, metadata: body.metadata ?? {}, rules: body.permissions, directory: body.location?.directory ?? '/', messages: [], inbox: [], instructions: {}, running: false, interrupted: false, permission: null, diff: [], turns: 0 };
      sessions.set(s.id, s);
      emit('session.created', { sessionID: s.id });
      return json({ data: { id: s.id, model: s.model, metadata: s.metadata, time: { created: now() }, location: { directory: s.directory } } });
    }
    if (p === '/api/session') {
      // the filters nebula uses: root sessions only, one folder, a title search; newest first
      const q = url.searchParams;
      let list = [...sessions.values()];
      if (q.get('parentID') === 'null') list = list.filter((s) => !s.parentID);
      if (q.get('directory')) list = list.filter((s) => s.directory === q.get('directory'));
      const search = q.get('search')?.toLowerCase();
      if (search) list = list.filter((s) => s.title.toLowerCase().includes(search));
      if (q.get('archived')) list = list.filter((s) => !!s.archived === (q.get('archived') === 'true'));
      if (q.get('order') === 'desc') list.reverse();
      return json({ data: list.map((s) => ({ id: s.id, title: s.title, parentID: s.parentID, location: { directory: s.directory }, time: { created: s.created, updated: s.created, ...(s.running ? {} : { idle: now() }) } })), cursor: {} });
    }
    if ((m = p.match(/^\/api\/session\/([^/]+)\/move$/)) && req.method === 'POST') {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      s.messages.push({ id: id('msg'), type: 'location-switched', time: { created: now() }, location: { directory: body.directory }, previous: { location: { directory: s.directory } } });
      s.directory = body.directory;
      return json({ data: true });
    }
    if ((m = p.match(/^\/api\/session\/([^/]+)$/))) {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      if (req.method === 'PATCH') {
        s.title = body.title ?? s.title;
        if (typeof body.archived === 'boolean') s.archived = body.archived;
      }
      return json({ data: { id: s.id, title: s.title, parentID: s.parentID, model: s.model, metadata: s.metadata, permissions: s.rules, instructions: s.instructions, location: { directory: s.directory } } });
    }
    if ((m = p.match(/^\/api\/session\/([^/]+)\/(message|inbox|prompt|synthetic|interrupt|model|generate|diff)$/))) {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      switch (m[2]) {
        case 'message':
          return json({ data: s.messages, cursor: { next: null } });
        case 'inbox':
          return json({ data: s.inbox });
        case 'diff':
          return json({ data: s.diff });
        case 'model':
          s.model = body.model;
          emit('session.model.selected', { sessionID: s.id, model: body.model });
          return json({ data: true });
        case 'interrupt':
          s.interrupted = true;
          s.permission?.resolve('reject');
          return json({ data: true });
        case 'generate':
          await sleep(120);
          return json({ data: { text: summary(s), tokens: { input: 900, output: 80, reasoning: 0, cache: { read: 0, write: 0 } }, cost: 0 } });
        case 'prompt':
        case 'synthetic': {
          const type = m[2] === 'prompt' ? 'user' : 'synthetic';
          const item = { id: id('msg'), sessionID: s.id, time: { created: now() }, type, payload: { text: body.text, description: body.description, skills: body.skills, files: storedFiles(body.files) }, delivery: body.delivery ?? 'queue' };
          // as opencode 2.6 does: the item's id only in inboxID
          const { id: _inbox, ...announced } = item;
          emit('session.inbox.enqueued', { sessionID: s.id, inboxID: item.id, item: announced });
          if (type === 'synthetic' || !s.running) void (type === 'synthetic' ? Promise.resolve().then(() => { emit('session.inbox.delivered', { sessionID: s.id, inboxID: item.id }); s.messages.push({ id: item.id, type, time: item.time, text: body.text, description: body.description }); }) : deliver(s, item));
          else s.inbox.push(item);
          return json({ data: item });
        }
      }
    }
    if ((m = p.match(/^\/api\/experimental\/session\/([^/]+)\/instructions\/entries\/(.+)$/))) {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      s.instructions[decodeURIComponent(m[2])] = body.value;
      return json({ data: true });
    }
    if ((m = p.match(/^\/api\/experimental\/session\/([^/]+)\/skill$/))) {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      const sk = skills.find((x) => x.id === body.id);
      if (!sk) return json({ _tag: 'SkillLoadError', skill: body.id, message: `no skill ${body.id}` }, 502);
      const mid = id('msg');
      s.messages.push({ id: mid, type: 'skill', time: { created: now() }, skill: sk.id, name: sk.name, text: '' });
      emit('session.skill.activated', { sessionID: s.id, id: sk.id, name: sk.name, text: '' });
      return json({ data: true });
    }
    if ((m = p.match(/^\/api\/session\/([^/]+)\/form\/([^/]+)(\/reply)?$/))) {
      const s = sessions.get(m[1]);
      if (!s?.form || s.form.id !== m[2]) return json({ _tag: 'NotFound', message: 'no such form' }, 404);
      s.form.resolve(req.method === 'DELETE' ? null : body.answer);
      return json({ data: true });
    }
    if ((m = p.match(/^\/api\/experimental\/session\/([^/]+)\/context\/usage$/))) {
      return json({ data: { sessionID: m[1], throughSeq: 1, compacted: false, compactionCount: 0, estimatedTotal: 48200, window: { measured: 48200, limit: 200000, lastOutput: 900, lastReasoning: 0 }, buckets: [{ id: 'baseline', tokens: 9800, count: 1, items: [] }, { id: 'mcp', tokens: 6400, count: 9, items: [] }, { id: 'files', tokens: 14100, count: 6, items: [] }, { id: 'chat', tokens: 17900, count: 12, items: [] }], steps: [] } });
    }
    if ((m = p.match(/^\/api\/session\/([^/]+)\/compact$/))) {
      emit('session.compaction.ended', { sessionID: m[1] });
      return json({ data: { id: id('msg'), sessionID: m[1], type: 'compaction' } });
    }
    if ((m = p.match(/^\/api\/session\/([^/]+)\/permission\/([^/]+)\/reply$/))) {
      const s = sessions.get(m[1]);
      if (!s?.permission || s.permission.id !== m[2]) return json({ _tag: 'NotFound', message: 'no such request' }, 404);
      s.permission.resolve(body.decision);
      return json({ data: true });
    }
    return json({ message: `fake opencode: no route ${req.method} ${p}` }, 404);
  },
});

console.log(`fake opencode listening on http://127.0.0.1:${PORT}`);
