// The Claude engine through nebula-core, as the window uses it, against stand-ins for Claude Code (fake-claude.mjs) and
// opencode (fake-opencode.ts). Run with `bun test tests/claude.test.ts` after `cargo build -p nebula-core`.
import { afterAll, beforeAll, expect, test } from 'bun:test';
import { spawn, spawnSync, type ChildProcess } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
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
  core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', port, '--workspace', dir, '--claude', join(root, 'tests/fake-claude.mjs')], {
    stdio: ['ignore', 'pipe', process.env.NEBULA_LOG ? 'inherit' : 'ignore'],
    env: { ...process.env, HOME: tmp, CLAUDE_CONFIG_DIR: join(tmp, '.claude'), NEBULA_CONFIG_DIR: join(tmp, 'config'), FAKE_CLAUDE_LOG: join(tmp, 'claude.log'), ANTHROPIC_API_KEY: 'sk-never-used' },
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

const agent = async (session: string) => (await call('app.snapshot')).workspace.agents.find((a: Json) => a.session === session);
const items = async (session: string): Promise<Json[]> => (await call('agent.timeline', { session })).items;
async function until<T>(what: string, f: () => Promise<T | undefined | false>): Promise<T> {
  for (let i = 0; i < 200; i++) {
    const v = await f();
    if (v) return v;
    await Bun.sleep(40);
  }
  throw new Error(`never: ${what}`);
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
  expect(init.append).toContain('nebula_live');
  expect(init.mcp).toEqual(['nebula']);
  expect(log().filter((l) => l.start).every((l) => l.start.apiKey === false)).toBe(true);
  // a tool call that comes through the address given to this agent is this agent's
  const u = new URL(url);
  const r = await fetch(`http://${u.host}/mcp/${u.searchParams.get('token')}?session=${a}`, { method: 'POST', body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'nebula_live', arguments: { text: 'Reading the parser', state: 'trying' } } }) });
  expect((await r.json()).result.isError).toBeFalsy();
  expect((await agent(a)).live.at(-1).text).toBe('Reading the parser');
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
  expect(call('agent.mode', { session: a, mode: 'bypassPermissions' })).rejects.toThrow('unknown mode');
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
  expect(call('agent.model', { session: a, model: { id: 'x', providerID: 'openai' } })).rejects.toThrow('runs on Claude Code');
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
  await expect(call('server.restart')).rejects.toThrow('no opencode server');
});
