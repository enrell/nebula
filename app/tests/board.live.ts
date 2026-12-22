// A whole task of the board with real agents: one model of opencode plans and implements, the project's own check sends
// it back once, Claude reviews, the person asks for one more thing and merges. In a throw-away repository and with
// opencode in a throw-away home; Claude is this machine's, with the person's own sign-in, so it spends a little of their
// plan and is run by hand only, from a clean environment:
//   env -i HOME=$HOME PATH=$PATH NEBULA_TEST_OPENCODE=<the opencode binary> bun tests/board.live.ts
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const opencode = process.env.NEBULA_TEST_OPENCODE;
if (!opencode) throw new Error('set NEBULA_TEST_OPENCODE to an opencode binary');
const WORKER = process.env.LIVE_WORKER ?? 'opencode/deepseek-v4.1-flash-free';
const REVIEWER = process.env.LIVE_REVIEWER ?? 'claude/haiku';
const tmp = realpathSync(mkdtempSync(join(tmpdir(), 'nebula-board-live-')));
const dir = join(tmp, 'slugs');
const git = (...a: string[]) => spawnSync('git', a, { cwd: dir, encoding: 'utf8' }).stdout.trim();
let failed = 0;
const check = (what: string, ok: unknown, more?: unknown) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${more === undefined ? '' : `  ${typeof more === 'string' ? more : JSON.stringify(more)}`}`.slice(0, 1200));
  if (!ok) failed++;
};

mkdirSync(join(dir, 'src'), { recursive: true });
mkdirSync(join(tmp, 'config'));
writeFileSync(join(dir, 'package.json'), '{ "name": "slugs", "type": "module", "scripts": { "test": "node --test" } }\n');
writeFileSync(join(dir, 'README.md'), '# slugs\n\nSmall functions for text, with no dependencies.\n');
writeFileSync(join(dir, 'CHANGELOG.md'), '# Changelog\n');
writeFileSync(join(dir, 'src/text.js'), '/** The first letter in upper case */\nexport const capital = (s) => s.charAt(0).toUpperCase() + s.slice(1);\n');
writeFileSync(join(dir, 'src/text.test.js'), "import test from 'node:test';\nimport assert from 'node:assert/strict';\nimport { capital } from './text.js';\n\ntest('capital', () => assert.equal(capital('nebula'), 'Nebula'));\n");
// what no one tells the agent: the check does, and the task comes back with it
writeFileSync(join(dir, 'changelog.sh'), 'grep -q slugify CHANGELOG.md || { echo "CHANGELOG.md does not mention slugify: every new function needs a line there"; exit 1; }\n');
// and one that always sends the first try back, so the way back is walked too: the implementer may run it before it is
// done, so it goes by nebula's own commit of each round
writeFileSync(join(tmp, 'house.sh'), 'test "$(git rev-list --count main..HEAD)" != 1 || { echo "slugify has no /** */ comment with an example of what it gives: put one over it"; exit 1; }\n');
git('init', '-q', '-b', 'main');
git('config', 'user.name', 'live');
git('config', 'user.email', 'live@example.invalid');
git('add', '-A');
git('commit', '-qm', 'Start');

writeFileSync(join(tmp, 'config/app.json'), JSON.stringify({ opencode: { mode: 'spawn', command: [opencode], env: [] }, claude: { enabled: true, command: 'claude', agents: 1 }, antigravity: { enabled: false } }));
const xdg = Object.fromEntries(['CONFIG', 'DATA', 'STATE', 'CACHE'].map((k) => [`XDG_${k}_HOME`, join(tmp, 'xdg', k.toLowerCase())]));
const core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--workspace', dir], {
  stdio: ['ignore', 'pipe', 'inherit'],
  env: { HOME: process.env.HOME, PATH: process.env.PATH, ...xdg, OPENCODE_DISABLE_AUTOUPDATE: '1', NEBULA_CONFIG_DIR: join(tmp, 'config'), NEBULA_LOG: process.env.NEBULA_LOG ?? 'nebula_core=warn' },
});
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
const snap = async () => (await call('app.snapshot')).workspace;
const task = async (): Promise<Json> => (await snap()).board.tasks[0];
let told = '';
async function until<T>(what: string, f: () => Promise<T>, ms: number): Promise<NonNullable<T>> {
  for (const end = Date.now() + ms; Date.now() < end; await Bun.sleep(500)) {
    const t = await task().catch(() => null);
    const now = t ? `${t.stage} ${t.round ?? ''} ${t.doing}` : '';
    if (now && now !== told) console.log(`     ${new Date().toISOString().slice(14, 19)}  ${(told = now)}`);
    // what an agent stops to ask is allowed here, as the person would
    for (const a of (await snap().catch(() => null))?.agents ?? []) {
      const p = a.activity.permission;
      if (p) {
        console.log(`     asks: ${a.name}  ${p.action ?? p.title ?? ''} ${JSON.stringify(p.resources ?? p.message ?? '').slice(0, 160)}`);
        await call('agent.permission', { session: a.session, request: p.id, decision: 'once' }).catch(() => {});
      }
    }
    const v = await f().catch(() => null);
    if (v) return v;
  }
  throw new Error(`never: ${what}`);
}
const there = (stages: string[]) => async () => { const t = await task(); return stages.includes(t.stage) && t; };

try {
  await until('both engines are ready', async () => { const s = await call('app.snapshot'); return s.workspace?.server.status === 'running' && s.claude.status === 'ready' && s.workspace.models.some((m: Json) => `${m.providerID}/${m.id}` === WORKER); }, 120_000);
  const claude = (await call('app.snapshot')).claude;
  check('Claude Code is the kind nebula was made for', !claude.note, claude.note ?? 'yes');
  await call('workspace.mode', { dir, mode: 'code' });
  const s = (await call('app.snapshot')).settings;
  await call('settings.set', { settings: { ...s, defaultModel: WORKER, board: { parallel: 1, rounds: 3, roles: { plan: { model: WORKER }, implement: { model: WORKER }, review: { model: REVIEWER } } } } });
  await call('board.config', { config: { gates: [{ name: 'Tests', command: 'npm test' }, { name: 'Changelog', command: 'sh changelog.sh' }, { name: 'House rules', command: `sh "${tmp}/house.sh"` }], setup: '', copy: [], base: '' } });

  const { number } = await call('board.create', { text: 'Add slugify(text) to src/text.js: lower case, accents removed, what is not a letter or a digit becomes one hyphen, none at the ends. With tests in src/text.test.js.', plan: true });
  const planned = await until('the card is written', async () => { const t = await task(); const a = (await snap()).agents.find((x: Json) => x.session === t.planner); return t.criteria.length && a?.activity.state !== 'working' && t; }, 300_000);
  check('the planner wrote the card', planned.criteria.length > 1 && planned.plan, { title: planned.title, criteria: planned.criteria });
  await call('board.approve', { number });
  const first = await until('it reaches the person', there(['yours', 'blocked']), 900_000);
  const log = (first.history ?? first.events ?? []).map((e: Json) => `${e.kind}: ${e.text}`);
  console.log(log.map((l: string) => `     ${l}`).join('\n').slice(0, 3000));
  check('it reaches the person, reviewed', first.stage === 'yours' && first.verdict?.approved, [first.doing, first.verdict]);
  check('after going back at least once', first.round > 1, first.round);
  check('each criterion was judged', first.verdict?.criteria?.length === first.criteria.length && first.verdict.criteria.every((c: Json) => c.met), first.verdict?.criteria);
  check('nothing reached the main branch', git('log', '--format=%s', 'main') === 'Start' && git('status', '--porcelain') === '', git('status', '--porcelain'));

  await call('board.changes', { number, text: 'Add one example of slugify to README.md.' });
  await until('it starts again', there(['implementing']), 30_000);
  const second = await until('it comes back', there(['yours', 'blocked']), 900_000);
  check('what the person asked for came back', second.stage === 'yours' && /slugify/.test(readFileSync(join(second.worktree, 'README.md'), 'utf8')), second.doing);
  await call('board.finish', { number, how: 'merge', message: 'Add slugify' });
  check('merged by the person, in one commit', git('log', '--format=%s') === 'Add slugify\nStart', git('log', '--format=%s'));
  check('its worktree is gone', !existsSync(second.worktree));
  const works = spawnSync('node', ['-e', "import('./src/text.js').then((m) => console.log(m.slugify('  Olá, Mundo! 42 ')))"], { cwd: dir, encoding: 'utf8' });
  check('and it works', works.stdout.trim() === 'ola-mundo-42', works.stdout + works.stderr);
  const limits = (await call('app.snapshot')).claude.limits;
  console.log('     limits', JSON.stringify(limits)?.slice(0, 400));
} catch (e) {
  check(String(e), false, JSON.stringify(await task().catch(() => null))?.slice(0, 1000));
} finally {
  ws.close();
  core.kill();
  await new Promise((ok) => core.once('exit', ok));
  if (process.env.KEEP) console.log(tmp);
  else rmSync(tmp, { recursive: true, force: true });
}
console.log(failed ? `${failed} failed` : 'all good');
process.exit(failed ? 1 : 0);
