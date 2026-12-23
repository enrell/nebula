// What the core sends, as the UI reads it (core/src: state.rs, timeline.rs, catalog.rs, playbooks.rs)
import type { Edit } from './markup';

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
  /** it can be allowed for the rest of the conversation (undefined: opencode, which always can) */
  always?: boolean;
  /** a question with options instead of a permission; `form`: opencode's, answered field by field */
  questions?: Question[];
  form?: boolean;
  /** a plan to approve before the agent works on it */
  plan?: string;
}

export interface Question {
  question: string;
  header?: string;
  description?: string | null;
  multiSelect?: boolean;
  options: { label: string; description?: string; value?: string | boolean }[];
  /** the field of the form it fills */
  key?: string;
  type?: string;
  /** an answer of one's own is taken too (undefined: yes) */
  custom?: boolean;
  /** answered on a page of its own */
  url?: string | null;
}

/** how full an agent's context is, and what fills it */
export interface ContextUse {
  total: number;
  max: number | null;
  percentage: number | null;
  categories: { name: string; tokens: number; kind: string }[];
}

/** the engine an agent runs on */
export type EngineId = 'opencode' | 'claude' | 'antigravity';

/** what an agent of Claude or Antigravity may do without asking */
export type Mode = 'default' | 'acceptEdits' | 'plan' | 'auto' | 'bypassPermissions';

export interface Limit {
  utilization?: number;
  resetsAt?: number;
  status?: string;
}

/** the Claude Code, or the Antigravity, of this machine */
export interface EngineState {
  status: 'off' | 'starting' | 'ready' | 'signed-out' | 'failed';
  error?: string | null;
  plan?: string | null;
  /** its version is not of the kind nebula was made for */
  note?: string | null;
  limits?: ({ rateLimitType?: string; unifiedWindows?: Record<string, Limit> } & Limit) | null;
}

export interface Activity {
  state: 'idle' | 'working' | 'waiting' | 'stopped' | 'error';
  since: number;
  permission?: Permission;
  /** waiting because its last answer asked the examiner something */
  question?: boolean;
  error?: string;
  /** the last thing it set out to do in this turn, in a line */
  doing?: string;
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
  /** its side chat's session, once it has one */
  side?: string | null;
  letter: string;
  name: string;
  goal: string;
  color: number;
  created: number;
  skills: string[];
  summary: string;
  summaryAt: number;
  playbook: PlaybookRun | null;
  archived: boolean;
  activity: Activity;
  model: ModelRef | null;
  engine: EngineId;
  /** a Claude or Antigravity agent's: what it may do without asking */
  mode?: Mode;
  context?: ContextUse | null;
  /** the subagents it launched (opencode's child sessions), at any depth, oldest first */
  subagents: Sub[];
  /** what it (or one of its subagents) left running in the background, oldest first */
  jobs?: Job[];
  /** the board's task it works on, and as what (plan, implement, art, review) */
  task?: number;
  role?: string;
  /** the worktree it works in, when it is not the workspace */
  dir?: string;
  /** it went back to before a message, and none was sent since: that can be undone */
  rewound?: object | null;
}

/** a file that goes back with a conversation; `other`: somebody else may have changed it too */
export interface BackFile {
  path: string;
  how: 'restore' | 'remove' | 'bring back';
  other: boolean;
}

/** what going back to before a message does to the files */
export interface BackPlan {
  /** false when the folder was not looked at when the message was sent */
  known: boolean;
  why: string | null;
  late: boolean;
  files: BackFile[];
  /** changed, and not kept */
  aside: string[];
}

export type Stage = 'draft' | 'ready' | 'implementing' | 'checks' | 'review' | 'yours' | 'done' | 'blocked';

/** who does a role of the board: provider/model ('' = the default) and effort */
export interface Role {
  model: string;
  variant: string;
  mode?: string;
}

export interface Gate {
  name: string;
  command: string;
}

export interface GateRun extends Gate {
  state: 'waiting' | 'running' | 'passed' | 'failed' | 'stopped';
  ms: number;
  output: string;
  /** what it captured, by its path in the project: images, then a sound */
  shots: string[];
}

/** an image, a video, a sound or a 3D model of the workspace (core/src/media.rs) */
export interface MediaFile {
  path: string;
  rel: string;
  kind: 'image' | 'video' | 'audio' | 'model';
  mime: string;
  size: number;
  time: number;
}

export interface Finding {
  severity: 'must' | 'should' | 'nit';
  file: string;
  line: number | null;
  text: string;
}

export interface Verdict {
  approved: boolean;
  summary: string;
  findings: Finding[];
  criteria: { met: boolean; note: string }[];
}

/** a task of the board (core/src/board.rs) */
export interface Task {
  number: number;
  title: string;
  goal: string;
  plan: string;
  criteria: string[];
  files: string[];
  risks: string;
  kind: string;
  stage: Stage;
  created: number;
  updated: number;
  roles: Record<string, Role>;
  paused: boolean;
  doing: string;
  round: number;
  base: string;
  branch: string;
  worktree: string;
  planner: string;
  implementer: string;
  reviewer: string;
  runs: GateRun[];
  verdict: Verdict | null;
  report: string;
  verify: string;
  message: string;
  outcome: '' | 'merged' | 'request' | 'kept';
  url: string;
  history: { time: number; kind: string; text: string }[];
}

export interface BoardConfig {
  confirmed: boolean;
  setup: string;
  gates: Gate[];
  copy: string[];
  base: string;
  /** what opens it for the person to try */
  play: string;
}

export interface Board {
  config: BoardConfig;
  tasks: Task[];
  /** open now for the person to try: tasks' numbers, 0 the project itself */
  playing: number[];
}

export interface BoardCounts {
  yours: number;
  blocked: number;
  working: number;
}

export interface BoardSettings {
  parallel: number;
  rounds: number;
  roles: Record<string, Role>;
}

/** a background job of opencode's: a shell command, mostly */
export interface Job {
  id: string;
  kind: 'shell' | 'image' | 'video' | 'codemode' | string;
  sessionID: string;
  /** ended: it is over, and nobody can say when or how (its opencode died with it) */
  status: 'running' | 'completed' | 'error' | 'cancelled' | 'ended';
  /** another opencode runs it, not nebula's: its output is not readable here */
  elsewhere?: boolean;
  title?: string;
  command?: string;
  shellID?: string;
  time: { started: number; completed?: number };
}

/** an opencode session, to resume as an agent (sessions.browse) */
export interface SessionRow {
  id: string;
  engine?: string;
  title: string;
  directory: string;
  /** in the open workspace's folder */
  here: boolean;
  updated: number | null;
  /** its letter when it already is an agent here */
  agent: string | null;
  archived: boolean;
}

export interface Sub {
  session: string;
  parent: string;
  title: string;
  /** the kind of agent opencode ran it as: General, Explore… */
  agent: string;
  description: string;
  status: 'running' | 'completed' | 'failed' | 'cancelled' | string;
  started: number;
  completed?: number | null;
  activity: Activity;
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
  /** a subagent call: the session it started */
  child?: string;
  /** what came with a message */
  files?: SentFile[];
}

export interface SentFile {
  name: string;
  mime?: string;
  uri?: string;
  /** a data: address, for one small enough to show */
  image?: string;
  /** what the person wrote about it */
  comment?: string;
}

/** a file going with the next message: one of the workspace's by its path, or one from this machine (an image pasted
 *  or dropped) as a data: URL */
export interface Attachment {
  name: string;
  path?: string;
  data?: string;
  mime?: string;
  /** what the agent should look at in it */
  comment?: string;
  /** an image's marks and crop, over what it was: `data` is what they made of it */
  edit?: Edit;
}

/** one of opencode's commands, for the composer's / menu */
export interface Command {
  name: string;
  description?: string;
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
  context?: number | null;
  /** the most it writes in one answer */
  output?: number | null;
  description?: string;
  /** a previous version, listed after the others */
  older?: boolean;
  /** it reads images (null: the model does not say) */
  image?: boolean | null;
  /** it calls tools (null: the model does not say); an agent is of little use without them */
  tools?: boolean | null;
  /** dollars per million tokens (absent: the plan pays, or nobody says) */
  cost?: { input?: number; output?: number; cacheRead?: number } | null;
  /** its efforts (opencode's variants: low, high, max…) */
  variants?: string[];
}

export interface Skill {
  id: string;
  name: string;
  description?: string;
}

export interface Workspace {
  dir: string;
  name: string;
  mode: WorkMode;
  /** the engine a game's project is of, when nebula knows it */
  game?: '' | 'unreal';
  server: { version: string; url: string; status: string; error?: string | null };
  agents: Agent[];
  catalog: Entry[];
  seen: Record<string, number>;
  kinds: { kind: string; help: string }[];
  playbooks: Playbook[];
  skills: Skill[];
  models: Model[];
  defaultModel: (ModelRef & { modelID?: string; name?: string }) | null;
  board: Board;
}

export interface Launch {
  mode: 'spawn' | 'attach';
  command?: string[];
  env?: [string, string][];
  url?: string;
  password?: string;
}

export interface EngineSettings {
  enabled: boolean;
  command: string;
  agents: number;
  mode: Mode;
}

export interface Settings {
  opencode: Launch;
  claude: EngineSettings;
  antigravity: EngineSettings;
  recent: string[];
  theme: 'dark' | 'light' | 'system';
  defaultModel: string;
  /** the effort a new agent starts with ('' = its model's default) */
  defaultVariant?: string;
  /** the modes' own model and effort, when they differ */
  modes?: Partial<Record<WorkMode, { model: string; variant: string }>>;
  /** the mode of each recent folder (none: an investigation, from before there were modes) */
  folderModes?: Record<string, WorkMode>;
  /** models listed first, as provider/model */
  favorites: string[];
  /** MCP servers every engine gets */
  connectors: Connector[];
  board: BoardSettings;
  /** how the window looks (see lib/look.ts) */
  appearance?: unknown;
}

/** what a workspace is for */
export type WorkMode = 'code' | 'investigation' | 'general' | 'games';

/** an MCP server the agents get, on every engine, in the modes it is on for */
export interface Connector {
  id: string;
  name: string;
  url?: string;
  command?: string[];
  /** the variables a local one gets, by name */
  env?: string[];
  modes: WorkMode[];
  /** every use asks first */
  ask: boolean;
}

/** a way to connect a provider (or sign in to a connector), as opencode describes it */
export interface ConnectMethod {
  type: 'key' | 'env' | 'oauth' | 'command' | 'external';
  id?: string;
  label?: string;
  names?: string[];
  form?: { key: string; title?: string; description?: string; required?: boolean; type?: string; placeholder?: string; default?: string; options?: { value: string; label?: string }[]; hidden?: boolean }[];
}

export interface Provider {
  id: string;
  name: string;
  methods: ConnectMethod[];
  connections: { type: string; id?: string; label?: string; name?: string }[];
  active: boolean;
  /** from the person's own configuration */
  custom: boolean;
}

/** an agent asked for a key (nebula_env_request) */
export interface EnvRequest {
  id: string;
  name: string;
  reason: string;
  link: string;
  session: string;
  dir: string;
  letter: string;
  agent: string;
  at: number;
}

/** an open workspace, by its agents: they work whether it is in view or not */
export interface Project {
  dir: string;
  name: string;
  mode: WorkMode;
  server: { version: string; status: string; error?: string | null };
  agents: Agent[];
  board: BoardCounts;
}

export interface Snapshot {
  settings: Settings;
  /** the workspace in view */
  workspace: Workspace | null;
  /** every open workspace, the one in view included, in the order they were opened */
  projects: Project[];
  claude: EngineState;
  antigravity: EngineState;
  envRequests: EnvRequest[];
  /** the folder of the conversations that are about no folder */
  generalDir: string;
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

/** `dir`: the workspace it is about; one that is not in view only shows its agents' states */
export type CoreEvent = { dir?: string } & (
  | { type: 'agent'; agent: Agent }
  | { type: 'agent.removed'; session: string }
  | { type: 'timeline'; session: string; changes: Change[] }
  | { type: 'timeline.reset'; session: string }
  | { type: 'catalog'; entries: Entry[]; seen: Record<string, number> }
  | { type: 'server'; status: string; error?: string | null }
  | { type: 'workspace'; snapshot: Snapshot }
  | { type: 'lists'; snapshot: Snapshot }
  | { type: 'context'; session: string; context: ContextUse }
  | { type: 'engine'; engine: 'claude' | 'antigravity'; state: EngineState }
  | { type: 'review'; session: string }
  | { type: 'toast'; level: 'info' | 'ok' | 'warn' | 'error'; text: string }
  | { type: 'resync'; missed: number }
  | { type: 'term'; id: string; data?: string; exit?: boolean }
  | { type: 'automations' }
  | { type: 'env.requests'; requests: EnvRequest[] }
  | { type: 'connectors' }
  | { type: 'board'; board: Board; counts: BoardCounts }
  | { type: 'board.news'; number: number; title: string; stage: Stage; text: string }
);

export type Schedule = { kind: 'interval'; minutes: number } | { kind: 'daily'; time: string } | { kind: 'weekdays'; time: string };

export interface Automation {
  id: string;
  name: string;
  prompt: string;
  schedule: Schedule;
  workspace: string;
  enabled: boolean;
  created: number;
  by: string;
  runs: { time: number; agent: string; error: string }[];
  nextRun?: number | null;
}
