// Going back to before a message, on the three engines, through nebula-core and against the stand-ins for each program:
// the conversation, the files, what somebody else changed, and undoing it.
import { afterAll, beforeAll, describe, expect, test } from 'bun:test';
import { spawn, type ChildProcess } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const tmp = mkdtempSync(join(tmpdir(), 'nebula-rewind-'));
const dir = join(tmp, 'lume');
let opencode: ChildProcess;
let core: ChildProcess;
let ws: WebSocket;
let port = '';
let seq = 0;
const answers = new Map<number, (m: Json) => void>();

function line(p: ChildProcess, re: RegExp): Promise<string> {
  return new Promise((ok, no) => {
    let buf = '';
    p.stdout!.on('data', (d) => {
      const m = re.exec((buf += d));
      if (m) ok(m[1]);
    });
    p.on('exit', () => no(new Error(`it ended: ${buf}`)));
  });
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
async function until<T>(what: string, f: () => Promise<T | undefined | false>): Promise<T> {
  for (let i = 0; i < 250; i++) {
    const v = await f();
    if (v) return v;
    await Bun.sleep(40);
  }
  throw new Error(`never: ${what}`);
}
async function start() {
  core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', port, '--workspace', dir, '--claude', join(root, 'tests/fake-claude.mjs'), '--antigravity', join(root, 'tests/fake-agy.mjs')], {
    stdio: ['ignore', 'pipe', process.env.NEBULA_LOG ? 'inherit' : 'ignore'],
    env: { ...process.env, HOME: tmp, XDG_CONFIG_HOME: join(tmp, '.config'), CLAUDE_CONFIG_DIR: join(tmp, '.claude'), NEBULA_CONFIG_DIR: join(tmp, 'config'), FAKE_CLAUDE_LOG: join(tmp, 'claude.log'), FAKE_AGY_LOG: join(tmp, 'agy.log') },
  });
  const u = new URL(await line(core, /listening on (http\S+)/));
  ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
  ws.onmessage = (e) => {
    const m = JSON.parse(String(e.data));
    if (!m.event) answers.get(m.id)?.(m);
  };
  await new Promise((ok) => (ws.onopen = ok));
  await until('every engine is ready', async () => {
    const s = await call('app.snapshot');
    return s.workspace?.server.status === 'running' && s.claude.status === 'ready' && s.antigravity.status === 'ready';
  });
}
async function stop() {
  ws.close();
  const gone = new Promise((ok) => core.on('exit', ok));
  core.kill();
  await gone;
}

const agent = async (session: string) => (await call('app.snapshot')).workspace.agents.find((a: Json) => a.session === session);
const items = async (session: string): Promise<Json[]> => (await call('agent.timeline', { session })).items;
const said = async (session: string) => (await items(session)).filter((i) => i.kind === 'user').map((i) => i.text);
const message = async (session: string, text: string) => (await items(session)).findLast((i) => i.kind === 'user' && i.text === text)!.id;
// done, or done with a question at the end of its answer
const settled = (s: string) =>
  until(`${s} rests`, async () => {
    const { state, question } = (await agent(s)).activity;
    return ['idle', 'stopped'].includes(state) || (state === 'waiting' && question);
  });
const say = async (session: string, text: string) => {
  await call('agent.prompt', { session, text });
  await until(`it answers ${text}`, async () => (await items(session)).at(-1)?.kind === 'text' && (await said(session)).at(-1) === text);
  await settled(session);
};
const make = async (model: Json | undefined, prompt: string) => {
  const { session } = await call('agent.create', { ...(model ? { model } : {}) });
  await say(session, prompt);
  return session as string;
};
const read = (f: string) => (existsSync(join(dir, f)) ? readFileSync(join(dir, f), 'utf8').trim() : null);
const log = (f: string) => readFileSync(join(tmp, f), 'utf8').trim().split('\n').map((l) => JSON.parse(l) as Json);

beforeAll(async () => {
  mkdirSync(dir);
  writeFileSync(join(dir, 'README.md'), '# lume\n');
  opencode = spawn('bun', [join(root, 'tests/fake-opencode.ts'), '--port', String(4500 + Math.floor(Math.random() * 90)), '--speed', '50'], { stdio: ['ignore', 'pipe', 'ignore'] });
  port = await line(opencode, /listening on (http\S+)/);
  await start();
});
afterAll(() => {
  ws?.close();
  core?.kill();
  opencode?.kill();
  if (process.env.KEEP) console.log(tmp);
  else rmSync(tmp, { recursive: true, force: true });
});

const ENGINES: [string, Json | undefined][] = [['opencode', undefined], ['claude', { id: 'haiku', providerID: 'claude' }], ['antigravity', { id: 'gemini-4-hydrogen', providerID: 'antigravity' }]];
describe.each(ENGINES)('%s', (engine, model) => {
  let a = '';
  const f = `${engine}.txt`;

  test('the conversation and the files go back, and forth', async () => {
    a = await make(model, `put one in ${f}`);
    expect((await agent(a)).engine).toBe(engine);
    await say(a, `put two in ${f}`);
    await say(a, `put new in new-${f}`);
    const all = (await items(a)).map((i) => [i.kind, i.text]);
    const id = await message(a, `put two in ${f}`);
    const plan = await call('agent.rewind', { session: a, message: id, dry: true });
    expect(plan).toMatchObject({ known: true, aside: [], files: [{ path: f, how: 'restore', other: false }, { path: `new-${f}`, how: 'remove', other: false }].sort((x, y) => (x.path < y.path ? -1 : 1)) });
    expect(read(f)).toBe('two');
    expect(await call('agent.rewind', { session: a, message: id, files: true })).toEqual({ failed: [] });
    expect([read(f), read(`new-${f}`)]).toEqual(['one', null]);
    expect(await said(a)).toEqual([`put one in ${f}`]);
    expect((await agent(a)).rewound).toBeTruthy();

    await call('agent.unrewind', { session: a });
    expect([read(f), read(`new-${f}`)]).toEqual(['two', 'new']);
    expect((await items(a)).map((i) => [i.kind, i.text])).toEqual(all);
    expect((await agent(a)).rewound).toBeUndefined();
    expect(await refused(call('agent.unrewind', { session: a }))).toContain('nothing to undo');
  });

  test('it goes on from there, and what was gone back over is gone', async () => {
    await call('agent.rewind', { session: a, message: await message(a, `put two in ${f}`), files: true });
    await say(a, `put three in ${f}`);
    expect(await said(a)).toEqual([`put one in ${f}`, `put three in ${f}`]);
    expect(read(f)).toBe('three');
    expect((await agent(a)).rewound).toBeUndefined();
    // the messages kept from before still have their files, whatever ids they have now
    const plan = await call('agent.rewind', { session: a, message: await message(a, `put one in ${f}`), dry: true });
    expect(plan.files).toEqual([{ path: f, how: 'remove', other: false }]);
  });

  test('only the conversation, and what somebody else changed', async () => {
    await say(a, `put four in ${f}`);
    writeFileSync(join(dir, f), 'four, and mine\n');
    const back = async (more: Json) => call('agent.rewind', { session: a, message: await message(a, `put four in ${f}`), ...more });
    expect((await back({ dry: true })).files).toEqual([{ path: f, how: 'restore', other: true }]);
    await back({ files: true });
    expect(read(f)).toBe('four, and mine');
    await call('agent.unrewind', { session: a });
    await back({ files: true, others: true });
    expect(read(f)).toBe('three');
    await call('agent.unrewind', { session: a });
    expect(read(f)).toBe('four, and mine');
    await back({ files: false });
    expect(read(f)).toBe('four, and mine');
    expect(await said(a)).toHaveLength(2);
  });

  test('nebula starts again: it is where it was, and goes back to the start', async () => {
    await stop();
    await start();
    expect(await said(a)).toEqual([`put one in ${f}`, `put three in ${f}`]);
    expect((await agent(a)).rewound).toBeTruthy();
    const first = await message(a, `put one in ${f}`);
    // the file has the person's words in it now
    await call('agent.rewind', { session: a, message: first, files: true, others: true });
    expect(await items(a)).toEqual([]);
    expect(read(f)).toBeNull();
    expect((await agent(a)).goal).toBe('');
    await say(a, 'hello again');
    expect(await said(a)).toEqual(['hello again']);
    const v = await agent(a);
    expect(v.goal).toBe('hello again');
    const rows = (await call('sessions.browse', { all: false })).filter((r: Json) => (r.engine ?? 'opencode') === engine && r.agent === v.letter);
    expect(rows.map((r: Json) => r.id)).toEqual([a]);
  });
});

test('an agent at work stops first', async () => {
  const s = await make(ENGINES[1][1], 'put calm in busy.txt');
  await call('agent.prompt', { session: s, text: 'put slowly in busy.txt slowly' });
  await until('it wrote', async () => read('busy.txt') === 'slowly');
  await call('agent.rewind', { session: s, message: await message(s, 'put slowly in busy.txt slowly'), files: true });
  expect(read('busy.txt')).toBe('calm');
  expect((await agent(s)).activity.state).toBe('idle');
  expect(await said(s)).toEqual(['put calm in busy.txt']);
});

test('two agents in the same folder: each one’s own', async () => {
  const one = await make(ENGINES[1][1], 'put a in one.txt');
  const two = await make(undefined, 'put b in two.txt');
  await call('agent.prompt', { session: one, text: 'put slowly in one.txt slowly' });
  await until('it wrote', async () => read('one.txt') === 'slowly');
  await say(two, 'put c in two.txt');
  const plan = await call('agent.rewind', { session: one, message: await message(one, 'put slowly in one.txt slowly'), dry: true });
  expect(plan.files).toEqual([{ path: 'one.txt', how: 'restore', other: false }]);
  await call('agent.interrupt', { session: one });
  await settled(one);
});

test('Claude goes on in a copy and leaves the first as it was; Antigravity is told what was said', async () => {
  const claude = await make(ENGINES[1][1], 'first thing');
  await say(claude, 'second thing');
  await call('agent.rewind', { session: claude, message: await message(claude, 'second thing'), files: true });
  await say(claude, 'another thing');
  const started = log('claude.log').findLast((l) => l.start?.resumed)!.start;
  expect(started.session).not.toBe(claude.slice(3));
  const agy = await make(ENGINES[2][1], 'first thing');
  await say(agy, 'second thing');
  await call('agent.rewind', { session: agy, message: await message(agy, 'second thing'), files: true });
  await say(agy, 'another thing');
  const told = JSON.stringify(log('agy.log').findLast((l) => l.prompt)!.prompt.content);
  expect(told).toContain('User: first thing');
  expect(told).toContain('You: You said: first thing');
  expect(told).not.toContain('second thing');
  expect((await items(agy)).every((i) => !i.text?.includes('<context'))).toBe(true);
});
