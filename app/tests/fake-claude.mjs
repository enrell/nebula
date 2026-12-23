#!/usr/bin/env node
// A stand-in for the `claude` program, for tests: it speaks the stream-json protocol the Agent SDK uses and follows a
// script chosen by words in the message. It never reaches the network. What it was started with goes to the file in
// FAKE_CLAUDE_LOG, one JSON object a line, so a test can check it.
//   "needs permission"  asks to run git push         "ask me"     asks a question with options
//   "subagent"          launches a subagent          "background" leaves a command running
//   "two at once"       asks to run two commands together
//   "think"             thinks before it answers, its words all at the end; "think quietly" without words
//   "put X in FILE"    writes X in it, by a command
//   "write it all"      takes a while to write a long command
//   "slowly"            works until it is interrupted "fail"      ends in an error        "plan" presents a plan
import { randomUUID } from 'node:crypto';
import { appendFileSync, existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';

const args = process.argv.slice(2);
const arg = (n) => {
  const i = args.findIndex((a) => a === n || a.startsWith(n + '='));
  return i < 0 ? undefined : args[i].includes('=') ? args[i].slice(args[i].indexOf('=') + 1) : args[i + 1];
};
if (args.includes('--version') || args.includes('-v')) {
  console.log('2.1.354 (Claude Code)');
  process.exit(0);
}
const log = (v) => process.env.FAKE_CLAUDE_LOG && appendFileSync(process.env.FAKE_CLAUDE_LOG, JSON.stringify(v) + '\n');
const session = arg('--resume') ?? arg('--session-id') ?? randomUUID();
let model = arg('--model') ?? 'default';
let mode = arg('--permission-mode') ?? 'default';
let effort = arg('--effort') ?? null;
log({ start: { args, session, resumed: !!arg('--resume'), apiKey: 'ANTHROPIC_API_KEY' in process.env, app: process.env.CLAUDE_AGENT_SDK_CLIENT_APP, env: { LUME_API_KEY: 'LUME_API_KEY' in process.env } } });

const out = (m) => process.stdout.write(JSON.stringify(m) + '\n');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const say = (m) => out({ uuid: randomUUID(), session_id: session, ...m });
const EFFORTS = ['low', 'medium', 'high', 'xhigh', 'max'];
const MODELS = [
  { value: 'default', resolvedModel: 'claude-opus-5-6', displayName: 'Default (recommended)', description: 'Opus 5.6', supportsEffort: true, supportedEffortLevels: EFFORTS },
  { value: 'sonnet', resolvedModel: 'claude-sonnet-5-6', displayName: 'Sonnet 5.6', description: 'Most efficient for simpler tasks', supportsEffort: true, supportedEffortLevels: EFFORTS },
  { value: 'haiku', resolvedModel: 'claude-haiku-5-5', displayName: 'Haiku 5.5', description: 'Fastest for quick answers' },
];

// --- the transcript, where Claude Code keeps it: what the SDK lists and reads back
const project = join(process.env.CLAUDE_CONFIG_DIR ?? join(homedir(), '.claude'), 'projects', process.cwd().replace(/[^a-zA-Z0-9]/g, '-'));
const transcript = join(project, `${session}.jsonl`);
// one that goes on begins where it was
let last = existsSync(transcript) ? (readFileSync(transcript, 'utf8').trim().split('\n').map((l) => JSON.parse(l)).findLast((l) => /^(user|assistant)$/.test(l.type) && !l.isSidechain)?.uuid ?? null) : null;
function keep(type, message, uuid = randomUUID()) {
  if (args.includes('--no-session-persistence')) return;
  mkdirSync(project, { recursive: true });
  if (!existsSync(transcript)) writeFileSync(transcript, '');
  appendFileSync(transcript, JSON.stringify({ parentUuid: last, isSidechain: false, type, message, uuid, timestamp: new Date().toISOString(), sessionId: session, cwd: process.cwd(), version: '2.1.354', userType: 'external' }) + '\n');
  last = uuid;
}

// --- requests to the host (permissions), and its answers
const asked = new Map();
function ask(tool, input, extra = {}) {
  const request_id = randomUUID();
  out({ type: 'control_request', request_id, request: { subtype: 'can_use_tool', tool_name: tool, input, tool_use_id: extra.id ?? `toolu_${randomUUID().slice(0, 8)}`, permission_suggestions: extra.suggestions ?? [] } });
  return new Promise((r) => asked.set(request_id, r));
}

let stop = false;
let turns = 0;
let cost = 0;

async function text(words, parent = null) {
  const id = `msg_${randomUUID().slice(0, 8)}`;
  const ev = (event) => say({ type: 'stream_event', event, parent_tool_use_id: parent });
  ev({ type: 'message_start', message: { id, role: 'assistant', content: [] } });
  ev({ type: 'content_block_start', index: 0, content_block: { type: 'text', text: '' } });
  for (const w of words.split(/(?<= )/)) {
    ev({ type: 'content_block_delta', index: 0, delta: { type: 'text_delta', text: w } });
    await sleep(4);
  }
  ev({ type: 'content_block_stop', index: 0 });
  const message = { id, role: 'assistant', model, content: [{ type: 'text', text: words }] };
  say({ type: 'assistant', message, parent_tool_use_id: parent });
  ev({ type: 'message_stop' });
  if (!parent) keep('assistant', message);
}

/** what a message streams before it is whole: thinking (its words come at the end, as the real one sends them) or a long input */
async function stream(blocks) {
  const id = `msg_${randomUUID().slice(0, 8)}`;
  const ev = (event) => say({ type: 'stream_event', event, parent_tool_use_id: null });
  ev({ type: 'message_start', message: { id, role: 'assistant', content: [] } });
  for (const [index, b] of blocks.entries()) {
    ev({ type: 'content_block_start', index, content_block: b.start });
    for (const [ms, delta] of b.deltas) {
      await sleep(ms);
      if (delta) ev({ type: 'content_block_delta', index, delta });
    }
    ev({ type: 'content_block_stop', index });
  }
  ev({ type: 'message_stop' });
}

async function tool(name, input, result, { parent = null, id = `toolu_${randomUUID().slice(0, 8)}`, error = false, before } = {}) {
  const message = { id: `msg_${randomUUID().slice(0, 8)}`, role: 'assistant', model, content: [{ type: 'tool_use', id, name, input }] };
  say({ type: 'assistant', message, parent_tool_use_id: parent });
  if (!parent) keep('assistant', message);
  if (before) ({ result, error = false } = await before(id));
  await sleep(20);
  const back = { role: 'user', content: [{ type: 'tool_result', tool_use_id: id, content: result, ...(error ? { is_error: true } : {}) }] };
  say({ type: 'user', message: back, parent_tool_use_id: parent });
  if (!parent) keep('user', back);
}

async function turn(content) {
  stop = false;
  turns++;
  const said = typeof content === 'string' ? content : content.filter((c) => c.type === 'text').map((c) => c.text).join('\n');
  const images = Array.isArray(content) ? content.filter((c) => c.type === 'image').length : 0;
  log({ prompt: { said, images, model, effort, mode } });
  say({ type: 'system', subtype: 'init', claude_code_version: '2.1.354', model, apiKeySource: 'none', cwd: process.cwd(), tools: [], mcp_servers: [], permissionMode: mode, slash_commands: [], output_style: 'default', skills: [], plugins: [] });
  say({ type: 'rate_limit_event', rate_limit_info: { status: 'allowed', rateLimitType: 'five_hour', utilization: 0.16, resetsAt: Math.floor(Date.now() / 1000) + 3600, unifiedWindows: { five_hour: { utilization: 0.16, resetsAt: Math.floor(Date.now() / 1000) + 3600, status: 'allowed' }, seven_day: { utilization: 0.42, resetsAt: Math.floor(Date.now() / 1000) + 86400, status: 'allowed' } } } });
  let error = null;
  if (/You review one task/.test(prompt)) {
    // a reviewer of nebula's board: its verdict goes through nebula's own tool
    const criteria = (/## Acceptance criteria\n((?:\d+\. .*\n?)+)/.exec(said)?.[1].trim().split('\n') ?? []).map(() => ({ met: true, note: 'read by Claude' }));
    const input = { verdict: 'approve', summary: 'Claude read it: every criterion holds.', criteria, findings: [] };
    await tool('mcp__nebula__nebula_review', input, '', {
      before: async () => {
        const res = await fetch(nebula, { method: 'POST', body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'nebula_review', arguments: input } }) });
        const { result } = await res.json();
        return { result: result.content, error: !!result.isError };
      },
    });
    await text('Reviewed.');
  } else if (/reach the limit/.test(said)) {
    say({ type: 'rate_limit_event', rate_limit_info: { status: 'rejected', rateLimitType: 'five_hour', utilization: 1, isUsingOverage: false, resetsAt: Math.ceil(Date.now() / 1000) + 1 } });
    error = 'You have reached your usage limit';
  } else if (/needs permission/.test(said)) {
    let allowed = true;
    await tool('Bash', { command: 'git push' }, '', {
      before: async (id) => {
        const r = await ask('Bash', { command: 'git push' }, { id, suggestions: [{ type: 'addRules', rules: [{ toolName: 'Bash', ruleContent: 'git push' }], behavior: 'allow', destination: 'localSettings' }] });
        log({ permission: r });
        allowed = r.behavior === 'allow';
        return allowed ? { result: 'Everything up-to-date' } : { result: r.message, error: true };
      },
    });
    await text(allowed ? 'Pushed.' : 'I did not push.');
  } else if (/two at once/.test(said)) {
    const one = (command) => tool('Bash', { command }, '', { before: async (id) => ((await ask('Bash', { command }, { id })).behavior === 'allow' ? { result: 'ok' } : { result: 'no', error: true }) });
    await Promise.all([one('make first'), one('make second')]);
    await text('Both are done.');
  } else if (/think/.test(said)) {
    const words = /quietly/.test(said) ? null : { type: 'thinking_delta', thinking: 'The rounding is off by one.' };
    await stream([{ start: { type: 'thinking', thinking: '' }, deltas: [[1200, words]] }]);
    await text('I thought about it.');
  } else if (/write it all/.test(said)) {
    const id = `toolu_${randomUUID().slice(0, 8)}`;
    const command = `cat > long.txt <<EOF\n${'a line of it\n'.repeat(300)}EOF`;
    const json = JSON.stringify({ command });
    const parts = json.match(/[^]{1,700}/g);
    await stream([{ start: { type: 'tool_use', id, name: 'Bash', input: {} }, deltas: parts.map((partial_json) => [250, { type: 'input_json_delta', partial_json }]) }]);
    await tool('Bash', { command }, 'ok', { id });
    await text('Written.');
  } else if (/ask me/.test(said)) {
    const questions = [{ question: 'Which database should it use?', header: 'Database', multiSelect: false, options: [{ label: 'SQLite', description: 'One file, no server' }, { label: 'Postgres', description: 'A server of its own' }] }];
    let answer = '';
    await tool('AskUserQuestion', { questions }, '', {
      before: async (id) => {
        const r = await ask('AskUserQuestion', { questions }, { id });
        answer = r.behavior === 'allow' ? Object.values(r.updatedInput.answers).join(', ') : '';
        return answer ? { result: `The user chose ${answer}` } : { result: r.message ?? 'no answer', error: true };
      },
    });
    await text(answer ? `Going with ${answer}.` : 'No answer, so I stopped.');
  } else if (/present a plan/.test(said)) {
    let ok = false;
    await tool('ExitPlanMode', { plan: '## Plan\n1. Read the parser\n2. Fix the rounding' }, '', {
      before: async (id) => {
        ok = (await ask('ExitPlanMode', { plan: '## Plan\n1. Read the parser\n2. Fix the rounding' }, { id })).behavior === 'allow';
        return ok ? { result: 'Approved' } : { result: 'Not approved', error: true };
      },
    });
    await text(ok ? 'Starting with step 1.' : 'I will change the plan.');
  } else if (/subagent/.test(said)) {
    const id = `toolu_${randomUUID().slice(0, 8)}`;
    await tool('Agent', { description: 'Find the callers', prompt: 'Find who calls parse()', subagent_type: 'Explore' }, '', {
      id,
      before: async () => {
        const task_id = randomUUID().slice(0, 8);
        say({ type: 'system', subtype: 'task_started', task_id, tool_use_id: id, description: 'Find the callers', subagent_type: 'Explore', task_type: 'local_agent', is_backgrounded: false, prompt: 'Find who calls parse()' });
        await tool('Grep', { pattern: 'parse\\(', path: 'src' }, 'src/main.rs:12', { parent: id });
        await text('Only main.rs calls it.', id);
        say({ type: 'system', subtype: 'task_notification', task_id, tool_use_id: id, status: 'completed', output_file: '', summary: 'done' });
        return { result: [{ type: 'text', text: `Only main.rs calls it.\nagentId: ${task_id} (for resuming)` }] };
      },
    });
    await text('One caller: main.rs.');
  } else if (/wait for the build/.test(said)) {
    // a command that holds it until it is stopped, or sent to the background
    const task_id = randomUUID().slice(0, 8);
    await tool('Bash', { command: 'npm run build' }, '', {
      before: async (id) => {
        say({ type: 'system', subtype: 'task_started', task_id, tool_use_id: id, description: 'Build it', task_type: 'local_bash', is_backgrounded: false });
        const moved = await new Promise((resolve) => {
          release = () => resolve(true);
          const t = setInterval(() => stop && (clearInterval(t), resolve(false)), 30);
        });
        release = null;
        if (!moved) return { result: 'stopped', error: true };
        running.add(task_id);
        say({ type: 'system', subtype: 'task_updated', task_id, patch: { is_backgrounded: true } });
        return { result: `Command was manually backgrounded by user with ID: ${task_id}.` };
      },
    });
    if (!stop) await text('It builds by itself now.');
  } else if (/background/.test(said)) {
    const task_id = randomUUID().slice(0, 8);
    await tool('Bash', { command: 'npm run dev', run_in_background: true }, `Running in the background with ID ${task_id}`, {});
    say({ type: 'system', subtype: 'task_started', task_id, description: 'npm run dev', task_type: 'local_bash', is_backgrounded: true });
    running.add(task_id);
    await text('The server is up.');
  } else if (/put \S+ in \S+/.test(said)) {
    const [, what, where] = /put (\S+) in (\S+)/.exec(said);
    writeFileSync(join(process.cwd(), where), `${what}\n`);
    await tool('Bash', { command: `echo ${what} > ${where}` }, '', {});
    if (/slowly/.test(said)) for (let i = 0; i < 600 && !stop; i++) await sleep(50);
    if (!stop) await text('Put.');
  } else if (/slowly/.test(said)) {
    for (let i = 0; i < 600 && !stop; i++) await sleep(50);
    if (!stop) await text('Done, slowly.');
  } else if (/write a file/.test(said)) {
    writeFileSync(join(process.cwd(), 'notes.md'), 'a note\n');
    await tool('Write', { file_path: join(process.cwd(), 'notes.md'), content: 'a note\n' }, 'File created', {});
    await text('Written.');
  } else if (/fail now/.test(said)) {
    error = 'API Error: the model is overloaded';
  } else {
    await tool('Read', { file_path: join(process.cwd(), 'README.md') }, '# lume', {});
    await text(images ? `I see ${images} image${images > 1 ? 's' : ''}.` : `You said: ${said.split('\n').pop()}`);
  }
  cost += 0.01;
  const resolved = MODELS.find((m) => m.value === model)?.resolvedModel ?? model;
  const base = { type: 'result', duration_ms: 10, duration_api_ms: 5, num_turns: 1, total_cost_usd: cost, usage: { input_tokens: 1200, output_tokens: 40, cache_creation_input_tokens: 0, cache_read_input_tokens: 0 }, modelUsage: { [resolved]: { inputTokens: 1200, outputTokens: 40, cacheReadInputTokens: 0, cacheCreationInputTokens: 0, webSearchRequests: 0, costUSD: cost, contextWindow: 1000000, maxOutputTokens: 128000 } }, permission_denials: [] };
  if (stop) say({ ...base, subtype: 'error_during_execution', is_error: true, errors: ['interrupted'] });
  else if (error) say({ ...base, subtype: 'success', is_error: true, result: error });
  else say({ ...base, subtype: 'success', is_error: false, result: 'ok' });
}

const running = new Set();
let release = null;
const queue = [];
let busy = false;
async function pump() {
  if (busy) return;
  busy = true;
  while (queue.length) await turn(queue.shift());
  busy = false;
}

let servers = [];
let prompt = '';
let nebula = '';
function control(r) {
  switch (r.subtype) {
    case 'initialize':
      servers = Object.keys(r.mcpServers ?? {});
      prompt = r.appendSystemPrompt ?? '';
      nebula = r.mcpServers?.nebula?.url ?? '';
      log({ initialize: { tools: nebula, mcp: Object.keys(r.mcpServers ?? {}).sort(), ask: (typeof r.settings === 'string' ? JSON.parse(r.settings) : r.settings)?.permissions?.ask, append: r.appendSystemPrompt ?? '' } });
      return { ...(r.mcpServers ? { mcp_servers_applied: true } : {}), ...(r.settings ? { settings_applied: true } : {}), commands: [{ name: 'compact', description: 'Free up context by summarizing the conversation so far', argumentHint: '', builtin: true }, { name: 'review-pr', description: 'Review a pull request', argumentHint: '<number>' }], agents: [], output_style: 'default', available_output_styles: ['default'], models: MODELS, account: { email: 'someone@example.com', organization: 'Someone', subscriptionType: 'Claude Max', apiProvider: 'firstParty' }, pid: process.pid };
    case 'interrupt':
      stop = true;
      return {};
    case 'background_tasks':
      release?.();
      return { backgrounded: true };
    case 'set_model':
      model = r.model ?? 'default';
      return {};
    case 'set_permission_mode':
      mode = r.mode;
      return { mode };
    case 'apply_flag_settings':
      if ('effortLevel' in (r.settings ?? {})) effort = r.settings.effortLevel;
      return {};
    case 'get_context_usage':
      return { categories: [{ name: 'System prompt', tokens: 3088, kind: 'used' }, { name: 'System tools', tokens: 11044, kind: 'used' }, { name: 'Messages', tokens: 900 * turns, kind: 'used' }, { name: 'Free space', tokens: 985868 - 900 * turns, kind: 'free' }], totalTokens: 14132 + 900 * turns, maxTokens: 1000000, rawMaxTokens: 1000000, percentage: 1, model, gridRows: [], memoryFiles: [], mcpTools: [], agents: [], isAutoCompactEnabled: true, apiUsage: null };
    case 'mcp_status':
      return { mcpServers: servers.map((name) => ({ name, status: name === 'nebula' ? 'connected' : 'needs-auth' })) };
    case 'stop_task':
      if (running.delete(r.task_id)) say({ type: 'system', subtype: 'task_notification', task_id: r.task_id, status: 'stopped', output_file: '', summary: 'stopped' });
      return {};
    default:
      return {};
  }
}

createInterface({ input: process.stdin })
  .on('line', (line) => {
    if (!line.trim()) return;
    const m = JSON.parse(line);
    if (m.type === 'control_request') out({ type: 'control_response', response: { subtype: 'success', request_id: m.request_id, response: control(m.request) } });
    else if (m.type === 'control_response') {
      asked.get(m.response.request_id)?.(m.response.response);
      asked.delete(m.response.request_id);
    } else if (m.type === 'user') {
      keep('user', m.message, m.uuid);
      queue.push(m.message.content);
      void pump();
    }
  })
  .on('close', () => process.exit(0));
