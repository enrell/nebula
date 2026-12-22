import { describe, expect, it } from 'vitest';
import { opening, todosOf, turnsOf } from './turns';
import type { Item } from './types';

const tool = (id: string, name: string, input: unknown, more: Partial<Item> = {}): Item => ({ id, kind: 'tool', time: 20, name, input, status: 'completed', ...more });

describe('the conversation in short', () => {
  it('tells each request with what it took and how it was answered', () => {
    const items: Item[] = [
      { id: 'c', kind: 'context', time: 1, text: 'from B' },
      { id: 'u1', kind: 'user', time: 10, text: 'Fix the total' },
      { id: 't0', kind: 'text', time: 11, text: 'Looking.' },
      tool('t1', 'Bash', { command: 'npm test' }, { status: 'error', ended: 30 }),
      tool('t2', 'Edit', { file_path: '/a.ts' }, { ended: 40 }),
      tool('t3', 'edit', { filePath: '/a.ts' }, { ended: 41 }),
      tool('t4', 'Write', { file_path: '/b.ts' }, { status: 'error' }),
      { id: 't5', kind: 'text', time: 50, ended: 55, text: '## Done\n\n**Fixed** the `total` in [a.ts](/a.ts).\n\nMore.' },
      { id: 'u2', kind: 'user', time: 60, text: '', files: [{ name: 'shot.png' }] },
    ];
    expect(turnsOf(items)).toEqual([
      { id: 'u1', asked: 'Fix the total', at: 10, ended: 55, steps: 4, files: ['/a.ts'], failed: 2, said: 'Fixed the total in a.ts.', error: false },
      { id: 'u2', asked: 'shot.png', at: 60, ended: 60, steps: 0, files: [], failed: 0, said: '', error: false },
    ]);
  });
  it('cuts a long opening', () => expect(opening('a'.repeat(400), 10)).toBe('aaaaaaaaa…'));
  it('reads the agent’s own list, as any engine keeps it', () => {
    const at = (s: string) => ({ todos: [{ content: 'Read', status: 'completed' }, { content: 'Write', status: s }, { content: 'No', status: 'cancelled' }] });
    expect(todosOf([tool('1', 'todowrite', at('pending')), tool('2', 'TodoWrite', at('in_progress'))])).toEqual([{ text: 'Read', state: 'done' }, { text: 'Write', state: 'now' }]);
    const tasks = [
      tool('1', 'TaskCreate', { subject: 'One' }, { output: 'Task #1 created successfully: One' }),
      tool('2', 'TaskCreate', { subject: 'Two' }, { output: 'Task #2 created successfully: Two' }),
      tool('3', 'TaskUpdate', { taskId: '1', status: 'completed' }),
      tool('4', 'TaskUpdate', { taskId: '2', status: 'deleted' }),
    ];
    expect(todosOf(tasks)).toEqual([{ text: 'One', state: 'done' }]);
  });
});
