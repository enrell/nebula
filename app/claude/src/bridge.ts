// nebula's Claude engine: a process nebula-core starts, which drives the Claude Code installed on this machine through
// Anthropic's Agent SDK. Requests come on stdin and answers and events leave on stdout, one JSON object a line:
//   {id, method, params}  ->  {id, result} or {id, error};  events: {event: {type, data}}
//
// Claude Code runs unmodified, as the person signed in to it. This process never signs in, never reads or keeps a
// credential, and tells Claude Code which app it is.
import {
  archiveSession,
  forkSession,
  getSessionInfo,
  getSessionMessages,
  getSubagentMessages,
  listSessions,
  query,
  renameSession,
  unarchiveSession,
  type EffortLevel,
  type Options,
  type PermissionMode,
  type PermissionResult,
  type PermissionUpdate,
  type Query,
  type SDKMessage,
  type SDKUserMessage,
} from '@anthropic-ai/claude-agent-sdk';
import { execFile } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { open, readFile } from 'node:fs/promises';
import { extname } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';
// the Claude Code this Agent SDK was made for
import { claudeCodeVersion as MADE_FOR } from '../node_modules/@anthropic-ai/claude-agent-sdk/package.json';
import { cleanEnv, versionNote } from './env.ts';
import { agentIdOf, contextUsed, stored, Translator, type Json } from './translate.ts';

const CLAUDE = process.env.NEBULA_CLAUDE ?? 'claude';
/** a process with nothing to do is let go after this long; the next message resumes its session */
const IDLE_MS = Number(process.env.NEBULA_CLAUDE_IDLE_MS ?? 10 * 60_000);

const send = (v: Json) => process.stdout.write(JSON.stringify(v) + '\n');
const emit = (type: string, data: Json) => send({ event: { type, data } });

/** Agents at work at the same time: the plan's limits are meant for one person's ordinary use */
let limit = Math.max(1, Number(process.env.NEBULA_CLAUDE_AGENTS ?? 2));
const working = new Set<Session>();
const waiting: Session[] = [];

/** when the plan's limit that was reached resets: until then no agent starts, instead of each one failing in turn */
let pausedUntil = 0;
const free = () => working.size < limit && Date.now() >= pausedUntil;

function next() {
  while (free() && waiting.length) waiting.shift()!.release();
}

function limits(l: Json) {
  // a limit of one model alone does not stop the others
  const all = ['five_hour', 'seven_day'].includes(l.rateLimitType);
  if (l.status === 'rejected' && all && !l.isUsingOverage && l.resetsAt * 1000 > Date.now()) {
    pausedUntil = l.resetsAt * 1000;
    // looked at again every so often: a computer that slept wakes with its timers late
    const wait = () => (Date.now() >= pausedUntil ? next() : void setTimeout(wait, Math.min(60_000, pausedUntil - Date.now() + 500)));
    wait();
  } else if (l.status !== 'rejected' && pausedUntil) {
    pausedUntil = 0;
    next();
  }
  emit('claude.limits', { limits: l });
}

/** A list the SDK reads as it grows */
class Input implements AsyncIterable<SDKUserMessage> {
  private items: SDKUserMessage[] = [];
  private wake: (() => void) | null = null;
  private done = false;
  push(m: SDKUserMessage) {
    this.items.push(m);
    this.wake?.();
  }
  end() {
    this.done = true;
    this.wake?.();
  }
  async *[Symbol.asyncIterator]() {
    for (;;) {
      while (this.items.length) yield this.items.shift()!;
      if (this.done) return;
      await new Promise<void>((r) => (this.wake = r));
      this.wake = null;
    }
  }
}

interface Setup {
  dir: string;
  model?: string;
  effort?: string;
  mode?: PermissionMode;
  mcp?: string;
  title?: string;
  /** nebula's connectors: the servers this workspace has, the ones it goes without, and the ones whose every use asks */
  connectors?: { on: Record<string, any>; off: string[]; ask: string[] };
  /** what its role on the board may do without asking, and never: Claude Code's own permission rules */
  allow?: string[];
  deny?: string[];
}

interface Ask {
  input: Json;
  tool: string;
  suggestions: PermissionUpdate[];
  answer: (r: PermissionResult) => void;
}

class Session {
  private q: Query | null = null;
  private input: Input | null = null;
  private translator: Translator;
  private held: SDKUserMessage[] = [];
  private notes: string[] = [];
  private asks = new Map<string, Ask>();
  private interrupted = false;
  private idle: ReturnType<typeof setTimeout> | null = null;
  private stderr = '';
  /** counts what closes or interrupts it, for a start that was under way */
  private epoch = 0;
  /** told once to each process, at its start; a change later goes with the next message */
  instructions = new Map<string, string>();

  constructor(
    readonly id: string,
    readonly uuid: string,
    public setup: Setup,
  ) {
    this.translator = new Translator(id, emit);
  }

  private options(resume: boolean): Options {
    const s = this.setup;
    return {
      pathToClaudeCodeExecutable: CLAUDE,
      cwd: s.dir,
      env: cleanEnv(process.env),
      ...(resume ? { resume: this.uuid } : { sessionId: this.uuid, ...(s.title ? { title: s.title } : {}) }),
      ...(s.model ? { model: s.model } : {}),
      ...(s.effort ? { effort: s.effort as EffortLevel } : {}),
      permissionMode: s.mode ?? 'default',
      // lets the person choose that mode later, in a session already running. Never for a role with limits of its own, and
      // Claude Code refuses to start with it as root
      ...(!s.allow?.length && !s.deny?.length && process.getuid?.() !== 0 ? { allowDangerouslySkipPermissions: true } : {}),
      // without it the newer models send their thinking empty: this is the summary Anthropic gives in its place
      extraArgs: { 'thinking-display': 'summarized' },
      systemPrompt: { type: 'preset', preset: 'claude_code', append: [...this.instructions.values()].join('\n\n') },
      settingSources: ['user', 'project', 'local'],
      mcpServers: { ...(s.connectors?.on ?? {}), ...(s.mcp ? { nebula: { type: 'http', url: s.mcp } } : {}) },
      // signed in to from Claude Code itself, a connector is there in every session: the ones that are off stay out
      disallowedTools: [...(s.connectors?.off ?? []).map((id) => `mcp__${id}`), ...(s.deny ?? [])],
      ...(s.allow?.length ? { allowedTools: s.allow } : {}),
      ...(s.connectors?.ask.length ? { settings: { permissions: { ask: s.connectors.ask.map((id) => `mcp__${id}`) } } } : {}),
      // over stdin: the address holds a secret, and anyone on the machine can read a command line
      mcpServersDelivery: 'initialize',
      settingsDelivery: 'initialize',
      includePartialMessages: true,
      forwardSubagentText: true,
      canUseTool: (tool, input, o) => this.ask(tool, input, o),
      stderr: (d) => (this.stderr = (this.stderr + d).slice(-2000)),
    };
  }

  /** false when it was closed or interrupted meanwhile */
  private async start() {
    if (this.q) return true;
    const epoch = this.epoch;
    const known = await getSessionInfo(this.uuid, { dir: this.setup.dir }).catch(() => undefined);
    if (epoch !== this.epoch) return false;
    this.stderr = '';
    this.input = new Input();
    const q = query({ prompt: this.input, options: this.options(!!known) });
    this.q = q;
    void this.follow(q);
    return true;
  }

  private async follow(q: Query) {
    let failure = '';
    try {
      for await (const m of q) this.on(m);
    } catch (e) {
      failure = (e as Error).message || String(e);
    }
    if (this.q !== q) return; // closed on purpose
    this.q = null;
    this.input = null;
    this.translator.ended();
    this.dropAsks();
    if (working.has(this)) {
      if (this.interrupted) this.finish('interrupted');
      else this.finish('failed', failure || this.stderr.trim() || 'Claude Code ended');
    }
  }

  private on(m: SDKMessage) {
    const sessionID = this.id;
    this.translator.on(m);
    if (m.type === 'system' && m.subtype === 'init') {
      // a turn nobody asked for: work left in the background ended, and it goes on from there
      this.begin();
      emit('claude.init', { sessionID, version: m.claude_code_version, model: m.model, apiKeySource: m.apiKeySource, mode: m.permissionMode });
    } else if (m.type === 'system' && m.subtype === 'status' && m.permissionMode && m.permissionMode !== this.setup.mode) {
      this.setup.mode = m.permissionMode;
      emit('claude.mode', { sessionID, mode: m.permissionMode });
    } else if (m.type === 'rate_limit_event') {
      limits(m.rate_limit_info);
    } else if (m.type === 'result') {
      for (const [id, u] of Object.entries(m.modelUsage ?? {})) if (u.contextWindow) emit('claude.model', { id: u.canonicalModel ?? id, context: u.contextWindow, output: u.maxOutputTokens });
      if (this.interrupted) this.finish('interrupted');
      else if (m.is_error) this.finish('failed', 'errors' in m && m.errors.length ? m.errors.join('\n') : 'result' in m && m.result ? m.result : m.subtype.replaceAll('_', ' '));
      else this.finish('succeeded');
      void this.context().then(
        (c) => c && emit('claude.context', { sessionID, context: c }),
        () => {},
      );
    }
  }

  private begin() {
    if (this.idle) clearTimeout(this.idle);
    this.idle = null;
    if (working.has(this)) return;
    working.add(this);
    this.interrupted = false;
    emit('session.execution.started', { sessionID: this.id });
  }

  private finish(how: 'succeeded' | 'failed' | 'interrupted', message?: string) {
    if (!working.delete(this)) return;
    this.interrupted = false;
    emit(`session.execution.${how}`, { sessionID: this.id, ...(message ? { error: { message } } : {}) });
    this.rest();
    this.renew();
    next();
  }

  private stale = false;
  private renew() {
    if (!this.stale || working.has(this) || this.translator.running().length) return;
    this.close();
  }

  private rest() {
    if (this.idle) clearTimeout(this.idle);
    this.idle = setTimeout(() => {
      if (!working.has(this) && !this.translator.running().length) this.close();
      else this.rest();
    }, IDLE_MS);
    this.idle.unref?.();
  }

  /** its turn to work */
  release() {
    this.begin();
    const held = this.held.splice(0);
    this.start().then(
      (started) => started && held.forEach((m) => this.input?.push(m)),
      (e) => this.finish('failed', (e as Error).message),
    );
  }

  note(text: string) {
    this.notes.push(text);
  }

  instruct(key: string, text: string) {
    if (this.instructions.get(key) === text) return;
    this.instructions.set(key, text);
    if (this.q) this.note(text);
  }

  /** `uuid`: how Claude Code keeps the message, to go back to it later */
  prompt(content: Json[], uuid?: string) {
    const only = content.length === 1 && content[0].type === 'text' ? (content[0].text as string) : null;
    // a command is one only when it is all the message says: what nebula has to add waits for the next one
    const command = only?.startsWith('/');
    const notes = command ? [] : this.notes.splice(0).map((text) => ({ type: 'text', text: `<context from="nebula">\n${text}\n</context>` }));
    this.held.push({ type: 'user', ...(uuid ? { uuid: uuid as SDKUserMessage['uuid'] } : {}), parent_tool_use_id: null, message: { role: 'user', content: (command ? only : [...notes, ...content]) as any } });
    if (working.has(this)) {
      // Claude Code takes a message in the middle of its work
      if (this.input) for (const m of this.held.splice(0)) this.input.push(m);
      return 'sent';
    }
    if (free()) {
      this.release();
      return 'sent';
    }
    if (!waiting.includes(this)) waiting.push(this);
    return 'waiting';
  }

  async interrupt() {
    const at = waiting.indexOf(this);
    if (at >= 0) {
      waiting.splice(at, 1);
      this.held = [];
      emit('session.execution.interrupted', { sessionID: this.id });
      return;
    }
    if (!working.has(this)) return;
    this.interrupted = true;
    this.dropAsks();
    if (this.q) return void (await this.q.interrupt());
    // it was about to start
    this.epoch++;
    this.finish('interrupted');
  }

  /** What it waits for goes on in the background, as Ctrl+B does in Claude Code; false when there was nothing */
  async background(): Promise<boolean> {
    return working.has(this) && !!this.q && (await this.q.backgroundTasks());
  }

  private ask(tool: string, input: Json, o: Parameters<NonNullable<Options['canUseTool']>>[2]): Promise<PermissionResult> {
    // nebula's own tools need no asking: the server this process registered, not one that took its name
    if (o.mcpServer?.name === 'nebula' && o.mcpServer.source === 'dynamic') return Promise.resolve({ behavior: 'allow', updatedInput: input });
    return new Promise((resolve) => {
      const id = o.toolUseID;
      const answer = (r: PermissionResult) => {
        if (!this.asks.delete(id)) return;
        emit('permission.replied', { sessionID: this.id, requestID: id });
        resolve(r);
      };
      this.asks.set(id, { tool, input, suggestions: o.suggestions ?? [], answer });
      o.signal.addEventListener('abort', () => answer({ behavior: 'deny', message: 'Interrupted' }));
      const what = input.command ?? input.file_path ?? input.path ?? input.url ?? input.pattern ?? (input.tool_name ? [input.toolset_name, input.tool_name].filter(Boolean).join('.') : o.blockedPath);
      emit('permission.asked', {
        id,
        sessionID: this.id,
        action: tool,
        resources: what ? [String(what)] : [],
        message: o.title ?? o.description ?? o.decisionReason ?? '',
        always: !!o.suggestions?.length && !o.suppressAlwaysAllowRule,
        ...(tool === 'AskUserQuestion' ? { questions: input.questions } : {}),
        ...(tool === 'ExitPlanMode' ? { plan: input.plan ?? '' } : {}),
      });
    });
  }

  reply(id: string, decision: string, p: Json) {
    const a = this.asks.get(id);
    if (!a) throw new Error('nothing is waiting for that answer');
    if (decision === 'reject') return a.answer({ behavior: 'deny', message: p.message || (a.tool === 'AskUserQuestion' ? 'The user closed the question without answering.' : 'The user did not allow this.') });
    if (a.tool === 'AskUserQuestion') return a.answer({ behavior: 'allow', updatedInput: { ...a.input, answers: p.answers ?? {} } });
    // "always" holds for this conversation: the person's own settings files are left as they are
    const updatedPermissions = decision === 'always' ? a.suggestions.map((s) => ({ ...s, destination: 'session' as const })) : undefined;
    a.answer({ behavior: 'allow', updatedInput: a.input, ...(updatedPermissions ? { updatedPermissions } : {}) });
  }

  /** The person just said it may do everything: what it was asking for is no longer a question. What the person has to
   *  choose, and the connectors whose every use asks, still are. */
  private allowAsked() {
    const always = (this.setup.connectors?.ask ?? []).map((id) => `mcp__${id}__`);
    for (const a of [...this.asks.values()]) {
      if (['AskUserQuestion', 'ExitPlanMode'].includes(a.tool) || always.some((p) => a.tool.startsWith(p))) continue;
      a.answer({ behavior: 'allow', updatedInput: a.input });
    }
  }

  private dropAsks() {
    for (const a of [...this.asks.values()]) a.answer({ behavior: 'deny', message: 'Interrupted' });
  }

  async configure(p: Partial<Setup>) {
    const was = { ...this.setup };
    Object.assign(this.setup, p);
    if (!this.q) return;
    if (JSON.stringify([this.setup.connectors, this.setup.mcp]) !== JSON.stringify([was.connectors, was.mcp])) {
      // its process has the servers it started with: it ends, and the next message starts one that goes on from there
      this.stale = true;
      this.renew();
      if (!this.q) return;
    }
    if (this.setup.model !== was.model) await this.q.setModel(this.setup.model);
    if (this.setup.effort !== was.effort) await this.q.applyFlagSettings({ effortLevel: (this.setup.effort || null) as any });
    if (this.setup.mode !== was.mode) {
      try {
        await this.q.setPermissionMode(this.setup.mode ?? 'default');
      } catch (e) {
        this.setup.mode = was.mode;
        throw e;
      }
      if (this.setup.mode === 'bypassPermissions') this.allowAsked();
    }
  }

  async context() {
    if (!this.q) return null;
    const c = await this.q.getContextUsage();
    return { total: c.totalTokens, max: c.rawMaxTokens, percentage: c.percentage, model: c.model, categories: c.categories.map((x) => ({ name: x.name, tokens: x.tokens, kind: x.kind })) };
  }

  async mcp() {
    return this.q ? await this.q.mcpServerStatus() : [];
  }

  async stopTask(id: string) {
    await this.q?.stopTask(id);
  }

  outputFile(id: string) {
    return this.translator.outputFile(id);
  }

  close() {
    this.stale = false;
    this.epoch++;
    this.held = [];
    const at = waiting.indexOf(this);
    if (at >= 0) waiting.splice(at, 1);
    const q = this.q;
    this.q = null;
    this.input?.end();
    this.input = null;
    if (this.idle) clearTimeout(this.idle);
    this.dropAsks();
    this.translator.ended();
    q?.close();
    if (working.delete(this)) next();
  }
}

const sessions = new Map<string, Session>();

function session(p: Json): Session {
  const s = sessions.get(p.session);
  if (!s) throw new Error(`no Claude session ${p.session}`);
  return s;
}

const IMAGES: Record<string, string> = { '.png': 'image/png', '.jpg': 'image/jpeg', '.jpeg': 'image/jpeg', '.gif': 'image/gif', '.webp': 'image/webp' };

/** A message's text and files as Claude takes them: images and PDFs themselves, the folder's other files by name */
export async function contentOf(text: string, files: Json[]): Promise<Json[]> {
  const out: Json[] = [];
  const names: string[] = [];
  for (const f of files) {
    const uri = String(f.uri ?? '');
    if (uri.startsWith('data:')) {
      const m = /^data:([^;,]*)[^,]*?(;base64)?,(.*)$/s.exec(uri);
      if (!m) throw new Error(`${f.name}: cannot be read`);
      const [, mime, b64, body] = m;
      const data = b64 ? body : Buffer.from(decodeURIComponent(body)).toString('base64');
      if (Object.values(IMAGES).includes(mime)) out.push({ type: 'image', source: { type: 'base64', media_type: mime, data } });
      else if (mime === 'application/pdf') out.push({ type: 'document', title: f.name, source: { type: 'base64', media_type: mime, data } });
      else if (mime.startsWith('image/')) throw new Error(`${f.name}: Claude reads PNG, JPEG, GIF and WebP images`);
      else out.push({ type: 'document', title: f.name, source: { type: 'text', media_type: 'text/plain', data: Buffer.from(data, 'base64').toString('utf8') } });
    } else if (uri.startsWith('file:')) {
      const path = fileURLToPath(uri);
      const mime = IMAGES[extname(path).toLowerCase()];
      if (mime) out.push({ type: 'image', source: { type: 'base64', media_type: mime, data: (await readFile(path)).toString('base64') } });
      else names.push(path);
    }
  }
  const said = [text, names.length ? `Files attached by the user: ${names.join(', ')}` : ''].filter((t) => t.trim()).join('\n\n');
  if (said) out.push({ type: 'text', text: said });
  return out;
}

const version = () =>
  new Promise<string>((ok) => {
    execFile(CLAUDE, ['--version'], { env: cleanEnv(process.env), timeout: 15_000, windowsHide: true }, (_, out) => ok(/\d+\.\d+\.\d+/.exec(String(out))?.[0] ?? ''));
  });

/** What Claude Code offers in a folder (models, commands, who is signed in), asked without sending a message */
async function lists(dir: string) {
  const input = new Input();
  const q = query({
    prompt: input,
    options: { pathToClaudeCodeExecutable: CLAUDE, cwd: dir, env: cleanEnv(process.env), persistSession: false, strictMcpConfig: true, settingSources: ['user', 'project', 'local'], settings: { disableAllHooks: true }, settingsDelivery: 'initialize' },
  });
  const drain = (async () => {
    for await (const _ of q);
  })();
  const installed = version();
  let late: ReturnType<typeof setTimeout>;
  try {
    const r = await Promise.race([
      q.initializationResult(),
      drain.then(() => Promise.reject(new Error('Claude Code ended before it answered'))),
      new Promise<never>((_, no) => (late = setTimeout(() => no(new Error('Claude Code did not answer in 30 seconds')), 30_000))),
    ]);
    return {
      models: r.models.map((m) => ({ id: m.value, resolved: m.resolvedModel, name: m.displayName, description: m.description, older: !!(m as Json).overflow, efforts: m.supportsEffort ? (m.supportedEffortLevels ?? []) : [] })),
      commands: r.commands.map((c) => ({ name: c.name, description: c.description })),
      // never the address or the organization: only the plan, to say what the agents use
      account: { plan: r.account.subscriptionType ?? null, provider: r.account.apiProvider ?? null, apiKey: !!r.account.apiKeySource && r.account.apiKeySource !== 'none' },
      note: versionNote(await installed, MADE_FOR),
    };
  } catch (e) {
    // most likely the reason, when there is one
    const note = versionNote(await installed, MADE_FOR);
    throw note ? new Error(`${(e as Error).message}. ${note}`) : e;
  } finally {
    clearTimeout(late!);
    input.end();
    q.close();
    drain.catch(() => {});
  }
}

const methods: Record<string, (p: Json) => unknown> = {
  lists: (p) => lists(p.dir),
  // how the MCP servers do in the sessions that have a process now
  'mcp.status': async (p) => {
    const out: Json = {};
    for (const id of p.sessions as string[]) {
      for (const m of (await sessions.get(id)?.mcp()) ?? []) out[m.name] = { status: m.status, ...(m.error ? { error: m.error } : {}) };
    }
    return out;
  },
  // a variable the person set or removed: the processes started from now on have it
  env: (p) => {
    if (p.value == null) delete process.env[p.name];
    else process.env[p.name] = p.value;
    return true;
  },
  limit: (p) => {
    limit = Math.max(1, Number(p.agents) || 1);
    next();
    return true;
  },
  'session.open': (p) => {
    const setup: Setup = { dir: p.dir, model: p.model || undefined, effort: p.effort || undefined, mode: p.mode || undefined, mcp: p.mcp || undefined, title: p.title || undefined, connectors: p.connectors || undefined, allow: p.allow || undefined, deny: p.deny || undefined };
    if (!sessions.has(p.session)) sessions.set(p.session, new Session(p.session, p.uuid, setup));
    return true;
  },
  'session.configure': async (p) => {
    const next: Partial<Setup> = {};
    if ('model' in p) next.model = p.model || undefined;
    if ('effort' in p) next.effort = p.effort || undefined;
    if ('mode' in p) next.mode = p.mode || undefined;
    if ('connectors' in p) next.connectors = p.connectors || undefined;
    if ('mcp' in p) next.mcp = p.mcp || undefined;
    await session(p).configure(next);
    return true;
  },
  'session.instruct': (p) => (session(p).instruct(p.key, p.text), true),
  'session.note': (p) => (session(p).note(p.text), true),
  'session.prompt': async (p) => {
    const s = session(p);
    return { state: s.prompt(await contentOf(p.text ?? '', p.files ?? []), p.id) };
  },
  'session.interrupt': async (p) => (await session(p).interrupt(), true),
  'session.background': (p) => session(p).background(),
  'session.reply': (p) => (session(p).reply(p.request, p.decision, p), true),
  'session.context': (p) => session(p).context(),
  'session.close': (p) => {
    sessions.get(p.session)?.close();
    sessions.delete(p.session);
    return true;
  },
  // a session's conversation, or that of one of its subagents (`tool`: the call that launched it)
  'session.messages': async (p) => {
    const all = await getSessionMessages(p.uuid, { dir: p.dir });
    if (!p.tool) return { messages: stored(all, p.session), used: contextUsed(all) };
    const agent = agentIdOf(all, p.tool);
    // a copy of a conversation does not have what its subagents said: the one that launched it does
    for (const uuid of agent ? [p.uuid, ...(p.before ?? [])] : []) {
      const said = await getSubagentMessages(uuid, agent!, { dir: p.dir }).catch(() => []);
      if (said.length) return { messages: stored(said, p.session, true), used: 0 };
    }
    return { messages: [], used: 0 };
  },
  // the conversation up to before a message, as another one: the one it was stays as it is
  'session.rewind': async (p) => {
    const all = await getSessionMessages(p.uuid, { dir: p.dir });
    const at = all.findIndex((m) => m.uuid === p.message);
    if (at < 0) throw new Error('Claude Code has no way back to that message: it read it in the middle of its work, or made the conversation shorter since. Choose another one');
    if (at === 0) return { uuid: randomUUID() };
    const { sessionId } = await forkSession(p.uuid, { dir: p.dir, upToMessageId: all[at - 1].uuid, ...(p.title ? { title: p.title } : {}) });
    return { uuid: sessionId };
  },
  'session.info': async (p) => (await getSessionInfo(p.uuid)) ?? null,
  'session.rename': async (p) => (await renameSession(p.uuid, p.title, { dir: p.dir }), true),
  'session.archive': async (p) => (await (p.archived ? archiveSession : unarchiveSession)(p.uuid), true),
  'sessions.list': (p) => listSessions({ ...(p.dir ? { dir: p.dir, includeWorktrees: false } : {}), limit: p.limit ?? 200 }),
  'task.stop': async (p) => (await session(p).stopTask(p.task), true),
  'task.output': async (p) => {
    const file = session(p).outputFile(p.task);
    if (!file) return { output: '', cursor: 0, size: 0 };
    const f = await open(file);
    try {
      const { size } = await f.stat();
      const from = Math.min(p.cursor ?? Math.max(0, size - (p.tail ?? 65_536)), size);
      const buf = Buffer.alloc(Math.min(size - from, 262_144));
      const { bytesRead } = await f.read(buf, 0, buf.length, from);
      return { output: buf.subarray(0, bytesRead).toString('utf8'), cursor: from + bytesRead, size };
    } finally {
      await f.close();
    }
  },
};

if (import.meta.main ?? process.argv[1] === fileURLToPath(import.meta.url)) {
  // stdout carries the protocol: whatever else is printed goes to stderr
  console.log = console.info = console.debug = console.error;
  process.on('unhandledRejection', (e) => console.error('unhandled:', (e as Error)?.message ?? e));
  createInterface({ input: process.stdin })
    .on('line', async (line) => {
      let r: Json;
      try {
        r = JSON.parse(line);
      } catch {
        return;
      }
      try {
        const m = methods[r.method];
        if (!m) throw new Error(`unknown method ${r.method}`);
        send({ id: r.id, result: (await m(r.params ?? {})) ?? null });
      } catch (e) {
        send({ id: r.id, error: (e as Error).message || String(e) });
      }
    })
    // nebula-core is gone: so are its agents
    .on('close', () => {
      for (const s of sessions.values()) s.close();
      setTimeout(() => process.exit(0), 300);
    });
}
