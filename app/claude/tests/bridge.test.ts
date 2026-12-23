// The bridge as nebula-core runs it, against a stand-in for Claude Code (app/tests/fake-claude.mjs)
import { afterAll, beforeAll, expect, test } from 'bun:test';
import { spawn, type ChildProcess } from 'node:child_process';
import { chmodSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import { cleanEnv, versionNote } from '../src/env.ts';
import { partialTitle, stored, Translator, type Json } from '../src/translate.ts';

const root = mkdtempSync(join(tmpdir(), 'nebula-claude-'));
const dir = join(root, 'lume');
const logFile = join(root, 'claude.log');
const fake = join(import.meta.dir, '../../tests/fake-claude.mjs');
const events: { type: string; data: Json }[] = [];
let child: ChildProcess;
let seq = 0;
const answers = new Map<number, (v: Json) => void>();

function start() {
  child = spawn('node', [join(import.meta.dir, '../dist/bridge.mjs')], {
    env: { PATH: process.env.PATH, HOME: root, CLAUDE_CONFIG_DIR: join(root, '.claude'), NEBULA_CLAUDE: fake, NEBULA_VERSION: '9.9.9', FAKE_CLAUDE_LOG: logFile, ANTHROPIC_API_KEY: 'sk-never-used' },
    stdio: ['pipe', 'pipe', 'inherit'],
  });
  createInterface({ input: child.stdout! }).on('line', (l) => {
    const m = JSON.parse(l);
    if (m.event) events.push(m.event);
    else answers.get(m.id)?.(m);
  });
}

async function call(method: string, params: Json = {}): Promise<any> {
  const id = ++seq;
  const r = await new Promise<Json>((ok) => {
    answers.set(id, ok);
    child.stdin!.write(JSON.stringify({ id, method, params }) + '\n');
  });
  if (r.error) throw new Error(r.error);
  return r.result;
}

async function until(type: string, session: string, from = 0, match: (d: Json) => boolean = () => true): Promise<Json> {
  for (let i = 0; i < 500; i++) {
    const e = events.slice(from).find((e) => e.type === type && (e.data.sessionID ?? e.data.info?.sessionID) === session && match(e.data));
    if (e) return e.data;
    const failed = events.slice(from).find((e) => e.type === 'session.execution.failed' && e.data.sessionID === session);
    if (failed) throw new Error(failed.data.error.message);
    await Bun.sleep(20);
  }
  throw new Error(`no ${type} for ${session}; got ${events.slice(from).map((e) => e.type).join(' ')}`);
}

const log = () =>
  readFileSync(logFile, 'utf8')
    .trim()
    .split('\n')
    .map((l) => JSON.parse(l) as Json);
const uuid = (n: number) => `00000000-0000-4000-8000-00000000000${n}`;
const opened = (n: number, extra: Json = {}) => call('session.open', { session: `cc${n}`, uuid: uuid(n), dir, ...extra });
const text = (session: string, from: number) => events.slice(from).filter((e) => e.type === 'session.text.ended' && e.data.sessionID === session).map((e) => e.data.text);

beforeAll(() => {
  chmodSync(fake, 0o755);
  mkdirSync(dir);
  start();
});
afterAll(() => {
  child.kill();
  rmSync(root, { recursive: true, force: true });
});

test('what Claude Code offers, without the address or the organization', async () => {
  const l = await call('lists', { dir });
  expect(l.models.map((m: Json) => m.id)).toEqual(['default', 'sonnet', 'haiku']);
  expect(l.models[1].efforts).toContain('xhigh');
  expect(l.models[2].efforts).toEqual([]);
  expect(l.commands.map((c: Json) => c.name)).toContain('review-pr');
  expect(l.account).toEqual({ plan: 'Claude Max', provider: 'firstParty', apiKey: false });
  expect(JSON.stringify(l)).not.toContain('example.com');
});

test('a turn: streamed text, a tool, its cost and context, and no API key', async () => {
  await opened(1, { model: 'sonnet', effort: 'high', mcp: 'http://127.0.0.1:1/mcp/secret-token' });
  await call('session.instruct', { session: 'cc1', key: 'nebula', text: 'Be brief.' });
  await call('session.prompt', { session: 'cc1', text: 'hello there' });
  await until('session.execution.succeeded', 'cc1');
  expect(text('cc1', 0)).toEqual(['You said: hello there']);
  expect(events.filter((e) => e.type === 'session.text.delta').map((e) => e.data.delta).join('')).toBe('You said: hello there');
  const called = await until('session.tool.called', 'cc1');
  expect(called.input.file_path).toEndWith('README.md');
  await until('session.tool.success', 'cc1', 0, (d) => d.id === called.id);
  expect((await until('session.step.ended', 'cc1')).cost).toBeCloseTo(0.01);
  expect((await until('claude.context', 'cc1')).context.max).toBe(1000000);
  expect(events.find((e) => e.type === 'claude.model')?.data).toEqual({ id: 'claude-sonnet-5-6', context: 1000000, output: 128000 });
  const s = log().find((l) => l.start?.session === uuid(1))!.start;
  expect(s.apiKey).toBe(false);
  expect(s.app).toBe('nebula/9.9.9');
  expect(s.args.join(' ')).not.toContain('secret-token');
  expect(log().find((l) => l.prompt?.said === 'hello there')!.prompt).toMatchObject({ model: 'sonnet', effort: 'high' });
});

test('a permission is asked, answered for the conversation only, or refused', async () => {
  let from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'push it (needs permission)' });
  let asked = await until('permission.asked', 'cc1', from);
  expect(asked).toMatchObject({ action: 'Bash', resources: ['git push'], always: true });
  await call('session.reply', { session: 'cc1', request: asked.id, decision: 'always' });
  await until('session.execution.succeeded', 'cc1', from);
  expect(text('cc1', from)).toEqual(['Pushed.']);
  expect(log().filter((l) => l.permission).at(-1)!.permission.updatedPermissions[0].destination).toBe('session');
  from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'push it (needs permission)' });
  asked = await until('permission.asked', 'cc1', from);
  await call('session.reply', { session: 'cc1', request: asked.id, decision: 'reject' });
  await until('session.execution.succeeded', 'cc1', from);
  expect(text('cc1', from)).toEqual(['I did not push.']);
  expect(call('session.reply', { session: 'cc1', request: asked.id, decision: 'once' })).rejects.toThrow('nothing is waiting');
});

test('a question with options, answered or closed', async () => {
  let from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'ask me first' });
  let asked = await until('permission.asked', 'cc1', from);
  expect(asked.questions[0].options.map((o: Json) => o.label)).toEqual(['SQLite', 'Postgres']);
  await call('session.reply', { session: 'cc1', request: asked.id, decision: 'once', answers: { [asked.questions[0].question]: 'Postgres' } });
  await until('session.execution.succeeded', 'cc1', from);
  expect(text('cc1', from)).toEqual(['Going with Postgres.']);
  from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'ask me first' });
  asked = await until('permission.asked', 'cc1', from);
  await call('session.reply', { session: 'cc1', request: asked.id, decision: 'reject' });
  await until('session.execution.succeeded', 'cc1', from);
  expect(text('cc1', from)).toEqual(['No answer, so I stopped.']);
});

test('images go as images, and the model and effort change in the middle', async () => {
  const from = events.length;
  await call('session.configure', { session: 'cc1', model: 'haiku', effort: '' });
  await call('session.prompt', { session: 'cc1', text: 'look', files: [{ name: 'a.png', uri: 'data:image/png;base64,iVBORw0KGgo=' }] });
  await until('session.execution.succeeded', 'cc1', from);
  expect(text('cc1', from)).toEqual(['I see 1 image.']);
  expect(log().filter((l) => l.prompt).at(-1)!.prompt).toMatchObject({ model: 'haiku', images: 1, effort: null });
  expect(call('session.prompt', { session: 'cc1', files: [{ name: 'a.heic', uri: 'data:image/heic;base64,AAAA' }] })).rejects.toThrow('PNG, JPEG, GIF and WebP');
});

test('a subagent has a conversation of its own', async () => {
  const from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'use a subagent' });
  await until('session.execution.succeeded', 'cc1', from);
  const { child: sub } = await until('session.tool.called', 'cc1', from, (d) => !!d.child);
  const jobs = events.slice(from).filter((e) => e.type === 'experimental.job.updated').map((e) => e.data.info);
  expect(jobs[0]).toMatchObject({ kind: 'subagent', childSessionID: sub, agent: 'Explore', status: 'running' });
  expect(jobs.at(-1)!.status).toBe('completed');
  expect(text(sub, from)).toEqual(['Only main.rs calls it.']);
  expect(text('cc1', from)).toEqual(['One caller: main.rs.']);
});

test('a command left running shows and stops', async () => {
  const from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'start it in the background' });
  const { info } = await until('experimental.job.updated', 'cc1', from);
  expect(info).toMatchObject({ kind: 'shell', status: 'running' });
  await until('session.execution.succeeded', 'cc1', from);
  await call('task.stop', { session: 'cc1', task: info.id });
  await until('experimental.job.updated', 'cc1', from, (d) => d.info.status === 'cancelled');
});

test('interrupted, failed, and one more agent than may work at once waits its turn', async () => {
  let from = events.length;
  await call('limit', { agents: 1 });
  await call('session.prompt', { session: 'cc1', text: 'work slowly' });
  await until('session.execution.started', 'cc1', from);
  await opened(2);
  expect(await call('session.prompt', { session: 'cc2', text: 'second' })).toEqual({ state: 'waiting' });
  await Bun.sleep(150);
  expect(events.slice(from).some((e) => e.data.sessionID === 'cc2')).toBe(false);
  await call('session.interrupt', { session: 'cc1' });
  await until('session.execution.interrupted', 'cc1', from);
  await until('session.execution.succeeded', 'cc2', from);
  from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'fail now' });
  expect((await until('session.execution.failed', 'cc1', from)).error.message).toContain('overloaded');
});

test('one that waited its turn does not start after it is closed', async () => {
  const from = events.length;
  await call('limit', { agents: 1 });
  await call('session.prompt', { session: 'cc1', text: 'work slowly' });
  await until('session.execution.started', 'cc1', from);
  await opened(3);
  expect(await call('session.prompt', { session: 'cc3', text: 'edit everything' })).toEqual({ state: 'waiting' });
  await call('session.close', { session: 'cc3' });
  await call('session.interrupt', { session: 'cc1' });
  await until('session.execution.interrupted', 'cc1', from);
  await Bun.sleep(400);
  expect(events.slice(from).some((e) => e.data.sessionID === 'cc3')).toBe(false);
});

test('when the plan’s limit is reached the others wait until it resets', async () => {
  const from = events.length;
  await call('limit', { agents: 2 });
  await call('session.prompt', { session: 'cc1', text: 'reach the limit' });
  await until('session.execution.failed', 'cc1', from);
  expect(await call('session.prompt', { session: 'cc2', text: 'after it' })).toEqual({ state: 'waiting' });
  await until('session.execution.succeeded', 'cc2', from);
});

test('a session is read back and resumed by another process', async () => {
  const { messages: back } = await call('session.messages', { session: 'cc1', uuid: uuid(1), dir });
  expect(back[0]).toMatchObject({ type: 'user', text: 'hello there' });
  const read = back.find((m: Json) => m.type === 'assistant').content[0];
  expect(read).toMatchObject({ type: 'tool', name: 'Read', state: { status: 'completed' } });
  expect(read.state.error).toBeUndefined();
  const list = await call('sessions.list', { dir });
  expect(list.map((s: Json) => s.sessionId).sort()).toEqual([uuid(1), uuid(2)]);
  child.kill();
  start();
  await opened(1);
  const from = events.length;
  await call('session.prompt', { session: 'cc1', text: 'still there?' });
  await until('session.execution.succeeded', 'cc1', from);
  expect(log().filter((l) => l.start?.session === uuid(1)).at(-1)!.start.resumed).toBe(true);
});

test('going back to before a message is a copy of what came before it, and the first message leaves a new one', async () => {
  const at = async (id: string) => (await call('session.messages', { session: 'x', uuid: id, dir })).messages.filter((m: Json) => m.type === 'user').map((m: Json) => [m.id, m.text]);
  await opened(9);
  for (const [i, text] of ['one', 'two', 'three'].entries()) {
    const from = events.length;
    await call('session.prompt', { session: 'cc9', text, id: `10000000-0000-4000-8000-00000000000${i}` });
    await until('session.execution.succeeded', 'cc9', from);
  }
  const all = await at(uuid(9));
  expect(all.map((m: string[]) => m[1])).toEqual(['one', 'two', 'three']);
  // the id nebula gave it is the one it is kept with
  expect(all[1][0]).toBe('10000000-0000-4000-8000-000000000001');
  const copy = (await call('session.rewind', { uuid: uuid(9), dir, message: all[1][0] })).uuid;
  expect(copy).not.toBe(uuid(9));
  expect((await at(copy)).map((m: string[]) => m[1])).toEqual(['one']);
  expect(await at(uuid(9))).toEqual(all);
  const fresh = (await call('session.rewind', { uuid: uuid(9), dir, message: all[0][0] })).uuid;
  expect(fresh).not.toBe(uuid(9));
  expect(call('session.rewind', { uuid: uuid(9), dir, message: uuid(8) })).rejects.toThrow('no way back');
});

test('what nebula told it with a message is not read back as the person’s words', () => {
  const content = [{ type: 'text', text: '<context from="nebula">\nthe board changed\n</context>' }, { type: 'text', text: 'go on' }];
  const back = stored([{ type: 'user', uuid: 'u1', session_id: 's', parent_tool_use_id: null, message: { role: 'user', content } }] as any, 's');
  expect(back.map((m) => [m.id, m.type, m.text])).toEqual([['u1-context', 'synthetic', 'the board changed'], ['u1', 'user', 'go on']]);
});

test('the environment: nothing that changes who pays, nothing of a Claude that started nebula', () => {
  const e = cleanEnv({ PATH: '/bin', ANTHROPIC_API_KEY: 'k', ANTHROPIC_AUTH_TOKEN: 't', ANTHROPIC_BASE_URL: 'u', CLAUDECODE: '1', CLAUDE_CODE_SESSION_ID: 's', CLAUDE_CONFIG_DIR: '/c', NEBULA_VERSION: '1.0' });
  expect(e).toEqual({ PATH: '/bin', CLAUDE_CONFIG_DIR: '/c', CLAUDE_AGENT_SDK_CLIENT_APP: 'nebula/1.0' });
  expect(cleanEnv({ CLAUDE_CODE_USE_BEDROCK: '1' }).CLAUDE_CODE_USE_BEDROCK).toBe('1');
});

test('messages that did not stream still show, and a dead process takes its work with it', () => {
  const seen: { type: string; data: Json }[] = [];
  const t = new Translator('s', (type, data) => seen.push({ type, data }));
  t.on({ type: 'assistant', uuid: 'u1', parent_tool_use_id: null, message: { id: 'm1', content: [{ type: 'text', text: 'whole' }] } } as any);
  expect(seen).toEqual([{ type: 'session.text.ended', data: { sessionID: 's', assistantMessageID: 'u1', ordinal: 0, text: 'whole' } }]);
  t.on({ type: 'system', subtype: 'task_started', task_id: 'b', description: 'x', task_type: 'local_bash', is_backgrounded: true } as any);
  expect(t.running()).toHaveLength(1);
  t.ended();
  expect(t.running()).toHaveLength(0);
  expect(stored([{ type: 'user', uuid: 'a', session_id: 's', message: { content: '<command-name>/clear</command-name>' }, parent_tool_use_id: null, parent_agent_id: null }], 's')).toEqual([]);
});

test('a Claude Code of another kind is told, not guessed at', () => {
  expect(versionNote('2.1.354', '2.1.354')).toBeNull();
  expect(versionNote('2.2.0', '2.1.354')).toBeNull();
  expect(versionNote('2.1.9', '2.1.354')).toContain('older than the 2.1.354');
  expect(versionNote('1.9.999', '2.1.354')).toContain('claude update');
  expect(versionNote('3.0.0', '2.1.354')).toContain('newer');
  expect(versionNote('', '2.1.354')).toContain('did not say its version');
});

test('two calls that ask at once each wait for their own answer', async () => {
  await opened(7);
  const from = events.length;
  await call('session.prompt', { session: 'cc7', text: 'two at once' });
  const first = await until('permission.asked', 'cc7', from, (d) => d.resources[0] === 'make first');
  const second = await until('permission.asked', 'cc7', from, (d) => d.resources[0] === 'make second');
  await call('session.reply', { session: 'cc7', request: second.id, decision: 'once' });
  await until('session.tool.success', 'cc7', from, (d) => d.id === second.id);
  expect(events.slice(from).some((e) => e.type === 'permission.replied' && e.data.requestID === first.id)).toBe(false);
  await call('session.reply', { session: 'cc7', request: first.id, decision: 'once' });
  await until('session.execution.succeeded', 'cc7', from);
});

test('once it may do everything, what it was asking goes on; what the person has to choose still waits', async () => {
  let from = events.length;
  await call('session.prompt', { session: 'cc7', text: 'two at once' });
  await until('permission.asked', 'cc7', from, (d) => d.resources[0] === 'make second');
  await call('session.configure', { session: 'cc7', mode: 'bypassPermissions' });
  await until('session.execution.succeeded', 'cc7', from);
  from = events.length;
  await call('session.configure', { session: 'cc7', mode: 'default' });
  await call('session.prompt', { session: 'cc7', text: 'ask me first' });
  const q = await until('permission.asked', 'cc7', from);
  await call('session.configure', { session: 'cc7', mode: 'bypassPermissions' });
  expect(events.slice(from).some((e) => e.type === 'permission.replied')).toBe(false);
  await call('session.reply', { session: 'cc7', request: q.id, decision: 'once', answers: { 'Which database should it use?': 'SQLite' } });
  await until('session.execution.succeeded', 'cc7', from);
  // the mode can be chosen later, except by a role with limits of its own
  const flag = '--allow-dangerously-skip-permissions';
  await opened(8, { deny: ['Write'] });
  from = events.length;
  await call('session.prompt', { session: 'cc8', text: 'hello' });
  await until('session.execution.succeeded', 'cc8', from);
  const args = (n: number) => log().findLast((l) => l.start?.session === uuid(n))!.start.args as string[];
  // Claude Code refuses it to root
  expect(args(7).includes(flag)).toBe(process.getuid?.() !== 0);
  expect(args(8)).not.toContain(flag);
  expect(args(7).join(' ')).toMatch(/--thinking-display[= ]summarized/);
});

test('thinking counts from when it starts, and says so before its words come, if they do', async () => {
  for (const [said, words] of [['think', 'The rounding is off by one.'], ['think quietly', '']]) {
    const from = events.length;
    await call('session.prompt', { session: 'cc7', text: said });
    const began = await until('session.reasoning.started', 'cc7', from);
    expect(events.slice(from).some((e) => e.type === 'session.reasoning.ended')).toBe(false);
    const t = Date.now();
    const ended = await until('session.reasoning.ended', 'cc7', from);
    expect(ended).toMatchObject({ text: words, started: began.started });
    expect(t - began.started).toBeGreaterThan(400);
    await until('session.execution.succeeded', 'cc7', from);
  }
});

test('a long command says what it is while it is written', async () => {
  const from = events.length;
  await call('session.prompt', { session: 'cc7', text: 'write it all' });
  const p = await until('session.tool.input.progress', 'cc7', from);
  expect(p.title).toBe('cat > long.txt <<EOF');
  expect(p.size).toBeGreaterThan(500);
  await until('session.execution.succeeded', 'cc7', from);
  expect(partialTitle('{"file_path": "/a/b.rs", "content": "x')).toBe('/a/b.rs');
  expect(partialTitle('{"command": "echo \\"hi\\" \\u00')).toBe('echo "hi" ');
  expect(partialTitle('{"comm')).toBe('');
});
