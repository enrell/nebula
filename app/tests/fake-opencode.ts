// A stand-in for `opencode serve` (the v2 API nebula uses), for end-to-end tests, screenshots and benchmarks: sessions,
// the event stream, prompts answered by a script (reasoning, tool calls, streamed text, a permission request), the
// diff of what an agent changed, skills, models, and generate. Like a real agent it calls nebula's MCP tools (the URL
// nebula gives it) to post live entries and catalog entries.
//   bun tests/fake-opencode.ts --port 4999 [--speed 1] [--password pw]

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
  permission: { id: string; resolve: (d: string) => void } | null;
  diff: Json[];
  turns: number;
}

const sessions = new Map<string, Session>();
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
  { id: 'deepseek-v4.1-flash-free', modelID: 'deepseek-v4.1-flash-free', providerID: 'opencode', name: 'DeepSeek V4.1 Flash', enabled: true, cost: [{ input: 0, output: 0 }], limit: { context: 128000, output: 8192 } },
  { id: 'big-pickle', modelID: 'big-pickle', providerID: 'opencode', name: 'Big Pickle', enabled: true, cost: [{ input: 0, output: 0 }], limit: { context: 200000, output: 16000 } },
  { id: 'claude-sonnet-5-5', modelID: 'claude-sonnet-5-5', providerID: 'anthropic', name: 'Claude Sonnet 5.5', enabled: true, cost: [{ input: 3, output: 15 }], limit: { context: 1000000, output: 64000 } },
  { id: 'qwen3.8-27b', modelID: 'qwen3.8-27b', providerID: 'lmstudio', name: 'Qwen3.8 27B (local)', enabled: true, cost: [{ input: 0, output: 0 }], limit: { context: 131072, output: 8192 } },
];
const skills = [
  { id: 'frida', name: 'frida', description: 'Observe an Android app at runtime with Frida: hooks, traces, no bypasses', path: '/skills/frida/SKILL.md', content: '' },
  { id: 'proxy', name: 'proxy', description: 'Capture and compare HTTP traffic through mitmproxy', path: '/skills/proxy/SKILL.md', content: '' },
  { id: 'ghidra', name: 'ghidra', description: 'Decompile native libraries headlessly and read the result', path: '/skills/ghidra/SKILL.md', content: '' },
  { id: 'grafana', name: 'grafana', description: "Read a Grafana dashboard's panels and alert state", path: '/skills/grafana/SKILL.md', content: '' },
  { id: 'gitlab', name: 'gitlab', description: 'Open merge requests and follow pipelines on GitLab', path: '/skills/gitlab/SKILL.md', content: '' },
];

async function mcp(session: string, name: string, args: Json) {
  if (!mcpUrl) return;
  try {
    await fetch(mcpUrl, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ jsonrpc: '2.0', id: ++seq, method: 'tools/call', params: { name, arguments: args, _meta: { 'ai.opencode/sessionID': session } } }),
    });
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

async function run(s: Session, text: string) {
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

async function deliver(s: Session, item: Json) {
  emit('session.inbox.delivered', { sessionID: s.id, inboxID: item.id });
  s.messages.push({ id: item.id, type: item.type, time: item.time, text: item.payload.text, description: item.payload.description, skills: item.payload.skills });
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
    if (p === '/api/skill') return json({ location: { directory: url.searchParams.get('directory') ?? '/' }, data: skills });
    if (p === '/api/model') return json({ location: { directory: '/' }, data: models });
    if (p === '/api/model/default') return json({ location: { directory: '/' }, data: models[0] });
    if (p.startsWith('/api/experimental/mcp/') && req.method === 'PUT') {
      mcpUrl = body.url ?? '';
      return json({ data: true });
    }
    if (p === '/api/session' && req.method === 'POST') {
      const s: Session = { id: id('ses'), title: '', model: body.model ?? null, metadata: body.metadata ?? {}, directory: body.location?.directory ?? '/', messages: [], inbox: [], instructions: {}, running: false, interrupted: false, permission: null, diff: [], turns: 0 };
      sessions.set(s.id, s);
      emit('session.created', { sessionID: s.id });
      return json({ data: { id: s.id, model: s.model, metadata: s.metadata, time: { created: now() }, location: { directory: s.directory } } });
    }
    if (p === '/api/session') return json({ data: [...sessions.values()].map((s) => ({ id: s.id, title: s.title })), cursor: {} });
    if ((m = p.match(/^\/api\/session\/([^/]+)$/))) {
      const s = sessions.get(m[1]);
      if (!s) return notFound(m[1]);
      if (req.method === 'PATCH') s.title = body.title ?? s.title;
      return json({ data: { id: s.id, title: s.title, model: s.model, metadata: s.metadata, location: { directory: s.directory } } });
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
          const item = { id: id('msg'), sessionID: s.id, time: { created: now() }, type, payload: { text: body.text, description: body.description, skills: body.skills }, delivery: body.delivery ?? 'queue' };
          emit('session.inbox.enqueued', { sessionID: s.id, inboxID: item.id, item });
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
