// The Claude engine through nebula-core against the real Claude Code of this machine, with the person's own sign-in: a
// few short turns with Haiku in a throw-away folder. It spends a little of their plan, so it is run by hand only:
//   env -i HOME=$HOME PATH=$PATH bun tests/claude.live.ts
// (a clean environment: started from inside a Claude Code session, that session's variables would come along)
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { homedir, tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

type Json = Record<string, any>;
const root = resolve(import.meta.dir, '..');
const tmp = mkdtempSync(join(tmpdir(), 'nebula-live-'));
const dir = join(tmp, 'work');
mkdirSync(dir);
writeFileSync(join(dir, 'fruit.txt'), 'papaya\n');
const model = { providerID: 'claude', id: process.env.LIVE_MODEL ?? 'haiku' };
let failed = 0;
const check = (what: string, ok: unknown, more?: unknown) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${more === undefined ? '' : `  ${typeof more === 'string' ? more : JSON.stringify(more)}`}`.slice(0, 900));
  if (!ok) failed++;
};

function start() {
  const core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--attach', 'http://127.0.0.1:9', '--workspace', dir, '--no-antigravity'], {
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

let { core, url } = await start();
try {
  await connect(url);
  const snap = await until('Claude Code answers', async () => { const s = await call('app.snapshot'); return s.workspace && !['starting', 'off'].includes(s.claude.status) && s; });
  check('signed in', snap!.claude.status === 'ready', snap!.claude);
  check('models', snap!.workspace.models.length > 2, snap!.workspace.models.map((m: Json) => `${m.id} (${m.name}) ${m.variants.join('/')} ${m.older ? 'older' : ''}`));
  const { session: a } = await call('agent.create', { model, goal: 'Test of nebula' });
  check('commands', (await call('commands.list', { session: a })).length > 5);

  const t0 = Date.now();
  await say(a, 'Write three short sentences about the sea. Use no tools.');
  await idle(a);
  const deltas = events.filter((e) => e.type === 'timeline' && e.session === a && e.changes.some((c: Json) => c.op === 'append'));
  check('the text streams', deltas.length > 1, `${deltas.length} pieces, the first after ${deltas[0]?.at - t0} ms`);
  const c = await call('agent.context', { session: a });
  check('context', c?.total > 0 && c?.max > 0 && c?.categories.length > 2, c);
  check('limits', true, (await call('app.snapshot')).claude.limits);

  // a red square, as pasted
  const red = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAACAAAAAgCAIAAAD8GO2jAAAAKElEQVR4nO3NsQ0AAAzCMP5/un0CNkuZ41wybXsHAAAAAAAAAAAAxR4yw/wuPL6QkAAAAABJRU5ErkJggg==';
  await say(a, 'What single color fills this image? One word.', { files: [{ name: 'square.png', data: red }] });
  await idle(a);
  check('an image', (await answer(a)).length > 0, await answer(a));

  await say(a, 'Run exactly this shell command and nothing else: touch made-by-claude.txt');
  const p = await until('it asks', async () => (await agent(a)).activity.permission, 60_000);
  check('a permission', p?.resources?.[0]?.includes('touch'), p);
  if (p) await call('agent.permission', { session: a, request: p.id, decision: 'once' });
  await idle(a);
  check('and the command ran', existsSync(join(dir, 'made-by-claude.txt')));

  await say(a, 'Use your AskUserQuestion tool to ask me whether I prefer tea or coffee, then say only my answer.');
  const q = await until('it asks with options', async () => (await agent(a)).activity.permission, 60_000);
  check('a question', q?.questions?.length === 1, q?.questions);
  if (q) await call('agent.permission', { session: a, request: q.id, decision: 'once', answers: { [q.questions[0].question]: q.questions[0].options[1].label } });
  await idle(a);
  check('answered', true, await answer(a));

  await say(a, 'Launch one subagent (your Agent tool, type general-purpose, in the foreground) to read fruit.txt and tell you the fruit. Then answer with the fruit only.');
  await idle(a);
  const v = await agent(a);
  check('a subagent', v.subagents.length === 1 && v.subagents[0].status === 'completed', v.subagents.map((s: Json) => [s.agent, s.title, s.status]));
  check('its conversation', (await items(v.subagents[0]?.session)).length > 0, (await items(v.subagents[0]?.session)).map((i) => `${i.kind}:${i.name ?? ''}`));
  check('its answer', /papaya/i.test(await answer(a)), await answer(a));

  await call('agent.mode', { session: a, mode: 'acceptEdits' });
  await say(a, 'With your Bash tool and run_in_background true, run exactly: sleep 300 && echo done. Then say ok.');
  const ask = await until('it runs', async () => { const x = await agent(a); return x.activity.permission || x.activity.state !== 'working'; }, 60_000);
  if (typeof ask === 'object' && ask?.id) await call('agent.permission', { session: a, request: ask.id, decision: 'once' });
  await idle(a);
  const job = (await agent(a)).jobs[0];
  check('a background command', job?.status === 'running', job);
  if (job) {
    check('its output is read', !!(await call('job.output', { shell: job.shellID }).catch((e) => console.log(String(e)))));
    check('and it stops', ['cancelled', 'completed'].includes((await call('job.cancel', { id: job.id })).status));
  }
  await idle(a);

  // one that holds the agent, sent to the background by the person
  await say(a, 'With your Bash tool, in the foreground (no run_in_background), run exactly: sleep 240 && echo later. If it goes to the background, just say moved.');
  await until('it waits', async () => {
    const x = await agent(a);
    if (x.activity.permission) await call('agent.permission', { session: a, request: x.activity.permission.id, decision: 'once' });
    return (await items(a)).some((i) => i.kind === 'tool' && i.name === 'Bash' && i.status === 'running' && !x.activity.permission);
  }, 60_000);
  await Bun.sleep(3000);
  const was = (await agent(a)).jobs.length;
  const sent = Date.now();
  check('sent to the background', (await call('agent.background', { session: a })) === true, `${was} jobs before`);
  const freed = await until('its agent goes on', async () => { const x = await agent(a); return x.activity.state !== 'working' && x; }, 60_000);
  const moved = freed?.jobs.find((j: Json) => j.command?.includes('sleep 240'));
  check('it runs in the background', moved?.status === 'running', [`${Date.now() - sent} ms`, await answer(a), moved]);
  if (moved) check('and it stops too', (await call('job.cancel', { id: moved.id })).status === 'cancelled');
  await idle(a);

  await say(a, 'Count from 1 to 400, one number per line, no tools.');
  await Bun.sleep(2500);
  await call('agent.interrupt', { session: a });
  const stopped = await idle(a);
  check('interrupted', stopped?.activity.state === 'stopped', stopped?.activity.state);

  const mcp = events.length;
  await say(a, 'Call the nebula_agents tool, then say done.');
  await idle(a);
  check('nebula’s own tools', (await items(a)).some((i) => i.name === 'mcp__nebula__nebula_agents' && i.status === 'completed'), events.length - mcp);
  const before = (await items(a)).filter((i) => i.kind !== 'context').map((i) => i.kind);

  // nebula closes and opens again
  ws.close();
  core.kill('SIGTERM');
  await new Promise((ok) => core.on('exit', ok));
  ({ core, url } = await start());
  await connect(url);
  await until('Claude Code answers', async () => { const s = await call('app.snapshot'); return s.workspace && s.claude.status === 'ready'; });
  const after = (await items(a)).filter((i) => i.kind !== 'context').map((i) => i.kind);
  check('the conversation is read back', after.length >= before.length * 0.7, `${before.length} items before, ${after.length} after`);
  check('with its subagent', (await agent(a)).subagents.length === 1 && (await items((await agent(a)).subagents[0].session)).length > 0);
  await say(a, 'Which fruit was in the file? One word, no tools.');
  await idle(a);
  check('and it goes on', /papaya/i.test(await answer(a)), await answer(a));
  await call('agent.compact', { session: a });
  await until('compacting starts', async () => (await agent(a)).activity.state === 'working', 20_000);
  await idle(a);
  check('compacted', true, await call('agent.context', { session: a }).then((x) => [x?.total, (x?.categories ?? []).map((y: Json) => `${y.name} ${y.tokens}`)]));
  const rows = await call('sessions.browse', { all: false });
  check('listed by its name', rows.some((r: Json) => r.id === a && r.title.startsWith('A · ')), rows.map((r: Json) => r.title));
} catch (e) {
  check('no error', false, String((e as Error).stack));
} finally {
  if (process.env.LIVE_KEEP) console.log(tmp);
  core.kill('SIGTERM');
  await new Promise((ok) => core.on('exit', ok));
  // the conversations it made, which Claude Code keeps by folder
  const projects = join(process.env.CLAUDE_CONFIG_DIR ?? join(homedir(), '.claude'), 'projects');
  const mine = dir.replace(/[^a-zA-Z0-9]/g, '-');
  if (!process.env.LIVE_KEEP) {
    for (const d of existsSync(projects) ? readdirSync(projects) : []) if (d === mine) rmSync(join(projects, d), { recursive: true });
    rmSync(tmp, { recursive: true, force: true });
  }
}
console.log(failed ? `${failed} failed` : 'all good');
process.exit(failed ? 1 : 0);
