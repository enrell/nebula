// The four kinds of work: what the window shows and calls things in each
import type { Tool } from './app.svelte';
import type { WorkMode } from './types';

export interface ModeInfo {
  id: WorkMode;
  label: string;
  icon: string;
  /** what the sidebar lists: "Projects", "New project", "Recent projects" */
  many: string;
  one: string;
  /** an agent, as this mode calls it */
  agent: string;
  heading: string;
  placeholder: string;
  tools: Tool[];
  /** Ctrl+1..5: the conversation, then these */
  keys: (Tool | 'agents' | 'board')[];
  /** what the right panel starts with, and whether it starts open */
  panel: { open: boolean; tab: Tool };
  codeReview: boolean;
  /** a task board, whose tasks agents plan, implement and review */
  board: boolean;
}

const WORK: Tool[] = ['live', 'review', 'files', 'terminal', 'browser', 'subagents', 'chat', 'prs'];

export const MODE_INFO: ModeInfo[] = [
  {
    id: 'code', label: 'Code', icon: 'code', many: 'Projects', one: 'project', agent: 'agent',
    heading: 'What should we build?', placeholder: 'Describe a change, a bug or a question about the code',
    tools: WORK, keys: ['agents', 'board', 'files', 'terminal', 'review'], panel: { open: true, tab: 'live' }, codeReview: true, board: true,
  },
  {
    id: 'investigation', label: 'Investigation', icon: 'search', many: 'Investigations', one: 'investigation', agent: 'agent',
    heading: 'What should we work on?', placeholder: 'Describe a task or ask a question',
    tools: ['live', 'case', 'requests', 'tests', 'review', 'subagents', 'files', 'terminal', 'browser', 'chat', 'prs'],
    keys: ['agents', 'case', 'requests', 'tests', 'review'], panel: { open: true, tab: 'live' }, codeReview: true, board: false,
  },
  {
    id: 'general', label: 'General', icon: 'chat', many: 'Conversations', one: 'conversation', agent: 'conversation',
    heading: 'What do you need?', placeholder: 'Ask, study, research, write or make something',
    tools: ['files', 'browser', 'chat', 'subagents', 'terminal'], keys: ['agents', 'files', 'browser', 'chat', 'terminal'], panel: { open: false, tab: 'files' }, codeReview: false, board: false,
  },
  {
    id: 'games', label: 'Games', icon: 'game', many: 'Games', one: 'game', agent: 'agent',
    heading: 'What are we making?', placeholder: 'Describe a mechanic, a level, an asset or a bug',
    tools: WORK, keys: ['agents', 'board', 'files', 'terminal', 'review'], panel: { open: true, tab: 'live' }, codeReview: true, board: true,
  },
];

export const modeInfo = (id: WorkMode) => MODE_INFO.find((m) => m.id === id) ?? MODE_INFO[1];
