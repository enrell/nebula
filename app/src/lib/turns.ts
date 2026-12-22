// The conversation in short, for the Overview: each thing the person asked, with what it took and how the answer
// opens, and the agent's own to-do list. All of it is read from what already happened: no model is asked.
import { commandLine } from './format';
import type { Item } from './types';

export interface Turn {
  /** the message's item, to go to it */
  id: string;
  asked: string;
  at: number;
  /** when the last thing of it ended */
  ended: number;
  steps: number;
  /** the files it wrote, each once */
  files: string[];
  failed: number;
  /** how its last answer opens */
  said: string;
  error: boolean;
}

export interface Todo {
  text: string;
  state: 'todo' | 'now' | 'done';
}

const WRITES = new Set(['write', 'edit', 'multiedit', 'notebookedit', 'patch']);
const base = (name = '') => name.split('__').pop()!.toLowerCase().replace(/^apply_/, '');

/** the first line that says something, without its Markdown */
export function opening(text: string, max = 180): string {
  const line = text.split('\n').find((l) => l.trim() && !/^\s*(```|#|\||---)/.test(l)) ?? '';
  const plain = line.trim().replace(/^([-*>]|\d+\.)\s+/, '').replace(/\[([^\]]+)\]\([^)]*\)/g, '$1').replace(/\*\*|`/g, '');
  return plain.length > max ? `${plain.slice(0, max - 1).trimEnd()}…` : plain;
}

export function turnsOf(items: Item[]): Turn[] {
  const out: Turn[] = [];
  let last: Item | undefined;
  const close = () => {
    const t = out.at(-1);
    if (t && last) t.said = opening(last.text ?? '');
    last = undefined;
  };
  for (const it of items) {
    if (it.kind === 'user') {
      close();
      const files = it.files?.map((f) => f.name).join(', ') ?? '';
      out.push({ id: it.id, asked: it.text?.trim() || files, at: it.time, ended: it.time, steps: 0, files: [], failed: 0, said: '', error: false });
      continue;
    }
    const t = out.at(-1);
    if (!t) continue;
    t.ended = Math.max(t.ended, it.ended ?? it.time ?? 0);
    if (it.kind === 'text' && it.text?.trim()) last = it;
    else if (it.kind === 'error') t.error = true;
    else if (it.kind === 'tool' || it.kind === 'shell') {
      t.steps++;
      if (it.status === 'error') t.failed++;
      const input = (it.input ?? {}) as Record<string, unknown>;
      const path = input.file_path ?? input.filePath ?? input.notebook_path ?? input.path;
      if (it.kind === 'tool' && it.status === 'completed' && WRITES.has(base(it.name)) && typeof path === 'string' && !t.files.includes(path)) t.files.push(path);
    }
  }
  close();
  return out;
}

const STATE: Record<string, Todo['state']> = { completed: 'done', in_progress: 'now' };

/** the agent's own list, as it last wrote it: all at once (TodoWrite), or a task at a time (TaskCreate, TaskUpdate) */
export function todosOf(items: Item[]): Todo[] {
  let list: Todo[] = [];
  const tasks = new Map<string, Todo>();
  for (const it of items) {
    if (it.kind !== 'tool' || it.status === 'error') continue;
    const input = (it.input ?? {}) as Record<string, any>;
    switch (base(it.name)) {
      case 'todowrite':
        if (Array.isArray(input.todos)) list = input.todos.filter((t) => t?.content && t.status !== 'cancelled').map((t) => ({ text: String(t.content), state: STATE[t.status] ?? 'todo' }));
        break;
      case 'taskcreate': {
        const id = /#(\d+)/.exec(it.output ?? '')?.[1];
        if (id && input.subject) tasks.set(id, { text: String(input.subject), state: 'todo' });
        break;
      }
      case 'taskupdate': {
        const t = tasks.get(String(input.taskId));
        if (!t) break;
        if (input.status === 'deleted') tasks.delete(String(input.taskId));
        else if (input.status) t.state = STATE[input.status] ?? 'todo';
        if (input.subject) t.text = String(input.subject);
      }
    }
  }
  return tasks.size ? [...tasks.values()] : list;
}

/** what the agent set out to do last, in a line */
export const doingLine = (doing?: string) => (doing ? commandLine(doing) : '');
