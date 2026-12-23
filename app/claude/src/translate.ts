// The SDK's messages told in the events the core already reads (core/src/timeline.rs): a session's text, reasoning, tool
// calls, steps and background work, so the window shows a Claude agent the way it shows an opencode one.
import type { SDKMessage, SessionMessage } from '@anthropic-ai/claude-agent-sdk';

export type Json = Record<string, any>;
export type Emit = (type: string, data: Json) => void;

/** A subagent's conversation: a session of its own, named after the tool call that launched it */
export const subSession = (session: string, toolUse: string) => `${session}.${toolUse}`;

/** A tool result's content as the core takes it: a list of text and file parts */
export function toolContent(content: unknown): Json[] {
  if (typeof content === 'string') return [{ type: 'text', text: content }];
  if (!Array.isArray(content)) return [];
  return content.map((c: Json) => (c.type === 'text' ? { type: 'text', text: c.text ?? '' } : { type: 'file', name: c.type === 'image' ? 'image' : (c.title ?? c.tool_name ?? c.type ?? 'file') }));
}

const LAUNCHERS = new Set(['Agent', 'Task']);

interface Block {
  kind: 'text' | 'reasoning' | 'tool' | 'other';
  /** its text, or a tool's input as far as it was written */
  text: string;
  started: number;
  /** the tool call it is */
  id?: string;
  /** when the window last heard how far the input is */
  told: number;
  shown: boolean;
  timer?: ReturnType<typeof setTimeout>;
}

/** Thinking shorter than this shows only if it has words */
const THINKING_MS = 600;
/** how often the window hears about a tool's input that is still being written */
const WRITING_MS = 400;

/** What a call will do, from an input still being written: its command, file, address or query */
export function partialTitle(json: string): string {
  const m = /"(?:command|file_path|path|url|query|pattern|description)"\s*:\s*"((?:[^"\\]|\\.)*)/.exec(json);
  if (!m) return '';
  try {
    return (JSON.parse(`"${m[1].replace(/\\u[0-9a-fA-F]{0,3}$/, '')}"`) as string).trimStart().split('\n')[0].slice(0, 160);
  } catch {
    return '';
  }
}

interface Open {
  message: string;
  /** what each block of the message being streamed is, and its text so far */
  blocks: Map<number, Block>;
}

/** Follows one session's messages. `session` is the id the core knows it by. */
export class Translator {
  private streams = new Map<string, Open>();
  /** what each shell call runs: a command left running is announced by its description alone */
  private commands = new Map<string, string>();
  /** messages whose text was streamed: their complete form adds nothing but the tools' input */
  private streamed = new Set<string>();
  private tools = new Set<string>();
  private jobs = new Map<string, Json>();
  private files = new Map<string, string>();
  private lastCost = 0;

  constructor(
    private session: string,
    private emit: Emit,
  ) {}

  private at(parent: string | null | undefined) {
    return parent ? subSession(this.session, parent) : this.session;
  }

  /** what is running in the background now */
  running(): Json[] {
    return [...this.jobs.values()].filter((j) => j.shown && j.info.status === 'running').map((j) => j.info);
  }

  outputFile(id: string): string | undefined {
    return this.files.get(id);
  }

  /** the process is gone: what it was running went with it */
  ended() {
    for (const s of [...this.streams.keys()]) this.cut(s);
    for (const j of this.jobs.values()) {
      if (j.info.status !== 'running') continue;
      j.info = { ...j.info, status: 'cancelled', time: { ...j.info.time, completed: Date.now() } };
      this.tellJob(j);
    }
  }

  private tellJob(j: Json) {
    if (j.shown) this.emit('experimental.job.updated', { info: j.info });
  }

  on(m: SDKMessage) {
    switch (m.type) {
      case 'stream_event':
        return this.stream(m.event as Json, this.at(m.parent_tool_use_id));
      case 'assistant':
        return this.assistant(m as Json, this.at(m.parent_tool_use_id));
      case 'user':
        return this.user(m as Json, this.at(m.parent_tool_use_id));
      case 'result':
        return this.result(m as Json);
      case 'system':
        return this.system(m as Json);
    }
  }

  private stream(e: Json, sessionID: string) {
    if (e.type === 'message_start') {
      this.cut(sessionID);
      this.streams.set(sessionID, { message: e.message.id, blocks: new Map() });
      this.streamed.add(e.message.id);
      return;
    }
    const open = this.streams.get(sessionID);
    if (!open) return;
    const base = { sessionID, assistantMessageID: open.message, ordinal: e.index };
    if (e.type === 'content_block_start') {
      const b = e.content_block as Json;
      const kind = b.type === 'text' ? 'text' : b.type === 'thinking' ? 'reasoning' : b.type === 'tool_use' ? 'tool' : 'other';
      const block: Block = { kind, text: '', started: Date.now(), id: b.id, told: Date.now(), shown: false };
      open.blocks.set(e.index, block);
      if (kind === 'tool') this.toolStart(sessionID, b.id, b.name);
      else if (kind === 'text') this.emit('session.text.started', base);
      else if (kind === 'reasoning') {
        // its words come at the end, all at once, or never: that it thinks is worth showing meanwhile
        block.timer = setTimeout(() => this.thinks(block, base), THINKING_MS);
        block.timer.unref?.();
      }
    } else if (e.type === 'content_block_delta') {
      const b = open.blocks.get(e.index);
      if (b?.kind === 'tool' && e.delta.type === 'input_json_delta') return this.writes(sessionID, b, e.delta.partial_json ?? '');
      const delta: string | undefined = e.delta.type === 'text_delta' ? e.delta.text : e.delta.type === 'thinking_delta' ? e.delta.thinking : undefined;
      if (!b || !delta || (b.kind !== 'text' && b.kind !== 'reasoning')) return;
      if (b.kind === 'reasoning') this.thinks(b, base);
      b.text += delta;
      this.emit(`session.${b.kind}.delta`, { ...base, delta });
    } else if (e.type === 'content_block_stop') {
      const b = open.blocks.get(e.index);
      if (b) clearTimeout(b.timer);
      if (b && (b.kind === 'text' || (b.kind === 'reasoning' && b.shown))) this.emit(`session.${b.kind}.ended`, { ...base, text: b.text, started: b.started });
      open.blocks.delete(e.index);
    } else if (e.type === 'message_stop') {
      this.cut(sessionID);
    }
  }

  private thinks(b: Block, base: Json) {
    clearTimeout(b.timer);
    if (b.shown) return;
    b.shown = true;
    this.emit('session.reasoning.started', { ...base, started: b.started });
  }

  /** A long input (a whole file, say) takes a minute to write: what it is for, and how much there is of it */
  private writes(sessionID: string, b: Block, more: string) {
    b.text += more;
    if (Date.now() - b.told < WRITING_MS) return;
    b.told = Date.now();
    this.emit('session.tool.input.progress', { sessionID, id: b.id, title: partialTitle(b.text), size: b.text.length });
  }

  /** The message being streamed is over, whole or not: nothing of it goes on */
  private cut(sessionID: string) {
    const open = this.streams.get(sessionID);
    this.streams.delete(sessionID);
    for (const [index, b] of open?.blocks ?? []) {
      clearTimeout(b.timer);
      if (b.kind === 'reasoning' && b.shown) this.emit('session.reasoning.ended', { sessionID, assistantMessageID: open!.message, ordinal: index, text: b.text, started: b.started });
    }
  }

  private toolStart(sessionID: string, id: string, name: string) {
    if (this.tools.has(id)) return;
    this.tools.add(id);
    this.emit('session.tool.input.started', { sessionID, id, name });
  }

  private assistant(m: Json, sessionID: string) {
    const msg = m.message as Json;
    const seen = this.streamed.has(msg.id);
    for (const [n, c] of ((msg.content ?? []) as Json[]).entries()) {
      if (c.type === 'tool_use') {
        this.toolStart(sessionID, c.id, c.name);
        if (typeof c.input?.command === 'string') this.commands.set(c.id, c.input.command);
        this.emit('session.tool.called', { sessionID, id: c.id, input: c.input, ...(LAUNCHERS.has(c.name) ? { child: subSession(this.session, c.id) } : {}) });
      } else if (!seen && (c.type === 'text' || c.type === 'thinking')) {
        const text = c.text ?? c.thinking ?? '';
        // each block of one message comes in a message of its own: the uuid tells them apart
        if (text) this.emit(`session.${c.type === 'text' ? 'text' : 'reasoning'}.ended`, { sessionID, assistantMessageID: m.uuid, ordinal: n, text });
      }
    }
  }

  private user(m: Json, sessionID: string) {
    const content = m.message?.content;
    if (!Array.isArray(content)) return;
    for (const c of content as Json[]) {
      if (c.type !== 'tool_result') continue;
      const parts = toolContent(c.content);
      // where a command left running writes what it prints
      const bg = /with ID: (\S+?)\. Output is being written to: (.+?\.output)/.exec(parts[0]?.text ?? '');
      if (bg) this.files.set(bg[1], bg[2]);
      const message = parts.map((p) => p.text ?? '').join('\n');
      this.emit(c.is_error ? 'session.tool.failed' : 'session.tool.success', { sessionID, id: c.tool_use_id, content: parts, ...(c.is_error ? { error: { message } } : {}) });
    }
  }

  private result(m: Json) {
    const sessionID = this.session;
    for (const s of [...this.streams.keys()]) this.cut(s);
    const u = (m.usage ?? {}) as Json;
    // the total is the process's: the core adds up what each turn cost
    const total = m.total_cost_usd ?? this.lastCost;
    const cost = Math.max(0, total - this.lastCost);
    this.lastCost = total;
    this.emit('session.step.ended', { sessionID, cost, tokens: { input: (u.input_tokens ?? 0) + (u.cache_creation_input_tokens ?? 0), output: u.output_tokens ?? 0 } });
  }

  private system(m: Json) {
    const sessionID = this.session;
    if (m.subtype === 'compact_boundary') return this.emit('session.compaction.ended', { sessionID });
    if (m.subtype === 'task_started') {
      if (m.ambient || m.skip_transcript) return;
      const agent = m.task_type === 'local_agent';
      const parent = m.parent_task_id ? this.jobs.get(m.parent_task_id)?.info.childSessionID : undefined;
      const info: Json = {
        id: m.task_id,
        kind: agent ? 'subagent' : m.task_type === 'local_bash' ? 'shell' : (m.task_type ?? 'task'),
        sessionID: parent ?? sessionID,
        title: m.description,
        description: m.description,
        status: 'running',
        time: { started: Date.now() },
      };
      if (agent) {
        info.childSessionID = subSession(sessionID, m.tool_use_id ?? m.task_id);
        info.agent = m.subagent_type ?? '';
      } else {
        info.shellID = m.task_id;
        info.command = this.commands.get(m.tool_use_id) ?? m.prompt ?? m.description;
      }
      // a command its agent waits for is a tool call like any other: only one left running is background work
      const job: Json = { info, shown: agent || m.is_backgrounded !== false };
      this.jobs.set(m.task_id, job);
      return this.tellJob(job);
    }
    const job = this.jobs.get(m.task_id);
    if (!job) return;
    if (m.subtype === 'task_updated') {
      const p = m.patch as Json;
      if (p.is_backgrounded) job.shown = true;
      if (p.description) job.info.title = p.description;
      this.finish(job, p.status, p.end_time);
      this.tellJob(job);
    } else if (m.subtype === 'task_notification') {
      if (m.output_file) this.files.set(m.task_id, m.output_file);
      this.finish(job, m.status);
      this.tellJob(job);
    }
  }

  private finish(job: Json, status?: string, at?: number) {
    const now = { completed: 'completed', stopped: 'cancelled', killed: 'cancelled', failed: job.info.kind === 'subagent' ? 'failed' : 'error' }[status ?? ''];
    if (!now) return;
    job.info = { ...job.info, status: now, time: { ...job.info.time, completed: job.info.time.completed ?? at ?? Date.now() } };
  }
}

/** What Claude Code writes into the conversation for itself, which nobody said */
const NOTE = /^<context from="nebula">\n([\s\S]*)\n<\/context>$/;
const INTERNAL = /^\s*<(local-command-|command-(name|message|args)>|system-reminder>|task-notification>|bash-(input|stdout|stderr)>)/;

/** A session's stored messages in the shape of opencode's, for Timeline::from_messages */
export function stored(messages: SessionMessage[], session: string, subagent = false): Json[] {
  const out: Json[] = [];
  const calls = new Map<string, Json>();
  for (const m of messages as (SessionMessage & { timestamp?: string; isMeta?: boolean })[]) {
    if (m.parent_tool_use_id && !subagent) continue;
    const msg = m.message as Json | undefined;
    const created = m.timestamp ? Date.parse(m.timestamp) : undefined;
    const time = created ? { created } : {};
    if (m.type === 'user') {
      const parts: Json[] = typeof msg?.content === 'string' ? [{ type: 'text', text: msg.content }] : (msg?.content ?? []);
      for (const c of parts.filter((c) => c.type === 'tool_result')) {
        const call = calls.get(c.tool_use_id);
        if (!call) continue;
        const content = toolContent(c.content);
        call.state = { ...call.state, status: c.is_error ? 'error' : 'completed', content, ...(c.is_error ? { error: { message: content.map((p) => p.text ?? '').join('\n') } } : {}) };
        if (created) call.time.completed = created;
      }
      const words = parts.filter((c) => c.type === 'text' && !INTERNAL.test(c.text ?? '')).map((c) => String(c.text));
      // what nebula put before the message is not what the person said
      const notes = words.map((t) => NOTE.exec(t)?.[1]).filter((t) => t !== undefined);
      const text = words.filter((t) => !NOTE.test(t)).join('\n');
      if (!m.isMeta && notes.length) out.push({ id: `${m.uuid}-context`, type: 'synthetic', text: notes.join('\n\n'), time });
      const files = parts.filter((c) => c.type === 'image' && c.source?.type === 'base64').map((c) => ({ name: 'image', mime: c.source.media_type, data: c.source.data }));
      if (!m.isMeta && (text.trim() || files.length)) out.push({ id: m.uuid, type: 'user', text, files, time });
    } else if (m.type === 'assistant') {
      const content: Json[] = [];
      for (const c of (msg?.content ?? []) as Json[]) {
        if (c.type === 'text') content.push({ type: 'text', text: c.text });
        else if (c.type === 'thinking' && c.thinking) content.push({ type: 'reasoning', text: c.thinking });
        else if (c.type === 'tool_use') {
          const call: Json = { type: 'tool', id: c.id, name: c.name, time: { ...time }, state: { status: 'error', input: c.input, error: { message: 'It has no result: the session ended first' } }, ...(LAUNCHERS.has(c.name) ? { child: subSession(session, c.id) } : {}) };
          calls.set(c.id, call);
          content.push(call);
        }
      }
      if (content.length) out.push({ id: m.uuid, type: 'assistant', content, time });
    }
  }
  // an answered call keeps no trace of the error it started with
  for (const c of calls.values()) if (c.state.status === 'completed') delete c.state.error;
  return out;
}

/** How much of the context the last answer used, as its request counted it */
export function contextUsed(messages: SessionMessage[]): number {
  for (const m of [...messages].reverse()) {
    const u = m.type === 'assistant' && !m.parent_tool_use_id ? (m.message as Json)?.usage : undefined;
    if (u) return (u.input_tokens ?? 0) + (u.cache_read_input_tokens ?? 0) + (u.cache_creation_input_tokens ?? 0) + (u.output_tokens ?? 0);
  }
  return 0;
}

/** The id Claude Code gave the subagent a tool call launched: its result names it */
export function agentIdOf(messages: SessionMessage[], toolUse: string): string | undefined {
  for (const m of messages) {
    const content = (m.message as Json)?.content;
    if (m.type !== 'user' || !Array.isArray(content)) continue;
    const r = content.find((c: Json) => c.type === 'tool_result' && c.tool_use_id === toolUse);
    if (r) return /agentId: (\w+)/.exec(toolContent(r.content).map((p) => p.text ?? '').join('\n'))?.[1];
  }
}
