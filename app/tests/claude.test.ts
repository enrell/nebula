// The Claude engine through nebula-core, as the window uses it, against stand-ins for Claude Code (fake-claude.mjs) and
// opencode (fake-opencode.ts). Run with `bun test tests/claude.test.ts` after `cargo build -p nebula-core`.
import { afterAll, beforeAll, expect, test } from 'bun:test';
import { execFileSync, spawn, spawnSync, type ChildProcess } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync, statSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const tmp = mkdtempSync(join(tmpdir(), 'nebula-claude-core-'));
const dir = join(tmp, 'lume');
const events: Json[] = [];
let opencode: ChildProcess;
let core: ChildProcess;
let ws: WebSocket;
let url = '';
let seq = 0;
const answers = new Map<number, (m: Json) => void>();

function line(p: ChildProcess, re: RegExp): Promise<string> {
  return new Promise((ok, no) => {
    let buf = '';
    const on = (d: Buffer) => {
      buf += d;
      const m = re.exec(buf);
      if (m) ok(m[1]);
    };
    p.stdout!.on('data', on);
    p.on('exit', () => no(new Error(`it ended: ${buf}`)));
  });
}

async function startCore(port: string) {
  core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', port, '--workspace', dir, '--claude', join(root, 'tests/fake-claude.mjs'), '--no-antigravity'], {
    stdio: ['ignore', 'pipe', process.env.NEBULA_LOG ? 'inherit' : 'ignore'],
    env: { ...process.env, HOME: tmp, XDG_CONFIG_HOME: join(tmp, '.config'), CLAUDE_CONFIG_DIR: join(tmp, '.claude'), NEBULA_CONFIG_DIR: join(tmp, 'config'), FAKE_CLAUDE_LOG: join(tmp, 'claude.log'), ANTHROPIC_API_KEY: 'sk-never-used' },
  });
  url = await line(core, /listening on (http\S+)/);
  const u = new URL(url);
  ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
  ws.onmessage = (e) => {
    const m = JSON.parse(String(e.data));
    if (m.event) events.push(m.event);
    else answers.get(m.id)?.(m);
  };
  await new Promise((ok) => (ws.onopen = ok));
  for (let i = 0; i < 200; i++) {
    const s = await call('app.snapshot');
    if (s.workspace && s.claude.status === 'ready') return s;
    await Bun.sleep(50);
  }
  throw new Error('Claude never became ready');
}

async function call(method: string, params: Json = {}): Promise<any> {
  const id = ++seq;
  const m = await new Promise<Json>((ok) => {
    answers.set(id, ok);
    ws.send(JSON.stringify({ id, method, params }));
  });
  if (m.error) throw new Error(m.error);
  return m.result;
}
/** why a call was refused. Not expect().rejects: bun runs the event loop inside it, which closes the socket the answers come by */
const refused = (c: Promise<unknown>): Promise<string> => c.then(() => '', (e: Error) => e.message);

const agent = async (session: string) => (await call('app.snapshot')).workspace.agents.find((a: Json) => a.session === session);
const items = async (session: string): Promise<Json[]> => (await call('agent.timeline', { session })).items;
async function until<T>(what: string, f: () => Promise<T | undefined | false>): Promise<T> {
  for (let i = 0; i < 200; i++) {
    const v = await f();
    if (v) return v;
    await Bun.sleep(40);
  }
  throw new Error(`never: ${what} ${JSON.stringify((await call('app.snapshot')).workspace?.agents.map((a: Json) => [a.session, a.activity])).slice(0, 900)}`);
}
const settled = (s: string, state = 'idle') => until(`${s} ${state}`, async () => ((await agent(s)).activity.state === state ? agent(s) : undefined));
const log = () => readFileSync(join(tmp, 'claude.log'), 'utf8').trim().split('\n').map((l) => JSON.parse(l) as Json);

let port = '';
let a = '';

beforeAll(async () => {
  mkdirSync(dir);
  writeFileSync(join(dir, 'README.md'), '# lume\n');
  const git = (...args: string[]) => spawnSync('git', ['-c', 'user.name=t', '-c', 'user.email=t@t', ...args], { cwd: dir });
  git('init', '-q');
  git('add', '.');
  git('commit', '-qm', 'first');
  opencode = spawn('bun', [join(root, 'tests/fake-opencode.ts'), '--port', String(4700 + Math.floor(Math.random() * 90)), '--speed', '50'], { stdio: ['ignore', 'pipe', 'ignore'] });
  port = await line(opencode, /listening on (http\S+)/);
});
afterAll(() => {
  ws?.close();
  core?.kill();
  opencode?.kill();
  rmSync(tmp, { recursive: true, force: true });
});

test('its models are listed beside opencode’s, and the plan without the account', async () => {
  const s = await startCore(port);
  const mine = s.workspace.models.filter((m: Json) => m.providerID === 'claude');
  expect(mine.map((m: Json) => m.id)).toEqual(['default', 'sonnet', 'haiku']);
  expect(mine[1].variants).toContain('max');
  expect(s.workspace.models.length).toBeGreaterThan(3);
  expect(s.claude.plan).toBe('Claude Max');
  expect(JSON.stringify(s)).not.toContain('example.com');
});

test('an agent on Claude: message, tool, context, limits, name; and nebula’s tools know who calls', async () => {
  a = (await call('agent.create', { goal: '', model: { id: 'sonnet', providerID: 'claude', variant: 'high' }, prompt: 'Look at the parser' })).session;
  expect(a).toStartWith('cc_');
  const v = await settled(a);
  expect(v).toMatchObject({ engine: 'claude', name: 'Look at the parser', mode: 'default', model: { id: 'sonnet', variant: 'high' } });
  const t = await items(a);
  expect(t.map((i) => i.kind)).toEqual(['user', 'tool', 'text']);
  expect(t[2].text).toBe('You said: Look at the parser');
  const c = await call('agent.context', { session: a });
  expect(c).toMatchObject({ max: 1000000 });
  expect(c.categories.length).toBe(4);
  const s = await call('app.snapshot');
  expect(s.claude.limits.unifiedWindows.seven_day.utilization).toBe(0.42);
  expect(s.workspace.models.find((m: Json) => m.id === 'sonnet').output).toBe(128000);
  const init = log().find((l) => l.initialize?.append)!.initialize;
  expect(init.append).toContain('nebula_agents');
  expect(init.mcp).toEqual(['nebula']);
  expect(log().filter((l) => l.start).every((l) => l.start.apiKey === false)).toBe(true);
  // a tool call that comes through the address given to this agent is this agent's; the window's token opens none
  const u = new URL(url);
  const tools = init.tools.split('?')[0];
  expect((await fetch(`http://${u.host}/mcp/${u.searchParams.get('token')}`, { method: 'POST', body: '{}' })).status).toBeGreaterThanOrEqual(400);
  const r = await fetch(`${tools}?session=${a}`, { method: 'POST', body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'nebula_agents', arguments: {} } }) });
  expect((await r.json()).result.content[0].text).toBe('You are the only agent in this workspace.');
});

test('permissions, questions and plans wait for the examiner', async () => {
  await call('agent.prompt', { session: a, text: 'push it (needs permission)' });
  let w = await settled(a, 'waiting');
  expect(w.activity.permission).toMatchObject({ action: 'Bash', resources: ['git push'] });
  await call('agent.permission', { session: a, request: w.activity.permission.id, decision: 'reject' });
  await settled(a);
  expect((await items(a)).at(-1)!.text).toBe('I did not push.');
  await call('agent.prompt', { session: a, text: 'ask me first' });
  w = await settled(a, 'waiting');
  const q = w.activity.permission.questions[0];
  await call('agent.permission', { session: a, request: w.activity.permission.id, decision: 'once', answers: { [q.question]: 'SQLite' } });
  await settled(a);
  expect((await items(a)).at(-1)!.text).toBe('Going with SQLite.');
  await call('agent.mode', { session: a, mode: 'plan' });
  await call('agent.prompt', { session: a, text: 'present a plan' });
  w = await settled(a, 'waiting');
  expect(w.activity.permission.plan).toContain('Read the parser');
  await call('agent.permission', { session: a, request: w.activity.permission.id, decision: 'once' });
  await settled(a);
  // two at once: the second waits behind the first, and answering one leaves the other
  await call('agent.mode', { session: a, mode: 'default' });
  await call('agent.prompt', { session: a, text: 'two at once' });
  w = await settled(a, 'waiting');
  const first = w.activity.permission.id;
  await call('agent.permission', { session: a, request: first, decision: 'once' });
  await Bun.sleep(100);
  w = await settled(a, 'waiting');
  expect(w.activity.permission.id).not.toBe(first);
  await call('agent.permission', { session: a, request: w.activity.permission.id, decision: 'once' });
  await settled(a);
  expect((await items(a)).at(-1)!.text).toBe('Both are done.');
  await call('agent.mode', { session: a, mode: 'bypassPermissions' });
  await call('agent.mode', { session: a, mode: 'plan' });
  expect(await refused(call('agent.mode', { session: a, mode: 'whatever' }))).toContain('unknown mode');
  // one made from a template has a role too, and is still the person's own
  const study = await call('agent.create', { template: 'study', model: { id: 'haiku', providerID: 'claude' }, mode: 'bypassPermissions' });
  await call('agent.mode', { session: study.session, mode: 'default' });
  await call('agent.mode', { session: study.session, mode: 'bypassPermissions' });
  await call('agent.archive', { session: study.session, archived: true });
});

test('images, a command, another model; an agent keeps its engine', async () => {
  await call('agent.prompt', { session: a, text: 'look', files: [{ name: 'shot.png', data: 'data:image/png;base64,iVBORw0KGgo=' }] });
  await settled(a);
  const t = await items(a);
  expect(t.at(-1)!.text).toBe('I see 1 image.');
  expect(t.filter((i) => i.kind === 'user').at(-1)!.files[0].image).toStartWith('data:image/png');
  await call('agent.model', { session: a, model: { id: 'haiku', providerID: 'claude' } });
  await call('agent.prompt', { session: a, command: 'review-pr', text: '12' });
  await settled(a);
  expect(log().filter((l) => l.prompt).at(-1)!.prompt).toMatchObject({ said: '/review-pr 12', model: 'haiku' });
  expect(await refused(call('agent.model', { session: a, model: { id: 'x', providerID: 'openai' } }))).toContain('runs on Claude Code');
  expect((await call('commands.list', { session: a })).map((c: Json) => c.name)).toContain('review-pr');
});

test('a subagent and a command left running show under the agent, and stop', async () => {
  await call('agent.prompt', { session: a, text: 'use a subagent' });
  let v = await settled(a);
  expect(v.subagents).toHaveLength(1);
  expect(v.subagents[0]).toMatchObject({ agent: 'Explore', status: 'completed', title: 'Find the callers' });
  expect((await items(v.subagents[0].session)).map((i) => i.kind)).toEqual(['tool', 'text']);
  await call('agent.prompt', { session: a, text: 'start it in the background' });
  v = await settled(a);
  expect(v.jobs[0]).toMatchObject({ kind: 'shell', status: 'running' });
  expect(await call('job.cancel', { id: v.jobs[0].id })).toEqual({ status: 'cancelled' });
});

test('a command that holds the agent goes on in the background, and so does the agent', async () => {
  await call('agent.prompt', { session: a, text: 'wait for the build' });
  await until('it waits', async () => (await items(a)).find((i) => i.kind === 'tool' && i.name === 'Bash' && i.status === 'running'));
  // a command its agent waits for is no background work yet
  expect((await agent(a)).jobs.some((j: Json) => j.command === 'npm run build')).toBe(false);
  expect(await call('agent.background', { session: a })).toBe(true);
  const v = await settled(a);
  expect((await items(a)).at(-1)!.text).toBe('It builds by itself now.');
  const job = v.jobs.find((j: Json) => j.command === 'npm run build');
  expect(job).toMatchObject({ kind: 'shell', status: 'running' });
  expect(await call('job.cancel', { id: job.id })).toEqual({ status: 'cancelled' });
  // it waits for nothing now
  expect(await call('agent.background', { session: a })).toBe(false);
});

test('two work at once and the third waits; an interrupt frees its place', async () => {
  const make = async (text: string) => (await call('agent.create', { model: { id: 'haiku', providerID: 'claude' }, prompt: text })).session as string;
  const b = await make('work slowly');
  const c = await make('work slowly');
  await settled(b, 'working');
  await settled(c, 'working');
  const d = await make('third');
  expect((await items(d))[0].status).toBe('queued');
  await call('agent.interrupt', { session: b });
  await settled(b, 'stopped');
  await settled(d);
  expect((await items(d))[0].status).toBeUndefined();
  await call('agent.interrupt', { session: c });
  for (const s of [b, c, d]) await call('agent.archive', { session: s });
});

test('nebula starts again: the conversation, the subagent and the model are there, and it goes on', async () => {
  const before = (await items(a)).filter((i) => i.kind === 'text').map((i) => i.text);
  ws.close();
  core.kill();
  await new Promise((ok) => core.on('exit', ok));
  await startCore(port);
  expect((await items(a)).filter((i) => i.kind === 'text').map((i) => i.text)).toEqual(before);
  const v = await agent(a);
  expect(v.model.id).toBe('haiku');
  expect(v.subagents).toHaveLength(1);
  await call('agent.prompt', { session: a, text: 'are you still there' });
  await settled(a);
  expect(log().filter((l) => l.start?.session === a.slice(3)).at(-1)!.start.resumed).toBe(true);
  const rows = await call('sessions.browse', { all: false });
  expect(rows.filter((r: Json) => r.engine === 'claude').map((r: Json) => r.id)).toContain(a);
});

test('what it wrote, as git sees it', async () => {
  await call('agent.prompt', { session: a, text: 'write a file' });
  await settled(a);
  const { files } = await call('agent.diff', { session: a });
  expect(files.map((f: Json) => [f.file, f.status, f.additions])).toEqual([['notes.md', 'added', 1]]);
});

test('two workspaces at once: the one out of view keeps working, and calls reach the right one', async () => {
  const other = join(tmp, 'billing');
  mkdirSync(other);
  await call('agent.prompt', { session: a, text: 'work slowly' });
  await settled(a, 'working');
  const s = await call('workspace.open', { dir: other });
  expect(s.workspace.dir).toBe(other);
  expect(s.projects.map((p: Json) => p.name)).toEqual(['lume', 'billing']);
  const there = async (session: string) => (await call('app.snapshot')).projects.flatMap((p: Json) => p.agents).find((x: Json) => x.session === session);
  expect((await there(a)).activity.state).toBe('working');
  const { session: b } = await call('agent.create', { model: { id: 'haiku', providerID: 'claude' }, prompt: 'hello from billing' });
  await settled(b);
  // an agent of each has the same letter, and each one's tools and calls stay in its own workspace
  expect((await agent(b)).letter).toBe('A');
  await call('agent.interrupt', { session: a });
  await until('the first one stopped', async () => (await there(a)).activity.state === 'stopped');
  expect(events.filter((e) => e.type === 'agent' && e.agent.session === a).every((e) => e.dir === dir)).toBe(true);
  // back in view at once, with its conversation
  const back = await call('workspace.open', { dir });
  expect(back.workspace.agents.map((x: Json) => x.session)).toContain(a);
  expect((await call('agent.prompt', { session: b, text: 'still there' })).id).toBeTruthy();
  await until('billing answered', async () => (await items(b)).some((i) => i.text?.includes('still there') && i.kind === 'text'));
  // resuming a session that is an agent of the other one brings that one into view
  await call('agent.adopt', { session: b });
  expect((await call('app.snapshot')).workspace.dir).toBe(other);
  const closed = await call('workspace.close', { dir: other });
  expect(closed.workspace.dir).toBe(dir);
  expect(closed.projects).toHaveLength(1);
});

test('without opencode, a workspace opens for Claude agents, and says why', async () => {
  ws.close();
  core.kill();
  await new Promise((ok) => core.on('exit', ok));
  const s = await startCore('http://127.0.0.1:9');
  expect(s.workspace.server.status).toBe('failed');
  expect(s.workspace.server.error).toContain('no opencode server answers');
  const { session } = await call('agent.create', { prompt: 'hello' });
  expect(session.startsWith('cc_')).toBe(true);
  await settled(session);
  expect(await refused(call('server.restart'))).toContain('no opencode server');
});

// ---- opencode's providers, the person's variables and connectors (the engine's own home is a throw-away one)

test('providers: a key, a sign-in, a custom one seen before it is written', async () => {
  ws.close();
  core.kill();
  await new Promise((ok) => core.on('exit', ok));
  await startCore(port);
  const list = async () => (await call('providers.list')).providers as Json[];
  expect((await list()).find((p) => p.id === 'deepseek')).toMatchObject({ name: 'DeepSeek', active: false, connections: [] });
  const model = async (id: string) => (await call('app.snapshot')).workspace.models.find((m: Json) => m.providerID === id);
  expect(await model('deepseek')).toBeUndefined();
  expect(await refused(call('providers.key', { id: 'deepseek', key: 'bad' }))).toContain('this key was refused');
  await call('providers.key', { id: 'deepseek', key: 'sk-secret-key' });
  expect(await model('deepseek')).toMatchObject({ id: 'deepseek-flash', context: 1048576, output: 393216, image: true, cost: { input: 0.15, output: 0.6 } });
  const on = (await list()).find((p) => p.id === 'deepseek')!;
  expect(on).toMatchObject({ active: true });
  expect(JSON.stringify(on)).not.toContain('sk-secret');
  await call('providers.disconnect', { credential: on.connections[0].id });
  expect(await model('deepseek')).toBeUndefined();

  const signin = await call('providers.signin', { id: 'xai', method: 'device' });
  expect(signin.url).toStartWith('https://');
  expect((await call('providers.signin.status', { id: 'xai', attempt: signin.attemptID })).status).toBe('pending');
  expect((await call('providers.signin.status', { id: 'xai', attempt: signin.attemptID })).status).toBe('complete');

  const provider = { id: 'studio', name: 'LM Studio', baseURL: 'http://127.0.0.1:1234/v1', models: [{ id: 'qwen', context: 32000, output: 4000 }] };
  const seen = await call('providers.custom', { provider });
  expect(seen.before).toBe('');
  expect(seen.after).toContain('"studio"');
  expect(await refused(call('providers.custom', { provider, save: true, before: 'something else' }))).toContain('changed meanwhile');
  await call('providers.custom', { provider, save: true, before: seen.before });
  expect(readFileSync(seen.file, 'utf8')).toBe(seen.after);
  expect(await model('studio')).toMatchObject({ id: 'qwen', context: 32000 });
  expect((await list()).find((p) => p.id === 'studio')).toMatchObject({ custom: true });
  const gone = await call('providers.custom', { remove: 'studio' });
  const done = await call('providers.custom', { remove: 'studio', save: true, before: gone.before });
  expect(readFileSync(done.backup, 'utf8')).toBe(seen.after);
});

test('an agent asks for a key: saved, it is told so and never the value', async () => {
  const value = `sk-very-secret-'$HOME"`;
  const { session } = await call('agent.create', { model: { id: 'big-pickle', providerID: 'opencode' }, prompt: 'this needs the key LUME_API_KEY' });
  const asked = await until('it asks', async () => (await call('app.snapshot')).envRequests[0]);
  expect(asked).toMatchObject({ name: 'LUME_API_KEY', session, link: 'https://example.com/keys' });
  await call('env.answer', { id: asked.id, value });
  await until('it is told', async () => (await items(session)).some((i) => i.text?.includes('LUME_API_KEY is saved')));
  await until('it stops', async () => (await agent(session)).activity.state !== 'working');
  expect(JSON.stringify(await items(session))).not.toContain('very-secret');
  expect(JSON.stringify(events)).not.toContain('very-secret');
  expect(await call('env.list')).toEqual([{ name: 'LUME_API_KEY', hint: 'OME"' }]);
  expect(await call('env.reveal', { name: 'LUME_API_KEY' })).toBe(value);
  const file = join(tmp, '.config/nebula/env.sh');
  expect(statSync(file).mode & 0o777).toBe(0o600);
  expect(spawnSync('sh', ['-c', `. ${file}; printf %s "$LUME_API_KEY"`]).stdout.toString()).toBe(value);
  // a new Claude agent has it, and what nebula removes stays out
  const before = log().length;
  const { session: c } = await call('agent.create', { model: { id: 'haiku', providerID: 'claude' }, prompt: 'hello' });
  await settled(c);
  expect(log().slice(before).find((l) => l.start)!.start.env.LUME_API_KEY).toBe(true);

  await call('agent.prompt', { session, text: 'this needs the key OTHER_KEY' });
  const second = await until('it asks again', async () => (await call('app.snapshot')).envRequests[0]);
  await call('env.answer', { id: second.id });
  await until('it is told', async () => (await items(session)).some((i) => i.text?.includes('closed the request for OTHER_KEY')));
  await until('it stops', async () => (await agent(session)).activity.state !== 'working');
  await call('agent.prompt', { session, text: 'this needs the key LD_PRELOAD' });
  await until('refused', async () => (await items(session)).some((i) => i.text?.includes('so nebula does not set it')));
  expect((await call('app.snapshot')).envRequests).toEqual([]);
  expect(await refused(call('env.set', { name: 'ANTHROPIC_API_KEY', value: 'x' }))).toContain('bill an API account');
  await call('env.remove', { name: 'LUME_API_KEY' });
  expect(await call('env.list')).toEqual([]);
});

test('connectors: both engines get them, in the modes they are on for', async () => {
  const s = await call('app.snapshot');
  const higgsfield = { id: 'higgsfield', name: 'Higgsfield', url: 'https://mcp.higgsfield.ai/mcp', modes: ['investigation'], ask: true };
  expect(await refused(call('settings.set', { settings: { ...s.settings, connectors: [{ ...higgsfield, url: 'http://elsewhere.com' }] } }))).toContain('https://');
  await call('settings.set', { settings: { ...s.settings, connectors: [higgsfield] } });
  const st = await until('opencode has it', async () => (await call('mcp.status')).opencode.higgsfield);
  expect(st).toMatchObject({ status: 'needs_auth', integration: 'mcp_higgsfield' });
  const before = log().length;
  const { session } = await call('agent.create', { model: { id: 'haiku', providerID: 'claude' }, prompt: 'hello' });
  await settled(session);
  const init = () => log().slice(before).filter((l) => l.initialize).at(-1)!.initialize;
  expect(init()).toMatchObject({ mcp: ['higgsfield', 'nebula'], ask: ['mcp__higgsfield'] });
  await call('settings.set', { settings: { ...s.settings, connectors: [{ ...higgsfield, modes: ['games'] }] } });
  await until('opencode lost it', async () => !(await call('mcp.status')).opencode.higgsfield);
  await call('agent.prompt', { session, text: 'and now' });
  await settled(session);
  expect(init().mcp).toEqual(['nebula']);
  expect(log().filter((l) => l.start).at(-1)!.start.args.join(' ')).toContain('mcp__higgsfield');
});

test('a folder’s kind of work: its agents’ instructions, tools and default model', async () => {
  const other = join(tmp, 'parser');
  mkdirSync(other);
  const settings = (await call('app.snapshot')).settings;
  await call('settings.set', { settings: { ...settings, modes: { code: { model: 'claude/haiku', variant: '' } } } });
  let snap = await call('workspace.open', { dir: other, mode: 'code' });
  expect(snap.workspace.mode).toBe('code');
  expect(snap.workspace.playbooks.map((p: Json) => p.id)).not.toContain('new-investigation');
  // no model named: the mode's own, so it runs on Claude
  const s = (await call('agent.create', { name: 'Parser', prompt: 'hello' })).session;
  expect(s).toMatch(/^cc_/);
  const init = () => log().filter((l) => l.initialize).at(-1)!.initialize;
  await settled(s);
  expect(init().append).toContain('coding agents of nebula');
  expect(init().append).not.toContain('nebula_catalog');
  const at = init().tools.split('?')[0];
  const tools = async (mode: string) => {
    const r = await fetch(`${at}?mode=${mode}`, { method: 'POST', body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/list' }) });
    return (await r.json()).result.tools.map((t: Json) => t.name);
  };
  expect(await tools('code')).not.toContain('nebula_catalog_put');
  expect(await tools('investigation')).toContain('nebula_catalog_put');

  // for something else: the same agent, told so
  snap = await call('workspace.mode', { dir: other, mode: 'games' });
  expect([snap.workspace.mode, snap.workspace.agents.length, snap.settings.folderModes[other]]).toEqual(['games', 1, 'games']);
  await call('agent.prompt', { session: s, text: 'again' });
  await until('told', async () => init().append.includes('making a game') || (await items(s)).some((i) => String(i.text).includes('making a game')) || log().some((l) => String(l.prompt?.said).includes('making a game')));
  // an Unreal game: its agents are told how its assets change, and get the editor's tools
  writeFileSync(join(other, 'Parser.uproject'), '{"EngineAssociation": "5.9"}');
  mkdirSync(join(other, 'Saved'));
  writeFileSync(join(other, 'Saved', 'huge.bin'), 'x');
  const kept = snap.settings.connectors;
  snap = await call('settings.set', { settings: { ...snap.settings, connectors: [...kept, { id: 'unreal', name: 'Unreal Editor', url: 'http://127.0.0.1:9/mcp', modes: ['games'], ask: false }] } });
  expect(snap.workspace.game).toBe('unreal');
  await settled((await call('agent.create', { name: 'Level', model: { id: 'haiku', providerID: 'claude' }, prompt: 'hello' })).session);
  expect(init().append).toContain('Unreal Engine project');
  expect(init().mcp).toContain('unreal');
  await call('settings.set', { settings: { ...snap.settings, connectors: kept } });
  // what the engine writes for itself stays out of the first commit
  execFileSync('git', ['init', '-q', '-b', 'main'], { cwd: other });
  for (const [k, v] of [['user.name', 't'], ['user.email', 't@t']]) execFileSync('git', ['config', k, v], { cwd: other });
  await call('board.init');
  expect(execFileSync('git', ['ls-files'], { cwd: other }).toString().trim()).toBe('Parser.uproject');
  // it stays so, whatever it is opened from
  await call('workspace.close', { dir: other });
  expect((await call('workspace.open', { dir: other, mode: 'code' })).workspace.mode).toBe('games');
  // the conversations about no folder have one of nebula's own
  snap = await call('workspace.general');
  expect([snap.workspace.dir, snap.workspace.mode]).toEqual([snap.generalDir, 'general']);
  expect(snap.generalDir.startsWith(join(tmp, 'config'))).toBe(true);
  expect((await call('workspace.leave')).workspace).toBeNull();
  await call('workspace.open', { dir });
});
