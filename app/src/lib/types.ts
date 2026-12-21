// What the core sends, as the UI reads it (core/src: state.rs, timeline.rs, catalog.rs, playbooks.rs)

export type LiveState = 'trying' | 'ok' | 'failed' | 'blocked' | 'note' | 'open';

export interface Live {
  text: string;
  state: LiveState;
  time: number;
  source: 'agent' | 'summary' | string;
}

export interface Step {
  text: string;
  state: 'todo' | 'now' | 'done' | 'blocked';
  note?: string;
}

export interface PlaybookRun {
  id: string;
  name: string;
  steps: Step[];
  started: number;
}

export interface Permission {
  id: string;
  sessionID: string;
  action: string;
  resources?: string[];
  message?: string;
}

export interface Activity {
  state: 'idle' | 'working' | 'waiting' | 'stopped' | 'error';
  since: number;
  permission?: Permission;
  /** waiting because its last answer asked the examiner something */
  question?: boolean;
  error?: string;
  cost: number;
  tokens: number;
  steps: number;
  stepStarted?: number;
  firstTokenMs?: number;
}

export interface ModelRef {
  id: string;
  providerID: string;
  variant?: string;
}

export interface Agent {
  session: string;
  letter: string;
  name: string;
  goal: string;
  color: number;
  created: number;
  skills: string[];
  summary: string;
  summaryAt: number;
  live: Live[];
  playbook: PlaybookRun | null;
  archived: boolean;
  activity: Activity;
  model: ModelRef | null;
}

export type ItemKind = 'user' | 'text' | 'reasoning' | 'tool' | 'context' | 'skill' | 'shell' | 'error' | 'notice';

export interface Item {
  id: string;
  kind: ItemKind;
  time: number;
  text?: string;
  name?: string;
  status?: string;
  title?: string;
  input?: unknown;
  output?: string;
  error?: string;
  streaming?: boolean;
  ended?: number;
}

export type Change = { op: 'upsert'; item: Item } | { op: 'append'; id: string; text: string };

export interface Entry {
  kind: string;
  key: string;
  fields: Record<string, unknown>;
  by: string;
  created: number;
  updated: number;
  revision: number;
}

export interface Playbook {
  id: string;
  name: string;
  description: string;
  body: string;
  steps: string[];
  origin: string;
  danger: boolean;
}

export interface Model {
  id: string;
  providerID: string;
  name: string;
  free?: boolean;
  context?: number;
}

export interface Skill {
  id: string;
  name: string;
  description?: string;
}

export interface Workspace {
  dir: string;
  name: string;
  server: { version: string; url: string; status: string };
  agents: Agent[];
  catalog: Entry[];
  seen: Record<string, number>;
  kinds: { kind: string; help: string }[];
  playbooks: Playbook[];
  skills: Skill[];
  models: Model[];
  defaultModel: (ModelRef & { modelID?: string; name?: string }) | null;
}

export interface Launch {
  mode: 'spawn' | 'attach';
  command?: string[];
  env?: [string, string][];
  url?: string;
  password?: string;
}

export interface Settings {
  opencode: Launch;
  summaries: boolean;
  recent: string[];
  theme: 'dark' | 'light' | 'system';
  defaultModel: string;
}

export interface Snapshot {
  settings: Settings;
  workspace: Workspace | null;
  version: string;
  palette: number;
}

export interface DiffFile {
  file: string;
  patch: string;
  additions: number;
  deletions: number;
  status: 'added' | 'deleted' | 'modified';
  hash: string;
  reviewed: boolean;
}

export type CoreEvent =
  | { type: 'agent'; agent: Agent }
  | { type: 'agent.removed'; session: string }
  | { type: 'timeline'; session: string; changes: Change[] }
  | { type: 'timeline.reset'; session: string }
  | { type: 'catalog'; entries: Entry[]; seen: Record<string, number> }
  | { type: 'server'; status: string; error?: string | null }
  | { type: 'workspace'; snapshot: Snapshot }
  | { type: 'lists'; snapshot: Snapshot }
  | { type: 'review'; session: string }
  | { type: 'toast'; level: 'info' | 'ok' | 'warn' | 'error'; text: string }
  | { type: 'resync'; missed: number };
