// The task board: its columns, and the words for where a task is
import type { Agent, Stage, Task } from './types';

export interface Column {
  id: 'draft' | 'ready' | 'work' | 'yours' | 'done';
  label: string;
  /** what an empty one says */
  empty: string;
  has: (t: Task) => boolean;
}

/** in a game, who makes a task: the kind it has ('' is code), and the role that does it */
export const KINDS = [
  { id: '', role: 'implement', label: 'Code' },
  { id: 'design', role: 'design', label: 'Design' },
  { id: 'art', role: 'art', label: 'Art and sound' },
] as const;
export const kindOf = (t: Pick<Task, 'kind'>) => KINDS.find((k) => k.id === t.kind) ?? KINDS[0];

export const active = (s: Stage) => s === 'implementing' || s === 'checks' || s === 'review';

export const COLUMNS: Column[] = [
  { id: 'draft', label: 'Draft', empty: 'Say what should change, above.', has: (t) => t.stage === 'draft' },
  { id: 'ready', label: 'Ready', empty: 'Tasks you approved wait here for a free place.', has: (t) => t.stage === 'ready' },
  { id: 'work', label: 'At work', empty: 'Implemented, checked and reviewed here.', has: (t) => active(t.stage) && !t.paused },
  { id: 'yours', label: 'Your turn', empty: 'What needs you comes here.', has: (t) => t.stage === 'yours' || t.stage === 'blocked' || (active(t.stage) && t.paused) },
  { id: 'done', label: 'Done', empty: 'Nothing finished yet.', has: (t) => t.stage === 'done' },
];

/** a column's tasks: what was touched last comes first, except where the order is the one they start in */
export function inColumn(c: Column, tasks: Task[]): Task[] {
  const list = tasks.filter(c.has);
  return c.id === 'ready' ? list.sort((a, b) => a.updated - b.updated) : list.sort((a, b) => b.updated - a.updated);
}

export function stageWord(t: Task): string {
  if (active(t.stage) && t.paused) return 'Stopped';
  if (t.stage === 'done') return { '': 'Done', merged: 'Merged', request: 'Pull request', kept: 'Branch kept' }[t.outcome];
  return { draft: 'Draft', ready: 'Ready', implementing: 'Implementing', checks: 'Checks', review: 'Review', yours: 'Your turn', blocked: 'Blocked', done: 'Done' }[t.stage];
}

export type StepState = 'done' | 'now' | 'stopped' | 'failed' | 'ahead';

/** the four steps of a started task, and how each one stands */
export function steps(t: Task): { label: string; state: StepState }[] {
  const labels = ['Implementing', 'Checks', 'Review', 'You'];
  const at = { draft: -1, ready: -1, implementing: 0, checks: 1, review: 2, yours: 3, blocked: blockedAt(t), done: 4 }[t.stage];
  return labels.map((label, i) => ({ label, state: i < at ? 'done' : i > at ? 'ahead' : t.stage === 'blocked' ? 'failed' : t.paused ? 'stopped' : 'now' }));
}

function blockedAt(t: Task): number {
  if (t.verdict && !t.verdict.approved && !t.runs.some((r) => r.state === 'failed')) return 2;
  if (t.runs.some((r) => r.state === 'failed') && t.runs[0]?.name !== 'Setup') return 1;
  return 0;
}

/** the task's agent that is at work now, or waits for the person */
export function agentAt(t: Task, agents: Agent[]): Agent | undefined {
  const session = t.stage === 'draft' ? t.planner : t.stage === 'review' ? t.reviewer : t.implementer;
  return session ? agents.find((a) => a.session === session) : undefined;
}
