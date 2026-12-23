#!/usr/bin/env node
// A stand-in for the Antigravity CLI's `agy acp`, for tests: the Agent Client Protocol as version 1.6.2 speaks it
// (recorded from the real one), with no account and no model. It keeps its conversations in $HOME/.fake-agy.
import { appendFileSync, existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { randomUUID } from 'node:crypto';
import { homedir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';

if (process.argv[2] !== 'acp') {
  console.log('1.6.2');
  process.exit(0);
}
const store = join(homedir(), '.fake-agy');
mkdirSync(store, { recursive: true });
const LOG = process.env.FAKE_AGY_LOG;
const log = (o) => LOG && appendFileSync(LOG, JSON.stringify(o) + '\n');
const send = (m) => process.stdout.write(JSON.stringify({ jsonrpc: '2.0', ...m }) + '\n');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
log({ start: { keys: Object.keys(process.env).filter((k) => /^(GEMINI|GOOGLE|LUME)/.test(k)) } });

const EFFORTS = { 'gemini-4-neon': ['low', 'medium', 'high', 'xhigh'], 'gemini-4-hydrogen': ['low', 'medium', 'high'], 'gemini-pro-orchestrator': [] };
const NAMES = { 'gemini-4-neon': 'Gemini Neon', 'gemini-4-hydrogen': 'Gemini Hydrogen', 'gemini-pro-orchestrator': 'Orchestrator (Carbon)' };
const opt = (v) => ({ value: v, name: NAMES[v] ?? v });
const options = (s) => [
  { id: 'model', type: 'select', currentValue: s.model, options: Object.keys(EFFORTS).map(opt) },
  ...(EFFORTS[s.model].length ? [{ id: 'thought_level', type: 'select', currentValue: s.effort, options: EFFORTS[s.model].map(opt) }] : []),
  { id: 'mode', type: 'select', currentValue: s.mode, options: ['default', 'accept-edits', 'auto', 'plan'].map(opt) },
];

/** open conversations; what is on disk is what was said */
const open = new Map();
const file = (id) => join(store, `${id}.json`);
const read = (id) => (existsSync(file(id)) ? JSON.parse(readFileSync(file(id), 'utf8')) : null);
const update = (s, u, keep = true) => {
  if (keep && !['usage_update', 'agent_message_chunk'].includes(u.sessionUpdate)) s.past.push(u);
  send({ method: 'session/update', params: { sessionId: s.id, update: u } });
};
const save = (s) => writeFileSync(file(s.id), JSON.stringify({ id: s.id, cwd: s.cwd, title: s.title, at: new Date().toISOString(), past: s.past, used: s.used }));

let asked = 0;
const waiting = new Map();
const ask = (method, params) =>
  new Promise((ok) => {
    const id = String(++asked);
    waiting.set(id, ok);
    send({ id, method, params });
  });

const OPTIONS = [
  { optionId: 'allow', name: 'Allow', kind: 'allow_once' },
  { optionId: 'deny', name: 'Deny', kind: 'reject_once' },
];
const KIND = { run_command: 'execute', write_file: 'edit', edit_file: 'edit', read_file: 'read' };

/** one tool call; false when it was refused, which ends the turn */
async function tool(s, name, args, { permission = false, run = () => ({}) } = {}) {
  const base = { toolCallId: `call_${randomUUID().slice(0, 8)}`, name, args, kind: KIND[name] ?? 'other', title: args.CommandLine ?? args.Path ?? `Run ${name}`, rawInput: args };
  update(s, { sessionUpdate: 'tool_call', ...base, status: 'in_progress' }, false);
  if (permission) {
    update(s, { sessionUpdate: 'tool_call_update', ...base, status: 'pending' }, false);
    const r = await ask('session/request_permission', { sessionId: s.id, toolCall: { sessionUpdate: 'tool_call', ...base, status: 'pending' }, options: OPTIONS });
    log({ answered: { name, args, outcome: r.outcome } });
    if (r.outcome?.optionId !== 'allow') {
      const u = { ...base, status: 'failed', rawOutput: { output: '' }, content: [{ type: 'content', content: { type: 'text', text: '' } }] };
      update(s, { sessionUpdate: 'tool_call_update', ...u }, false);
      s.past.push({ sessionUpdate: 'tool_call', ...u });
      return false;
    }
  }
  const u = { ...base, status: 'completed', ...(await run()) };
  update(s, { sessionUpdate: 'tool_call_update', ...u }, false);
  s.past.push({ sessionUpdate: 'tool_call', ...u });
  return true;
}
const printed = (text) => () => {
  const output = `Command exited with code 0.\n\nCommand output:\n${text}\r\n`;
  return { rawOutput: { output, exit_code: 0 }, content: [{ type: 'content', content: { type: 'text', text: output } }] };
};

async function say(s, text) {
  const messageId = `step-${s.past.length}`;
  for (const part of text.match(/.{1,12}/gs) ?? []) {
    update(s, { sessionUpdate: 'agent_message_chunk', messageId, content: { type: 'text', text: part } });
    await sleep(2);
  }
  s.past.push({ sessionUpdate: 'agent_message_chunk', messageId, content: { type: 'text', text } });
}

async function act(s, text) {
  const command = (line, more) => tool(s, 'run_command', { CommandLine: line, WaitMsBeforeAsync: 5000, toolSummary: 'Run it' }, more);
  if (text === '/compact') return say(s, 'Conversation compacted.');
  if (/crash/.test(text)) {
    console.error('out of memory');
    process.exit(3);
  }
  if (/needs permission/.test(text)) {
    if (!(await command('npm test', { permission: true, run: printed('ok') }))) return;
    return say(s, 'The tests pass.');
  }
  if (/publish it/.test(text)) {
    if (!(await command('git push origin main', { permission: true, run: printed('pushed') }))) return;
    return say(s, 'Pushed.');
  }
  if (/ask me/.test(text)) {
    const r = await ask('elicitation/create', { sessionId: s.id, mode: 'form', message: 'The agent has a question.', requestedSchema: { type: 'object', properties: { q1: { type: 'string', title: 'Tea or coffee?', oneOf: [{ const: '1', title: 'Tea' }, { const: '2', title: 'Coffee' }] }, q1_other: { type: 'string', title: 'Other' } } } });
    return say(s, `You chose ${JSON.stringify(r.content ?? r.action)}`);
  }
  if (/use the generator/.test(text)) {
    if (!(await tool(s, 'mcp_paid-art_make', { prompt: 'a tree', toolSummary: 'Make art' }, { permission: true, run: printed('made') }))) return;
    return say(s, 'Made.');
  }
  const put = /put (\S+) in (\S+)/.exec(text);
  if (put) {
    await command(`echo ${put[1]} > ${put[2]}`, { run: () => (writeFileSync(join(s.cwd, put[2]), `${put[1]}\n`), printed('')()) });
    return say(s, 'Put.');
  }
  if (/write it/.test(text)) {
    const path = join(s.cwd, 'out.txt');
    await tool(s, 'write_file', { Path: path, Content: 'hi\n' }, { run: () => (writeFileSync(path, 'hi\n'), { rawOutput: {}, content: [{ type: 'diff', path, newText: 'hi\n' }] }) });
    return say(s, 'Written.');
  }
  if (/tell nebula/.test(text)) {
    const url = s.servers.find((m) => m.name === 'nebula')?.url;
    await tool(s, 'mcp_nebula_nebula_agents', {}, {
      permission: true,
      run: async () => (await fetch(url, { method: 'POST', body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'nebula_agents', arguments: {} } }) }), printed('noted')()),
    });
    return say(s, 'Told.');
  }
  if (/slow/.test(text)) {
    for (let i = 0; i < 40 && !s.cancelled; i++) await sleep(50);
    if (s.cancelled) return;
  }
  if (/think/.test(text)) update(s, { sessionUpdate: 'agent_thought_chunk', messageId: 'step-t', content: { type: 'text', text: 'Looking at the folder first.' } });
  await command('ls', { run: printed('README.md') });
  await say(s, `You said: ${text}`);
}

function plain(prompt) {
  return prompt
    .filter((c) => c.type === 'text')
    .map((c) => c.text.replace(/<context from="nebula">[\s\S]*?<\/context>/g, ''))
    .join('')
    .trim();
}

async function prompt(s, id, content) {
  const text = plain(content);
  log({ prompt: { session: s.id, content, model: s.model, effort: s.effort, mode: s.mode } });
  for (const c of content) s.past.push({ sessionUpdate: 'user_message_chunk', content: c });
  s.title ||= text.slice(0, 40) || 'Image';
  if (s.turn) {
    // joins the turn: the message before it is answered at once, and the turn goes on under this one
    send({ id: s.turn, result: { stopReason: 'end_turn', usage: { inputTokens: 10, outputTokens: 1 } } });
    s.turn = id;
    s.joined.push(text);
    return;
  }
  s.turn = id;
  s.cancelled = false;
  s.joined = [];
  update(s, { sessionUpdate: 'usage_update', used: s.used, size: 1048576 });
  await act(s, text);
  if (!s.cancelled) for (const j of s.joined) await say(s, ` And you said: ${j}`);
  s.used += 21000;
  update(s, { sessionUpdate: 'usage_update', used: s.used, size: 1048576 });
  save(s);
  send({ id: s.turn, result: { stopReason: s.cancelled ? 'cancelled' : 'end_turn', usage: { inputTokens: 21000, outputTokens: 300 } } });
  s.turn = null;
}

const fail = (code, message) => Object.assign(new Error(message), { code });
const signedOut = () => existsSync(join(store, 'signed-out'));

function begin(id, p, past) {
  const a = p._meta?.antigravity ?? {};
  const s = { id, cwd: p.cwd, servers: p.mcpServers, model: 'gemini-4-neon', effort: 'high', mode: 'default', past: past?.past ?? [], used: past?.used ?? 0, title: past?.title ?? '', turn: null, joined: [] };
  open.set(id, s);
  log({ open: { id, cwd: p.cwd, again: !!past, servers: p.mcpServers, append: a.systemPrompt?.append, eager: a.eagerMcpServers } });
  return s;
}

const methods = {
  initialize: (p) => (log({ initialize: p }), { protocolVersion: 1, agentCapabilities: { loadSession: true, promptCapabilities: { image: true, embeddedContext: true }, sessionCapabilities: { close: {}, list: {} } }, agentInfo: { name: 'Antigravity ACP Server', version: '1.6.2' }, authMethods: [] }),
  'session/new': (p) => {
    if (signedOut()) throw fail(-32000, 'Authentication required');
    const s = begin(randomUUID(), p);
    setTimeout(() => update(s, { sessionUpdate: 'available_commands_update', availableCommands: [{ name: 'compact', description: 'Compact the conversation now.' }, { name: 'plan', description: 'Plan carefully before executing a task.' }] }, false), 5);
    return { sessionId: s.id, configOptions: options(s), _meta: { antigravity: { tier: { id: 'g1-pro-tier', name: 'Google AI Pro' } } } };
  },
  'session/load': (p) => {
    const past = read(p.sessionId);
    if (!past) throw fail(-32002, 'Session not found');
    const s = begin(p.sessionId, p, past);
    for (const u of past.past) send({ method: 'session/update', params: { sessionId: s.id, update: u } });
    update(s, { sessionUpdate: 'usage_update', used: s.used, size: 1048576 });
    return { configOptions: options(s) };
  },
  'session/close': (p) => (open.delete(p.sessionId), {}),
  'session/list': (p) => ({
    sessions: readdirSync(store)
      .filter((f) => f.endsWith('.json'))
      .map((f) => read(f.slice(0, -5)))
      .filter((s) => !p.cwd || s.cwd === p.cwd)
      .map((s) => ({ sessionId: s.id, cwd: s.cwd, title: s.title, updatedAt: s.at })),
  }),
  'session/set_config_option': (p) => {
    const s = open.get(p.sessionId);
    if (!s) throw fail(-32002, 'Session not found');
    if (p.configId === 'model') {
      if (!EFFORTS[p.value]) throw fail(-32602, `unknown model ${p.value}`);
      s.model = p.value;
      s.effort = 'high';
    } else if (p.configId === 'thought_level') s.effort = p.value;
    else if (p.configId === 'mode') s.mode = p.value;
    return { configOptions: options(s) };
  },
};

createInterface({ input: process.stdin })
  .on('line', (line) => {
    const m = JSON.parse(line);
    if (!m.method) {
      waiting.get(m.id)?.(m.result ?? {});
      waiting.delete(m.id);
      return;
    }
    if (m.method === 'session/cancel') {
      const s = open.get(m.params.sessionId);
      if (s) s.cancelled = true;
      return;
    }
    if (m.method === 'session/prompt') {
      const s = open.get(m.params.sessionId);
      if (!s) return send({ id: m.id, error: { code: -32002, message: 'Session not found' } });
      return void prompt(s, m.id, m.params.prompt);
    }
    try {
      const f = methods[m.method];
      if (!f) throw fail(-32601, 'Method not found');
      send({ id: m.id, result: f(m.params) });
    } catch (e) {
      send({ id: m.id, error: { code: e.code ?? -32603, message: e.message } });
    }
  })
  .on('close', () => process.exit(0));
