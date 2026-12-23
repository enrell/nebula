// The Antigravity engine through nebula-core, as the window uses it, against a stand-in for `agy acp` (fake-agy.mjs).
// Run with `bun test tests/antigravity.test.ts` after `cargo build -p nebula-core`.
import { afterAll, beforeAll, expect, test } from 'bun:test';
import { spawn, spawnSync, type ChildProcess } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const tmp = mkdtempSync(join(tmpdir(), 'nebula-agy-core-'));
const dir = join(tmp, 'lume');
const events: Json[] = [];
let opencode: ChildProcess;
let core: ChildProcess;
let ws: WebSocket;
let seq = 0;
const answers = new Map<number, (m: Json) => void>();
const MODEL = { id: 'gemini-4-hydrogen', providerID: 'antigravity' };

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
async function start(status = 'ready') {
  core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', port, '--workspace', dir, '--no-claude', '--antigravity', join(root, 'tests/fake-agy.mjs')], {
    stdio: ['ignore', 'pipe', process.env.NEBULA_LOG ? 'inherit' : 'ignore'],
    env: { ...process.env, HOME: tmp, XDG_CONFIG_HOME: join(tmp, '.config'), FAKE_AGY_LOG: join(tmp, 'agy.log'), NEBULA_CONFIG_DIR: join(tmp, 'config') },
  });
  const u = new URL(await line(core, /listening on (http\S+)/));
  ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
  ws.onmessage = (e) => {
    const m = JSON.parse(String(e.data));
    if (m.event) events.push(m.event);
    else answers.get(m.id)?.(m);
  };
  await new Promise((ok) => (ws.onopen = ok));
  for (let i = 0; i < 200; i++) {
    const s = await call('app.snapshot');
    if (s.workspace && s.antigravity.status === status) return s;
    await Bun.sleep(50);
  }
  throw new Error(`Antigravity never became ${status}: ${JSON.stringify((await call('app.snapshot')).antigravity)}`);
}
async function stop() {
  ws.close();
  const gone = new Promise((ok) => core.on('exit', ok));
  core.kill();
  await gone;
}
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
const log = () => readFileSync(join(tmp, 'agy.log'), 'utf8').trim().split('\n').map((l) => JSON.parse(l) as Json);
const make = async (prompt: string, more: Json = {}) => (await call('agent.create', { model: MODEL, prompt, ...more })).session as string;
const last = async (s: string) => (await items(s)).at(-1)!;

let port = '';
let a = '';

beforeAll(async () => {
  mkdirSync(dir);
  writeFileSync(join(dir, 'README.md'), '# lume\n');
  const git = (...args: string[]) => spawnSync('git', ['-c', 'user.name=t', '-c', 'user.email=t@t', ...args], { cwd: dir });
  git('init', '-q');
  git('add', '.');
  git('commit', '-qm', 'first');
  opencode = spawn('bun', [join(root, 'tests/fake-opencode.ts'), '--port', String(4600 + Math.floor(Math.random() * 90)), '--speed', '50'], { stdio: ['ignore', 'pipe', 'ignore'] });
  port = await line(opencode, /listening on (http\S+)/);
});
afterAll(() => {
  ws?.close();
  core?.kill();
  opencode?.kill();
  rmSync(tmp, { recursive: true, force: true });
});

test('its models are listed with their efforts, and the plan', async () => {
  const s = await start();
  const mine = s.workspace.models.filter((m: Json) => m.providerID === 'antigravity');
  expect(mine.map((m: Json) => [m.id, m.variants.length])).toEqual([['gemini-4-neon', 4], ['gemini-4-hydrogen', 3], ['gemini-pro-orchestrator', 0]]);
  expect(s.antigravity.plan).toBe('Google AI Pro');
  // the window that asks does not promise what it does not do
  expect(log().find((l) => l.initialize)!.initialize.clientCapabilities).toEqual({ elicitation: { form: {} } });
});

test('an agent: message, reasoning, tool, context, name, and what it is told', async () => {
  a = await make('think about the parser', { model: { ...MODEL, variant: 'low' }, mode: 'acceptEdits' });
  expect(a).toStartWith('ag_');
  const v = await settled(a);
  expect(v).toMatchObject({ engine: 'antigravity', name: 'think about the parser', mode: 'acceptEdits', model: { id: 'gemini-4-hydrogen', variant: 'low' } });
  // its maker leaves working without questions to its own terminal
  expect(await refused(call('agent.mode', { session: a, mode: 'bypassPermissions' }))).toContain('unknown mode');
  const t = await items(a);
  expect(t.map((i) => i.kind)).toEqual(['user', 'reasoning', 'tool', 'text']);
  expect(t[2]).toMatchObject({ name: 'Bash', status: 'completed', output: 'README.md\n', input: { command: 'ls' } });
  expect(t[3].text).toBe('You said: think about the parser');
  expect(await call('agent.context', { session: a })).toMatchObject({ total: 21000, max: 1048576 });
  const opened = log().findLast((l) => l.open)!.open;
  expect(opened.servers.map((s: Json) => s.name)).toEqual(['nebula']);
  expect(opened.eager).toEqual(['nebula']);
  expect(opened.append.length).toBeGreaterThan(50);
  expect(log().findLast((l) => l.prompt)!.prompt).toMatchObject({ model: 'gemini-4-hydrogen', effort: 'low', mode: 'accept-edits' });
  expect((await call('commands.list', { session: a })).map((c: Json) => c.name)).toEqual(['compact', 'plan']);
});

test('commands ask, and one allowed for the conversation is not asked about again', async () => {
  await call('agent.prompt', { session: a, text: 'it needs permission' });
  let w = await settled(a, 'waiting');
  expect(w.activity.permission).toMatchObject({ action: 'Bash', resources: ['npm test'], always: true });
  await call('agent.permission', { session: a, request: w.activity.permission.id, decision: 'always' });
  await settled(a);
  expect((await last(a)).text).toBe('The tests pass.');
  const asked = events.filter((e) => e.type === 'agent' && e.agent?.activity?.permission).length;
  await call('agent.prompt', { session: a, text: 'it needs permission again' });
  await until('the second one', async () => (await items(a)).filter((i) => i.text === 'The tests pass.').length === 2);
  expect(events.filter((e) => e.type === 'agent' && e.agent?.activity?.permission).length).toBe(asked);
  // refused with words, it goes on from them; with none, its turn is over
  const b = await make('it needs permission');
  w = await settled(b, 'waiting');
  await call('agent.permission', { session: b, request: w.activity.permission.id, decision: 'reject', message: 'run it by hand' });
  await until('it goes on', async () => (await last(b)).kind === 'text');
  await settled(b);
  expect(JSON.stringify(log().findLast((l) => l.prompt)!.prompt.content)).toContain('run it by hand');
  expect((await items(b)).filter((i) => i.kind === 'user').length).toBe(1);
  await call('agent.archive', { session: b });
});

test('its questions, and nebula’s own tools without asking', async () => {
  await call('agent.prompt', { session: a, text: 'ask me' });
  let w = await settled(a, 'waiting');
  expect(w.activity.permission.questions[0]).toMatchObject({ question: 'Tea or coffee?', options: [{ label: 'Tea' }, { label: 'Coffee' }] });
  await call('agent.permission', { session: a, request: w.activity.permission.id, decision: 'once', answers: { 'Tea or coffee?': 'Coffee' } });
  await until('the answer', async () => (await last(a)).text?.includes('You chose'));
  expect((await last(a)).text).toBe('You chose {"q1":"2"}');
  await settled(a);
  await call('agent.prompt', { session: a, text: 'tell nebula' });
  await until('told', async () => (await last(a)).text === 'Told.');
  expect((await items(a)).findLast((i) => i.kind === 'tool')!.name).toBe('mcp__nebula__nebula_agents');
});

test('images and files, a message in the middle of its work, an interrupt', async () => {
  await settled(a);
  await call('agent.prompt', { session: a, text: 'see', files: [{ name: 'dot.png', mime: 'image/png', data: 'data:image/png;base64,AQID' }] });
  await settled(a);
  expect(log().findLast((l) => l.prompt)!.prompt.content[0]).toEqual({ type: 'image', mimeType: 'image/png', data: 'AQID' });
  const c = await make('slow one');
  await until('it works', async () => log().some((l) => JSON.stringify(l.prompt?.content ?? '').includes('slow one')));
  await call('agent.prompt', { session: c, text: 'and this' });
  expect((await agent(c)).activity.state).toBe('working');
  await settled(c);
  expect((await items(c)).filter((i) => i.kind === 'text').map((i) => i.text).join('')).toBe('You said: slow one And you said: and this');
  await call('agent.prompt', { session: c, text: 'slow again' });
  await until('it works again', async () => log().filter((l) => JSON.stringify(l.prompt?.content ?? '').includes('slow again')).length);
  await call('agent.interrupt', { session: c });
  await settled(c, 'stopped');
  expect((await items(c)).at(-1)!.kind).not.toBe('error');
  await call('agent.archive', { session: c });
});

test('two work at once and the third waits', async () => {
  const [x, y, z] = [await make('slow x'), await make('slow y'), await make('slow z')];
  expect((await agent(z)).activity.state).not.toBe('working');
  await call('agent.interrupt', { session: x });
  await settled(z, 'working');
  for (const s of [y, z]) await call('agent.interrupt', { session: s });
  for (const s of [x, y, z]) await call('agent.archive', { session: s });
});

test('what it wrote, as git sees it', async () => {
  await call('agent.prompt', { session: a, text: 'write it' });
  await until('written', async () => (await last(a)).text === 'Written.');
  expect((await call('agent.diff', { session: a })).files.map((f: Json) => [f.file, f.status])).toEqual([['out.txt', 'added']]);
  await settled(a);
});

test('a connector that costs money asks each time, and is left out where Antigravity decides alone', async () => {
  const s = (await call('app.snapshot')).settings;
  await call('settings.set', { settings: { ...s, connectors: [{ id: 'paid-art', name: 'Paid', command: ['true'], env: [], url: '', modes: ['code', 'investigation', 'general', 'game'], ask: true }] } });
  const c = await make('use the generator');
  const w = await settled(c, 'waiting');
  expect(w.activity.permission).toMatchObject({ action: 'mcp__paid-art__make', always: false });
  await call('agent.permission', { session: c, request: w.activity.permission.id, decision: 'once' });
  await settled(c);
  expect(log().findLast((l) => l.open)!.open.servers.map((m: Json) => m.name)).toEqual(['nebula', 'paid-art']);
  await call('agent.mode', { session: c, mode: 'auto' });
  await call('agent.prompt', { session: c, text: 'hello' });
  await until('answered', async () => (await last(c)).text === 'You said: hello');
  const open = log().findLast((l) => l.open)!.open;
  expect([open.again, open.servers.map((m: Json) => m.name)]).toEqual([true, ['nebula']]);
  await call('agent.archive', { session: c });
  await call('settings.set', { settings: { ...s, connectors: [] } });
});

test('the program ends: the agent says so, and goes on from there at the next message', async () => {
  await settled(a);
  await call('agent.prompt', { session: a, text: 'crash' });
  await until('it says why', async () => (await last(a)).kind === 'error');
  expect((await last(a)).text).toContain('out of memory');
  await call('agent.prompt', { session: a, text: 'still there' });
  await until('it is', async () => (await last(a)).text === 'You said: still there');
  await settled(a);
});

test('what it cannot do is said: no background, no review, side chats on opencode', async () => {
  expect(await call('agent.background', { session: a })).toBe(false);
  const side = await call('chat.open', { session: a });
  expect(side.session).toStartWith('ses');
  expect(await refused(call('agent.move', { session: a, dir: tmp }))).toContain('Antigravity keeps its conversations by folder');
});

test('nebula starts again: the conversation is read back, listed, and goes on', async () => {
  const before = (await items(a)).filter((i) => i.kind !== 'error').map((i) => i.kind);
  await stop();
  await start();
  const t = await items(a);
  expect(t.filter((i) => i.kind === 'user').map((i) => i.text)).toContain('still there');
  expect(t.length).toBeGreaterThan(before.length / 2);
  expect(t.every((i) => !i.text?.includes('<context'))).toBe(true);
  await call('agent.prompt', { session: a, text: 'after' });
  await until('it goes on', async () => (await last(a)).text === 'You said: after');
  expect((await items(a)).filter((i) => i.text === 'You said: still there').length).toBe(1);
  const rows = await call('sessions.browse', { all: true });
  const row = rows.find((r: Json) => r.id === a);
  expect(row).toMatchObject({ engine: 'antigravity', agent: 'A', here: true });
  // one made in a terminal is resumed as an agent, by its own id
  const id = '11111111-2222-4333-8444-555555555555';
  writeFileSync(join(tmp, '.fake-agy', `${id}.json`), JSON.stringify({ id, cwd: dir, title: 'From the terminal', at: '2026-12-20T10:00:00Z', used: 5, past: [{ sessionUpdate: 'user_message_chunk', content: { type: 'text', text: 'hi' } }, { sessionUpdate: 'agent_message_chunk', messageId: 'step-1', content: { type: 'text', text: 'Hello.' } }] }));
  const { session } = await call('agent.adopt', { session: `ag_${id}` });
  expect((await items(session)).map((i) => i.text)).toEqual(['hi', 'Hello.']);
  await call('agent.prompt', { session, text: 'again' });
  await until('it answers', async () => (await last(session)).text === 'You said: again');
  expect((await agent(session)).name).toBe('From the terminal');
});

test('signed out, it says how to sign in; missing, that it is not there', async () => {
  await stop();
  writeFileSync(join(tmp, '.fake-agy/signed-out'), '');
  const s = await start('signed-out');
  expect(s.workspace.models.some((m: Json) => m.providerID === 'antigravity')).toBe(false);
  const b = await make('hello');
  await until('it says so', async () => (await last(b)).kind === 'error');
  expect((await last(b)).text).toContain('run `agy` in a terminal');
  rmSync(join(tmp, '.fake-agy/signed-out'));
  await call('settings.set', { settings: { ...s.settings, antigravity: { ...s.settings.antigravity, command: 'no-such-agy' } } });
  await until('it is missing', async () => (await call('app.snapshot')).antigravity.status === 'failed');
  expect(await refused(make('hello'))).toContain('not installed');
  expect(existsSync(join(tmp, 'config/engines/antigravity-sessions.json'))).toBe(true);
});
