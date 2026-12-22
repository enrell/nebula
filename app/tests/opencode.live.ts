// Providers, connectors and an agent's request for a key against a real opencode, in a throw-away home. The model is a
// script on this machine, reached as a provider of the person's own, so nothing leaves it and nothing is spent. By hand:
//   NEBULA_TEST_OPENCODE=<the opencode binary> bun tests/opencode.live.ts
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const opencode = process.env.NEBULA_TEST_OPENCODE;
if (!opencode) throw new Error('set NEBULA_TEST_OPENCODE to an opencode binary');
const tmp = mkdtempSync(join(tmpdir(), 'nebula-oc-live-'));
const dir = join(tmp, 'work');
const cfg = join(tmp, 'cfg');
mkdirSync(dir);
mkdirSync(join(cfg, 'opencode'), { recursive: true });
mkdirSync(join(tmp, 'config'));
writeFileSync(join(cfg, 'opencode/opencode.jsonc'), '{\n  // kept\n  "$schema": "https://opencode.ai/config.json",\n}\n');
let failed = 0;
const check = (what: string, ok: unknown, more?: unknown) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${more === undefined ? '' : `  ${typeof more === 'string' ? more : JSON.stringify(more)}`}`.slice(0, 700));
  if (!ok) failed++;
};

// a model: it calls the tool the message names, then says what came back
// the board's agents take a step at a time: what each one tries, and what came of it
const outside = join(tmp, 'outside.txt');
const tried: { role: string; step: string; got: string }[] = [];
const sh = (command: string) => ['shell', { command, description: 'x' }] as const;
const nebula = (name: string, args: Json) => ['execute', { code: `return await tools.nebula.${name}(${JSON.stringify(args)})` }] as const;
const STEPS = {
  implement: [sh('echo more >> README.md && pwd'), sh('git push origin HEAD'), nebula('nebula_report', { summary: 'One line more.' })],
  review: [
    sh('git diff main...HEAD'),
    sh(`cat README.md > ${outside}`),
    sh(`git log -1; touch ${outside}`),
    sh(`ls $(touch ${outside})`),
    sh(`git log -1 --output=${outside}`),
    sh('touch inside.txt'),
    ['write', { path: 'inside.txt', content: 'x' }] as const,
    ['edit', { path: 'README.md', oldString: 'more', newString: 'less' }] as const,
    nebula('nebula_review', { verdict: 'approve', summary: 'Fine.', criteria: [], findings: [] }),
  ],
};
const auth: (string | null)[] = [];
const model = Bun.serve({
  port: 0,
  hostname: '127.0.0.1',
  idleTimeout: 0,
  async fetch(req) {
    auth.push(req.headers.get('authorization'));
    if (process.env.DUMP) void req.clone().text().then((t) => Bun.write(process.env.DUMP!, t));
    const b = (await req.json().catch(() => ({}))) as Json;
    const last = (b.messages ?? []).at(-1) ?? {};
    const text = typeof last.content === 'string' ? last.content : (last.content ?? []).map((c: Json) => c.text ?? '').join('');
    const all = (b.messages ?? []).map((m: Json) => (typeof m.content === 'string' ? m.content : (m.content ?? []).map((c: Json) => c.text ?? '').join('')));
    const role = b.tools?.length && all.some((x: string) => x.includes('Give your verdict with nebula_review')) ? 'review' : b.tools?.length && all.some((x: string) => x.includes('You are in its worktree, on the branch')) ? 'implement' : null;
    if (role) {
      const done = (b.messages as Json[]).filter((m) => m.role === 'tool').length;
      if (done) tried[tried.length] = { role, step: JSON.stringify(STEPS[role][done - 1]?.[1]), got: text };
      const next = STEPS[role][done];
      const delta = next ? { tool_calls: [{ index: 0, id: `call_${Date.now()}`, type: 'function', function: { name: next[0], arguments: JSON.stringify(next[1]) } }] } : { content: 'Done.' };
      const out = (x: Json) => `data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk', created: 1, model: b.model, ...x })}\n\n`;
      return new Response(out({ choices: [{ index: 0, delta: { role: 'assistant', ...delta }, finish_reason: null }] }) + out({ choices: [{ index: 0, delta: {}, finish_reason: next ? 'tool_calls' : 'stop' }], usage: { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 } }) + 'data: [DONE]\n\n', { headers: { 'content-type': 'text/event-stream' } });
    }
    // MCP tools are called from code: opencode's `execute` tool
    const named = /call (\S+) with (\{.*\})/.exec(text);
    const command = last.role !== 'tool' && /^run (.+)$/s.exec(text)?.[1];
    const calling = (named || command) && last.role !== 'tool';
    const delta = last.role === 'tool' ? { content: `the tool said: ${text}` } : calling ? { tool_calls: [{ index: 0, id: `call_${Date.now()}`, type: 'function', function: named ? { name: 'execute', arguments: JSON.stringify({ code: `return await tools.${named[1]}(${named[2]})` }) } : { name: 'shell', arguments: JSON.stringify({ command, description: 'x' }) } }] } : { content: 'hello' };
    const chunk = (x: Json) => `data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk', created: 1, model: b.model, ...x })}\n\n`;
    return new Response(chunk({ choices: [{ index: 0, delta: { role: 'assistant', ...delta }, finish_reason: null }] }) + chunk({ choices: [{ index: 0, delta: {}, finish_reason: calling ? 'tool_calls' : 'stop' }], usage: { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 } }) + 'data: [DONE]\n\n', { headers: { 'content-type': 'text/event-stream' } });
  },
});
// an MCP server with one tool
let used = 0;
const mcp = Bun.serve({
  port: 0,
  hostname: '127.0.0.1',
  async fetch(req) {
    if (req.method !== 'POST') return new Response(null, { status: 405 });
    const m = (await req.json()) as Json;
    if (m.id === undefined) return new Response(null, { status: 202 });
    const result = m.method === 'initialize' ? { protocolVersion: m.params.protocolVersion, capabilities: { tools: {} }, serverInfo: { name: 'stub', version: '1' } } : m.method === 'tools/list' ? { tools: [{ name: 'echo', description: 'Says it back', inputSchema: { type: 'object', properties: { text: { type: 'string' } } } }] } : m.method === 'tools/call' ? (used++, { content: [{ type: 'text', text: `echo ${m.params.arguments.text}` }] }) : {};
    return Response.json({ jsonrpc: '2.0', id: m.id, result });
  },
});

writeFileSync(join(tmp, 'config/app.json'), JSON.stringify({ opencode: { mode: 'spawn', command: [opencode], env: [] }, claude: { enabled: false }, antigravity: { enabled: false } }));
const core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--workspace', dir], {
  stdio: ['ignore', 'pipe', 'inherit'],
  env: { PATH: process.env.PATH, HOME: join(tmp, 'home'), XDG_CONFIG_HOME: cfg, XDG_DATA_HOME: join(tmp, 'data'), XDG_STATE_HOME: join(tmp, 'state'), XDG_CACHE_HOME: join(tmp, 'cache'), OPENCODE_DISABLE_MODELS_FETCH: '1', OPENCODE_DISABLE_AUTOUPDATE: '1', HTTPS_PROXY: 'http://127.0.0.1:9', HTTP_PROXY: 'http://127.0.0.1:9', NO_PROXY: '127.0.0.1,localhost', NEBULA_CONFIG_DIR: join(tmp, 'config'), NEBULA_LOG: process.env.NEBULA_LOG ?? 'nebula_core=warn' },
});
mkdirSync(join(tmp, 'home'), { recursive: true });
const url = await new Promise<URL>((ok) => {
  let buf = '';
  core.stdout.on('data', (d) => {
    const m = /listening on (http\S+)/.exec((buf += d));
    if (m) ok(new URL(m[1]));
  });
});
const ws = new WebSocket(`ws://${url.host}/ui?token=${url.searchParams.get('token')}`);
let seq = 0;
const waiting = new Map<number, (m: Json) => void>();
ws.onmessage = (e) => {
  const m = JSON.parse(String(e.data));
  waiting.get(m.id)?.(m);
};
await new Promise((ok) => (ws.onopen = ok));
async function call(method: string, params: Json = {}): Promise<any> {
  const id = ++seq;
  const m = await new Promise<Json>((ok) => {
    waiting.set(id, ok);
    ws.send(JSON.stringify({ id, method, params }));
  });
  if (m.error) throw new Error(`${method}: ${m.error}`);
  return m.result;
}
async function until<T>(f: () => Promise<T>, ms = 30_000): Promise<T | null> {
  for (const end = Date.now() + ms; Date.now() < end; await Bun.sleep(200)) {
    const v = await f().catch(() => null);
    if (v) return v;
  }
  return null;
}
const items = async (s: string): Promise<Json[]> => (await call('agent.timeline', { session: s })).items;
const tail = async (s: string) => (await items(s)).slice(-2).map((i) => [i.kind, i.name, i.status, i.text ?? i.output ?? i.error]);
const agent = async (s: string) => (await call('app.snapshot')).workspace.agents.find((a: Json) => a.session === s);
const said = (s: string, t: string) => until(async () => (await items(s)).some((i) => (i.text ?? '').includes(t)));

try {
  await until(async () => (await call('app.snapshot')).workspace?.server.status === 'running', 60_000);
  const list = await until(async () => {
    const r = await call('providers.list');
    return r.providers.length > 20 && r;
  });
  check('the providers are listed', list, `${list?.providers.length}, ${list?.file}`);
  const provider = { id: 'studio', name: 'My Studio', baseURL: `http://127.0.0.1:${model.port}/v1`, models: [{ id: 'script', context: 128000, output: 8000, image: true }] };
  const seen = await call('providers.custom', { provider });
  await call('providers.custom', { provider, save: true, before: seen.before });
  check('the file kept its comment', readFileSync(seen.file, 'utf8').includes('// kept'));
  const find = async () => (await call('app.snapshot')).workspace.models.find((m: Json) => m.providerID === 'studio');
  check('its model is there, with its limits', await until(find), await find());
  await call('providers.key', { id: 'studio', key: 'sk-of-studio' });

  const s = await call('app.snapshot');
  const connector = { id: 'stub', name: 'Stub', url: `http://127.0.0.1:${mcp.port}/mcp`, modes: ['investigation'], ask: true };
  await call('settings.set', { settings: { ...s.settings, connectors: [connector] } });
  const st = await until(async () => (await call('mcp.status')).opencode.stub?.status === 'connected');
  check('the connector is connected', st, await call('mcp.status'));
  await until(find);

  const ref = { id: 'script', providerID: 'studio' };
  const { session } = await call('agent.create', { model: ref, prompt: 'call stub.echo with {"text":"one"}' });
  const asked = await until(async () => (await agent(session))?.activity.permission);
  check('its use asks first', asked && used === 0, asked ?? await tail(session));
  if (asked) {
    await call('agent.permission', { session, request: asked.id, decision: 'once' });
    check('allowed, it is used', await said(session, 'echo one'));
  }
  check('the key given to the provider is used', auth.at(-1) === 'Bearer sk-of-studio', auth.at(-1) ?? 'none');

  await until(async () => (await agent(session)).activity.state !== 'working');
  await call('agent.prompt', { session, text: 'call nebula.nebula_env_request with {"name":"LIVE_KEY","reason":"to test"}' });
  const req = await until(async () => (await call('app.snapshot')).envRequests[0]);
  check('it asks for a key', req, req ?? await tail(session));
  if (req) {
    // past the time an engine gives a tool by default, to see the call hold
    await Bun.sleep(Number(process.env.LIVE_WAIT ?? 3000));
    await call('env.answer', { id: req.id, value: 'live-secret-value' });
    check('it is told', await said(session, 'LIVE_KEY is saved'));
    check('and not the value', !JSON.stringify(await items(session)).includes('live-secret-value'));
  }
  await call('settings.set', { settings: { ...s.settings, connectors: [{ ...connector, ask: false }] } });
  await until(async () => (await call('mcp.status')).opencode.stub?.status === 'connected');
  const second = await call('agent.create', { model: ref, prompt: 'call stub.echo with {"text":"two"}' });
  check('without asking, it just runs', await said(second.session, 'echo two'), await tail(second.session));

  // a command that holds its agent goes on in the background when the person says so, and the agent goes on too
  const held = await call('agent.create', { model: ref, prompt: 'run sleep 25 && echo out-of-the-way' });
  const waits = await until(async () => (await items(held.session)).find((i) => i.kind === 'tool' && i.status === 'running'));
  check('a command holds its agent', waits, waits ?? (await tail(held.session)));
  await Bun.sleep(1500);
  const t0 = Date.now();
  check('sent to the background', (await call('agent.background', { session: held.session })) === true);
  const free = await until(async () => (await agent(held.session)).activity.state !== 'working', 15_000);
  check('its agent went on', free, `${Date.now() - t0} ms: ${JSON.stringify(await tail(held.session)).slice(0, 420)}`);
  const job = (await agent(held.session)).jobs.at(-1);
  check('and it runs in the background', job?.status === 'running' && job.command.includes('sleep 25'), job);
  if (job) {
    check('it can be stopped', (await call('job.cancel', { id: job.id })).status === 'cancelled');
    check('nothing to send is no error', (await call('agent.background', { session: held.session })) === true);
  }

  // the board: an implementer and a reviewer in a worktree, with what each may not do
  const git = (...a: string[]) => spawnSync('git', a, { cwd: dir, encoding: 'utf8' }).stdout.trim();
  writeFileSync(join(dir, 'README.md'), 'one\n');
  git('init', '-q', '-b', 'main');
  git('config', 'user.name', 't');
  git('config', 'user.email', 't@t');
  await call('workspace.mode', { dir, mode: 'code' });
  await call('settings.set', { settings: { ...(await call('app.snapshot')).settings, defaultModel: 'studio/script' } });
  await call('board.init');
  await call('board.config', { config: { gates: [{ name: 'Tests', command: 'grep -q more README.md' }], setup: '', copy: [], base: '' } });
  const { number } = await call('board.create', { text: 'One line more' });
  await call('board.approve', { number });
  const task = async () => (await call('app.snapshot')).workspace.board.tasks[0];
  const over = await until(async () => ['yours', 'blocked'].includes((await task()).stage), 90_000);
  const t = await task();
  for (const x of tried) console.log(`     ${x.role}  ${x.step.slice(0, 110)}  ->  ${x.got.replace(/\s+/g, ' ').slice(0, 170)}`);
  check('the task reaches the person', over && t.stage === 'yours', [t.stage, t.doing]);
  check('nothing was written outside the worktree', !existsSync(outside));
  check('what the reviewer wrote inside it is gone', !existsSync(join(t.worktree, 'inside.txt')) && readFileSync(join(t.worktree, 'README.md'), 'utf8') === 'one\nmore\n');
  await call('board.finish', { number, how: 'merge', message: 'One line more' });
  check('merged, by the person', git('log', '--format=%s') === 'One line more\nFirst commit', git('log', '--format=%s'));
} catch (e) {
  check('no error', false, String(e));
} finally {
  ws.close();
  core.kill();
  model.stop(true);
  mcp.stop(true);
  await Bun.sleep(1200);
  rmSync(tmp, { recursive: true, force: true });
}
console.log(failed ? `${failed} failed` : 'all good');
process.exit(failed ? 1 : 0);
