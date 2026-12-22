import { describe, expect, it } from 'vitest';
import { COLUMNS, inColumn, stageWord, steps } from './board';
import type { Task } from './types';

const task = (x: Partial<Task>) => ({ number: 1, title: '', runs: [], paused: false, updated: 0, outcome: '', verdict: null, ...x }) as Task;

describe('the board', () => {
  it('has one column for every state of a task', () => {
    for (const stage of ['draft', 'ready', 'implementing', 'checks', 'review', 'yours', 'blocked', 'done'] as const)
      for (const paused of [false, true]) expect(COLUMNS.filter((c) => c.has(task({ stage, paused })))).toHaveLength(1);
  });
  it('lists what starts next first, and elsewhere what changed last', () => {
    const list = [task({ number: 1, stage: 'ready', updated: 2 }), task({ number: 2, stage: 'ready', updated: 1 }), task({ number: 3, stage: 'done', updated: 1 }), task({ number: 4, stage: 'done', updated: 5 })];
    expect(inColumn(COLUMNS[1], list).map((t) => t.number)).toEqual([2, 1]);
    expect(inColumn(COLUMNS[4], list).map((t) => t.number)).toEqual([4, 3]);
  });
  it('says where a task stopped', () => {
    const at = (t: Task) => steps(t).map((s) => s.state).join(' ');
    expect(at(task({ stage: 'checks' }))).toBe('done now ahead ahead');
    expect(at(task({ stage: 'review', paused: true }))).toBe('done done stopped ahead');
    expect(at(task({ stage: 'blocked', runs: [{ name: 'Tests', command: '', state: 'failed', ms: 1, shots: [], output: '' }] }))).toBe('done failed ahead ahead');
    expect(at(task({ stage: 'blocked', verdict: { approved: false, summary: '', findings: [], criteria: [] } }))).toBe('done done failed ahead');
    expect(stageWord(task({ stage: 'done', outcome: 'merged' }))).toBe('Merged');
  });
});
