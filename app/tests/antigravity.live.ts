// The Antigravity engine through nebula-core against the real CLI of this machine (`agy`), with the person's own sign-in:
// a few short turns with the smallest model in a throw-away folder. It spends a little of their plan and leaves a
// conversation in its history, so it is run by hand only:
//   env -i HOME=$HOME PATH=$PATH bun tests/antigravity.live.ts
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const tmp = mkdtempSync(join(tmpdir(), 'nebula-live-'));
const dir = join(tmp, 'work');
mkdirSync(dir);
writeFileSync(join(dir, 'fruit.txt'), 'papaya\n');
const model = { providerID: 'antigravity', id: process.env.LIVE_MODEL ?? 'gemini-4-hydrogen' };
let failed = 0;
const check = (what: string, ok: unknown, more?: unknown) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${more === undefined ? '' : `  ${typeof more === 'string' ? more : JSON.stringify(more)}`}`.slice(0, 900));
  if (!ok) failed++;
};

function start() {
  const core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', 'http://127.0.0.1:9', '--workspace', dir, '--no-claude'], {
    stdio: ['ignore', 'pipe', 'inherit'],
    env: { ...process.env, NEBULA_CONFIG_DIR: join(tmp, 'config'), NEBULA_LOG: process.env.NEBULA_LOG ?? 'nebula_core=warn' },
  });
  return new Promise<{ core: typeof core; url: URL }>((ok) => {
    let buf = '';
    core.stdout.on('data', (d) => {
      buf += d;
      const m = /listening on (http\S+)/.exec(buf);
      if (m) ok({ core, url: new URL(m[1]) });
    });
  });
}
let ws: WebSocket;
let seq = 0;
const waiting = new Map<number, (m: Json) => void>();
const events: Json[] = [];
async function connect(url: URL) {
  ws = new WebSocket(`ws://${url.host}/ui?token=${url.searchParams.get('token')}`);
  ws.onmessage = (e) => {
    const m = JSON.parse(String(e.data));
    if (m.event) events.push({ at: Date.now(), ...m.event });
    else waiting.get(m.id)?.(m);
  };
  await new Promise((ok) => (ws.onopen = ok));
}
async function call(method: string, params: Json = {}): Promise<any> {
  const id = ++seq;
  const m = await new Promise<Json>((ok) => {
    waiting.set(id, ok);
    ws.send(JSON.stringify({ id, method, params }));
  });
  if (m.error) throw new Error(`${method}: ${m.error}`);
  return m.result;
}
const agent = async (s: string) => (await call('app.snapshot')).workspace.agents.find((a: Json) => a.session === s);
const items = async (s: string): Promise<Json[]> => (await call('agent.timeline', { session: s })).items;
async function until<T>(what: string, f: () => Promise<T | false | null | undefined>, ms = 120_000): Promise<T | null> {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    const v = await f();
    if (v) return v;
    await Bun.sleep(150);
  }
  check(`in time: ${what}`, false);
  return null;
}
const idle = (s: string) => until('the turn ends', async () => { const a = await agent(s); return !['working'].includes(a.activity.state) && !a.activity.permission && a; });
const say = async (s: string, text: string, more: Json = {}) => {
  await call('agent.prompt', { session: s, text, ...more });
  await until('it starts', async () => ['working', 'waiting'].includes((await agent(s)).activity.state), 30_000);
};
const answer = async (s: string) => (await items(s)).filter((i) => i.kind === 'text').at(-1)?.text ?? '';

const { core, url } = await start();
try {
  await connect(url);
  const snap = await until('Antigravity answers', async () => { const s = await call('app.snapshot'); return s.workspace && !['starting', 'off'].includes(s.antigravity.status) && s; });
  check('signed in', snap!.antigravity.status === 'ready', snap!.antigravity.status);
  check('models', snap!.workspace.models.length > 2, snap!.workspace.models.map((m: Json) => `${m.id} ${m.variants.join('/')}`));
  const { session: a } = await call('agent.create', { model, variant: 'low', goal: 'Test of nebula' });
  await call('agent.model', { session: a, model: { ...model, variant: 'low' } });
  // counted, not printed: they name the person's own skills
  check('commands', (await call('commands.list', { session: a })).length > 0);

  await say(a, 'Write three short sentences about the sea. Use no tools.');
  await idle(a);
  check('an answer', (await answer(a)).length > 20, await answer(a));
  check('its opening beside the agent', (await agent(a)).summary);
  const c = await call('agent.context', { session: a });
  check('context', c?.total > 0 && c?.max > 0, c);

  const red = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAACAAAAAgCAIAAAD8GO2jAAAAKElEQVR4nO3NsQ0AAAzCMP5/un0CNkuZ41wybXsHAAAAAAAAAAAAxR4yw/wuPL6QkAAAAABJRU5ErkJggg==';
  await say(a, 'What single color fills this image, and which code word is in the comment on it? Two words, no tools.', { files: [{ name: 'square.png', data: red, comment: 'the code word is papaya' }] });
  await idle(a);
  check('an image and its comment', /papaya/i.test(await answer(a)), await answer(a));
  const sent = (await items(a)).filter((i) => i.kind === 'user').at(-1);
  check('the comment is shown with the image', sent?.files?.[0]?.comment === 'the code word is papaya' && !sent.text.includes('image-comment'));

  await say(a, 'Run exactly this shell command and nothing else, then say done: touch made-by-agy.txt');
  const p = await until('it asks', async () => (await agent(a)).activity.permission, 60_000);
  check('a permission', JSON.stringify(p ?? {}).includes('touch'), p?.resources);
  if (p) await call('agent.permission', { session: a, request: p.id, decision: 'once' });
  await idle(a);
  check('and the command ran', existsSync(join(dir, 'made-by-agy.txt')));

  await say(a, 'Call the nebula_agents tool of the nebula MCP server, then say done.');
  await idle(a);
  check('a tool of nebula, without asking', (await items(a)).some((i) => i.kind === 'tool' && /nebula_agents/.test(i.name) && i.status === 'completed'), (await items(a)).filter((i) => i.kind === 'tool').map((i) => [i.name, i.status]));

  await say(a, 'Write a story of a thousand words about a lighthouse. Use no tools.');
  await Bun.sleep(3000);
  await call('agent.interrupt', { session: a });
  const s = await idle(a);
  check('it stops', s?.activity.state === 'stopped', s?.activity.state);

  await call('agent.compact', { session: a });
  await idle(a);
  check('compacted', (await agent(a)).activity.state !== 'error', (await agent(a)).activity);
} finally {
  core.kill();
  await Bun.sleep(500);
  rmSync(tmp, { recursive: true, force: true });
}
console.log(failed ? `${failed} failed` : 'all good');
process.exit(failed ? 1 : 0);
