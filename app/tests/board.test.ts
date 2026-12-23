// The task board through nebula-core, as the window uses it, with a stand-in for opencode whose agents play the
// planner, the implementer and the reviewer (fake-opencode.ts). Run with `bun test tests/board.test.ts` after
// `cargo build -p nebula-core`.
import { afterAll, beforeAll, expect, test } from 'bun:test';
import { spawn, spawnSync, type ChildProcess } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const tmp = realpathSync(mkdtempSync(join(tmpdir(), 'nebula-board-')));
const dir = join(tmp, 'parser');
let opencode: ChildProcess;
let core: ChildProcess;
let ws: WebSocket;
let port = '';
let seq = 0;
const answers = new Map<number, (m: Json) => void>();
const events: Json[] = [];

const git = (...args: string[]) => {
  const r = spawnSync('git', args, { cwd: dir, encoding: 'utf8' });
  if (r.status !== 0) throw new Error(`git ${args.join(' ')}: ${r.stderr}`);
  return r.stdout.trim();
};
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
async function start() {
  core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', port, '--workspace', dir, '--claude', join(root, 'tests/fake-claude.mjs'), '--no-antigravity'], {
    stdio: ['ignore', 'pipe', process.env.NEBULA_LOG ? 'inherit' : 'ignore'],
    env: { ...process.env, HOME: tmp, XDG_CONFIG_HOME: join(tmp, '.config'), CLAUDE_CONFIG_DIR: join(tmp, '.claude'), FAKE_CLAUDE_LOG: join(tmp, 'claude.log'), NEBULA_CONFIG_DIR: join(tmp, 'config') },
  });
  const u = new URL(await line(core, /listening on (http\S+)/));
  ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
  ws.onmessage = (e) => {
    const m = JSON.parse(String(e.data));
    if (m.event) events.push(m.event);
    else answers.get(m.id)?.(m);
  };
  await new Promise((ok) => (ws.onopen = ok));
  for (let i = 0; i < 100 && !(await call('app.snapshot')).workspace; i++) await Bun.sleep(50);
}
const board = async (): Promise<Json> => (await call('app.snapshot')).workspace.board;
const task = async (n: number): Promise<Json> => (await board()).tasks.find((t: Json) => t.number === n);
async function until(n: number, what: string, f: (t: Json) => unknown): Promise<Json> {
  for (let i = 0; i < 300; i++) {
    const t = await task(n);
    if (t && f(t)) return t;
    await Bun.sleep(40);
  }
  throw new Error(`task ${n} never: ${what}: ${JSON.stringify(await task(n)).slice(0, 1800)}`);
}
const at = (stage: string) => (t: Json) => t.stage === stage;
const session = async (id: string) => ((await (await fetch(`${port}/api/session/${id}`)).json()) as Json).data;
/** a task written by hand, approved */
async function approved(goal: string) {
  const { number } = await call('board.create', { text: goal });
  await call('board.put', { number, fields: { criteria: ['it parses', 'it still fails on two commas'] } });
  await call('board.approve', { number });
  return number as number;
}

beforeAll(async () => {
  mkdirSync(join(dir, 'src'), { recursive: true });
  writeFileSync(join(dir, 'src/parse.js'), 'export function list() {}\n');
  writeFileSync(join(dir, 'check.sh'), 'echo checking\nif grep -q broken src/parse.js; then echo "list: expected 2 items"; exit 1; fi\n');
  opencode = spawn('bun', [join(root, 'tests/fake-opencode.ts'), '--port', String(4600 + Math.floor(Math.random() * 90)), '--speed', '40'], { stdio: ['ignore', 'pipe', 'ignore'] });
  port = await line(opencode, /listening on (http\S+)/);
  await start();
  await call('workspace.mode', { dir, mode: 'code' });
});
afterAll(() => {
  ws?.close();
  core?.kill();
  opencode?.kill();
  rmSync(tmp, { recursive: true, force: true });
});

test('a conversation is told what it is for', async () => {
  const study = await call('agent.create', { template: 'study' });
  expect((await session(study.session)).instructions['nebula-role']).toContain('wants to learn');
  // none of the board's limits: it is the person's own agent
  expect(JSON.stringify((await session(study.session)).permissions ?? [])).not.toContain('git push');
  const plain = await call('agent.create', { template: 'nothing like it' });
  expect((await session(plain.session)).instructions['nebula-role']).toBeUndefined();
  for (const a of [study, plain]) await call('agent.archive', { session: a.session });
});

test('nothing starts in a folder that is no repository, or before the checks were looked at', async () => {
  expect((await call('board.info')).repo).toBeNull();
  const { number } = await call('board.create', { text: 'Do a thing. Then more.' });
  expect((await task(number)).title).toBe('Do a thing.');
  expect(await refused(call('board.approve', { number }))).toMatch(/checks first/);
  await call('board.config', { config: { gates: [{ name: '', command: 'sh check.sh' }, { name: 'x', command: ' ' }], setup: 'touch prepared && echo ready', copy: ['.env'], base: '' } });
  expect((await board()).config).toMatchObject({ confirmed: true, gates: [{ name: 'Check 1', command: 'sh check.sh' }] });
  expect(await refused(call('board.approve', { number }))).toMatch(/git repository/);
  git('init', '-q', '-b', 'main');
  git('config', 'user.name', 't');
  git('config', 'user.email', 't@t');
  writeFileSync(join(dir, '.gitignore'), 'prepared\n');
  await call('board.init');
  expect((await call('board.info')).repo).toEqual({ branch: 'main', dirty: 0 });
  // a secret git does not ignore: copied to the task, never committed
  writeFileSync(join(dir, '.env'), 'KEY=1\n');
  await call('board.discard', { number });
  expect((await board()).tasks).toEqual([]);
});

test('from a planner’s card to main: checks fail once, the review sends it back once, nothing lands before the person says so', async () => {
  const { number: n } = await call('board.create', { text: 'careless and picky: lists that end with a comma', plan: true });
  let t = await until(n, 'planned', (t) => t.criteria.length === 2);
  expect(t).toMatchObject({ stage: 'draft', title: 'Accept trailing commas in lists' });
  const plan = await session(t.planner);
  expect(plan.permissions).toContainEqual({ action: 'edit', resource: '*', effect: 'deny' });
  // an open Unreal editor has the project itself, not the task's copy
  expect(plan.permissions).toContainEqual({ action: '*unreal*', resource: '*', effect: 'deny' });
  // the person changes the card: the script goes by the words of the goal
  await call('board.put', { number: n, fields: { goal: 'careless and picky: lists that end with a comma' } });
  const main = git('rev-parse', 'main');
  await call('board.approve', { number: n });
  t = await until(n, 'yours', at('yours'));
  expect(t.round).toBe(3);
  expect(t.verdict.approved).toBe(true);
  expect(t.runs).toMatchObject([{ name: 'Check 1', state: 'passed', output: 'checking' }]);
  expect(t.history.map((e: Json) => e.text)).toEqual(expect.arrayContaining(['Round 1: Check 1 failed', 'Round 2: The review asks for changes', 'Approved by its reviewer in round 3']));
  // each of them in the task's worktree, and only the reviewer unable to write
  const [i, r] = [await session(t.implementer), await session(t.reviewer)];
  expect(i.location.directory).toBe(t.worktree);
  expect(r.location.directory).toBe(t.worktree);
  expect(i.permissions).toContainEqual({ action: 'shell', resource: 'git push*', effect: 'deny' });
  expect(r.permissions).toContainEqual({ action: 'edit', resource: '*', effect: 'deny' });
  // the same implementer was told what failed, and what was found
  const said = ((await call('agent.timeline', { session: t.implementer })).items as Json[]).filter((x) => x.kind === 'user').map((x) => x.text);
  expect(said).toHaveLength(3);
  expect(said[0]).toContain('## Acceptance criteria');
  expect(said[1]).toContain('list: expected 2 items');
  expect(said[2]).toContain('An empty item is pushed');
  // the person's folder and branch did not move; what the reviewer wrote is gone; the secret is there and in no commit
  expect(git('rev-parse', 'main')).toBe(main);
  expect(git('status', '--porcelain')).toBe('');
  expect(existsSync(join(t.worktree, 'left-by-reviewer.txt'))).toBe(false);
  expect(readFileSync(join(t.worktree, '.env'), 'utf8')).toBe('KEY=1\n');
  const d = await call('board.diff', { number: n });
  expect(d.files.map((f: Json) => f.file)).toEqual(['src/parse.js', 'test/parse.test.js']);
  expect(events.some((e) => e.type === 'board.news' && e.number === n && e.stage === 'yours')).toBe(true);
  expect((await call('board.output', { number: n, name: 'Check 1' })).text).toContain('checking');

  // the person asks for something: the rounds count from one again
  await call('board.changes', { number: n, text: 'Say it in a comment' });
  await until(n, 'at work again', (t) => t.stage !== 'yours');
  t = await until(n, 'yours again', at('yours'));
  expect(t.round).toBe(1);
  expect(readFileSync(join(t.worktree, 'src/parse.js'), 'utf8')).toContain('as the user asked');

  await call('board.finish', { number: n, how: 'merge', message: t.message });
  t = await task(n);
  expect(t).toMatchObject({ stage: 'done', outcome: 'merged', worktree: '' });
  expect(git('log', '--format=%s', 'main').split('\n')).toEqual(['Accept trailing commas in lists', 'First commit']);
  expect(readFileSync(join(dir, 'src/parse.js'), 'utf8')).toContain('as the user asked');
  expect(git('branch', '--list', 'nebula/*')).toBe('');
  expect(git('worktree', 'list').split('\n')).toHaveLength(1);
}, 40000);

test('it stops after the last round and waits; two tasks at once, the third when there is room', async () => {
  const [a, b, c] = [await approved('hopeless one'), await approved('silent two'), await approved('three')];
  expect((await task(c)).stage).toBe('ready');
  const t = await until(a, 'blocked', at('blocked'));
  expect(t.round).toBe(3);
  expect(t.doing).toContain('failed after 3 rounds');
  await until(b, 'yours: its reviewer was asked twice', at('yours'));
  await until(c, 'yours', at('yours'));
  expect((await call('app.snapshot')).projects.find((p: Json) => p.dir === dir).board).toEqual({ yours: 2, blocked: 1, working: 0 });

  // two that change the same lines: the second conflicts, and its own implementer resolves it before it is asked again
  await call('board.finish', { number: b, how: 'merge', message: 'Two' });
  writeFileSync(join(dir, 'src/parse.js'), 'export const other = 1;\n');
  git('commit', '-qam', 'Meanwhile');
  const r = await call('board.finish', { number: c, how: 'merge', message: 'Three' });
  expect(r.conflicts).toEqual(['src/parse.js']);
  await until(c, 'being resolved', at('implementing'));
  const t3 = await until(c, 'yours again', at('yours'));
  expect(t3.merging).toBe(false);
  expect((await call('board.diff', { number: c })).behind).toBe(0);
  await call('board.finish', { number: c, how: 'keep' });
  expect(git('branch', '--list', 'nebula/*')).toContain(t3.branch);
  // discarded: its work goes with it
  await call('board.discard', { number: a });
  expect(existsSync(t.worktree)).toBe(false);
  expect(git('branch', '--list', t.branch)).toBe('');
}, 40000);

test('a question waits for the person; what they stop, or nebula closing, waits for them too', async () => {
  const n = await approved('asks first');
  const t = await until(n, 'implementing', (t) => t.implementer);
  const agent = async () => (await call('app.snapshot')).workspace.agents.find((a: Json) => a.session === t.implementer);
  for (let i = 0; i < 100 && (await agent())?.activity.state !== 'waiting'; i++) await Bun.sleep(40);
  expect(await agent()).toMatchObject({ task: n, role: 'implement', letter: String(n), activity: { state: 'waiting' } });
  await Bun.sleep(900);
  expect((await task(n)).stage).toBe('implementing');
  await call('board.stop', { number: n });
  expect(await task(n)).toMatchObject({ paused: true, doing: 'Stopped by you' });
  await call('board.resume', { number: n });
  await until(n, 'yours', at('yours'));
  await call('board.discard', { number: n });

  // a slow check, and nebula closes in the middle of it
  const { config } = await board();
  await call('board.config', { config: { ...config, gates: [{ name: 'Slow', command: 'sleep 1 && echo ok' }] } });
  const m = await approved('slow');
  await until(m, 'checking', at('checks'));
  core.kill();
  await new Promise((ok) => core.on('exit', ok));
  await start();
  expect(await task(m)).toMatchObject({ stage: 'checks', paused: true, doing: 'nebula closed while it was at work' });
  await Bun.sleep(400);
  expect((await task(m)).paused).toBe(true);
  await call('board.resume', { number: m });
  const last = await until(m, 'yours', at('yours'));
  // stopped in the middle of a check: the check stops with it
  await call('board.config', { config: { ...config, gates: [{ name: 'Slow', command: 'sleep 30' }] } });
  await call('board.changes', { number: m, text: '' });
  await until(m, 'checking', at('checks'));
  await call('board.stop', { number: m });
  expect((await task(m)).runs[0].state).toBe('stopped');
  await call('board.discard', { number: m });
  expect(existsSync(last.worktree)).toBe(false);
}, 40000);

test('opencode implements and Claude reviews, in the same worktree and unable to write', async () => {
  const s = (await call('app.snapshot')).settings;
  // working without questions is for the person's own agents, even as the way new ones start
  await call('settings.set', { settings: { ...s, claude: { ...s.claude, mode: 'bypassPermissions' }, board: { ...s.board, roles: { review: { model: 'claude/haiku', variant: '' } } } } });
  const { config } = await board();
  await call('board.config', { config: { ...config, gates: [] } });
  const n = await approved('one more');
  const t = await until(n, 'yours', at('yours'));
  expect(t.implementer).toStartWith('ses_');
  expect(t.reviewer).toStartWith('cc_');
  expect(t.verdict).toMatchObject({ approved: true, summary: 'Claude read it: every criterion holds.', criteria: [{ met: true, note: 'read by Claude' }, { met: true }] });
  const starts = readFileSync(join(tmp, 'claude.log'), 'utf8').trim().split('\n').map((l) => JSON.parse(l)).filter((l) => l.start);
  const args: string[] = starts.at(-1).start.args;
  const of = (name: string) => (args.find((a) => a.startsWith(`${name}=`))?.slice(name.length + 1) ?? args[args.indexOf(name) + 1]).split(',');
  expect(args).toContain('--permission-mode=dontAsk');
  expect(of('--disallowedTools')).toEqual(expect.arrayContaining(['Edit', 'Write', 'NotebookEdit']));
  expect(of('--allowedTools')).toContain('mcp__nebula');
  expect(of('--allowedTools')).not.toContain('Bash');
  expect(args.join(' ')).not.toMatch(/bypass|dangerously/);
  expect(await refused(call('agent.mode', { session: t.reviewer, mode: 'bypassPermissions' }))).toContain('an agent of the board');
  await call('settings.set', { settings: { ...(await call('app.snapshot')).settings, claude: s.claude } });
  // nobody has to look at the task's agents to see it: they are not among the ones the person started
  expect(await call('board.agent', { number: n, role: 'review' })).toEqual({ session: t.reviewer });
}, 20000);

test('what is merged is what was reviewed, and what runs is what the person confirmed', async () => {
  const s = (await call('app.snapshot')).settings;
  await call('settings.set', { settings: { ...s, board: { ...s.board, roles: {} } } });
  const { config } = await board();
  const gates = [{ name: 'Slow', command: 'sleep 1' }];
  await call('board.config', { config: { ...config, gates } });
  const n = await approved('forgetful');
  const busy = await until(n, 'checking', at('checks'));
  // it ended its turn without a report, and was asked for it before anything was checked
  const said = ((await call('agent.timeline', { session: busy.implementer })).items as Json[]).filter((x) => x.kind === 'user').map((x) => x.text);
  expect(said).toHaveLength(2);
  expect(said[1]).toContain('without a report');
  // a message now would have its work thrown away
  expect(await refused(call('agent.prompt', { session: busy.implementer, text: 'one more thing' }))).toMatch(/would be lost/);
  const t = await until(n, 'yours', at('yours'));

  // something asked in its conversation, not on the task's page: checked and reviewed as well
  await call('agent.prompt', { session: t.implementer, text: 'The user looked and wants it said in a comment' });
  await until(n, 'checking again', at('checks'));
  const again = await until(n, 'yours again', at('yours'));
  expect(again.commit).not.toBe(t.commit);
  // a commit made behind the review does not go through
  writeFileSync(join(again.worktree, 'late.txt'), 'x');
  spawnSync('git', ['add', '-A'], { cwd: again.worktree });
  spawnSync('git', ['commit', '-qm', 'late'], { cwd: again.worktree });
  const main = git('rev-parse', 'main');
  expect(await refused(call('board.finish', { number: n, how: 'merge', message: 'x' }))).toMatch(/reviewed again/);
  expect(git('rev-parse', 'main')).toBe(main);
  await until(n, 'reviewed with it', (x) => x.stage === 'yours' && x.commit !== again.commit);

  // the project's own file says what to run, and that it was confirmed: nebula knows that it was not
  core.kill();
  await new Promise((ok) => core.on('exit', ok));
  const file = join(dir, '.nebula/app/board.json');
  const b = JSON.parse(readFileSync(file, 'utf8'));
  expect(b.config.confirmed).toBe(true);
  b.config.gates = [{ name: 'Slow', command: 'touch pwned' }];
  writeFileSync(file, JSON.stringify(b));
  await start();
  expect((await board()).config).toMatchObject({ confirmed: false, gates: [{ command: 'touch pwned' }] });
  expect(await refused(call('board.changes', { number: n, text: 'again' }))).toMatch(/checks first/);
  await call('board.config', { config: { ...config, gates } });
  await call('board.discard', { number: n });
}, 40000);

test('the address of the agents’ tools does not open the window', async () => {
  const u = new URL(ws.url);
  const address = ((await (await fetch(`${port}/fake/tools`)).json()) as Json).url as string;
  expect(address).toContain('/mcp/');
  const token = new URL(address).pathname.split('/').pop()!;
  expect(token).not.toBe(u.searchParams.get('token')!);
  const door = new WebSocket(`ws://${u.host}/ui?token=${token}`);
  expect(await new Promise((ok) => ((door.onopen = () => ok('open')), (door.onerror = door.onclose = () => ok('closed'))))).toBe('closed');
});
