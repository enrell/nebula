// The engines agents run on, opencode, Claude Code and Antigravity: what they call the same things, in one place
import type { Agent, EngineId, EngineState, Item, Mode, Model } from './types';

/** the engines besides opencode: each a program the person installed and signed in to by themselves */
export const BRIDGED: { id: Exclude<EngineId, 'opencode'>; name: string; program: string; signIn: string; command: string }[] = [
  { id: 'claude', name: 'Claude', program: 'Claude Code', signIn: 'claude auth login', command: 'claude' },
  { id: 'antigravity', name: 'Antigravity', program: 'Antigravity', signIn: 'agy', command: 'agy' },
];
const bridgedBy = (id?: string) => BRIDGED.find((e) => e.id === id);

export const engineName = (engine?: string) => bridgedBy(engine)?.name ?? 'opencode';
/** the program that runs its agents */
export const programName = (engine?: string) => bridgedBy(engine)?.program ?? 'opencode';

/** the engine a model runs on, by its provider: these are never names of opencode's */
export const engineOf = (providerID?: string): EngineId => bridgedBy(providerID)?.id ?? 'opencode';

/** a model's provider after its name, for opencode's: the other engines are one provider each */
export const fromText = (m: Model) => (engineOf(m.providerID) === 'opencode' ? ` — ${m.providerID}` : '');

/** why an engine has no models to choose from, or nothing when it is there or turned off */
export function engineNote(id: EngineId, s?: EngineState | null): string {
  const e = bridgedBy(id);
  if (!e || !s) return '';
  if (s.status === 'starting') return `Asking ${e.program} for its models…`;
  if (s.status === 'signed-out') return `Signed out: run “${e.signIn}” in a terminal`;
  return s.status === 'failed' ? `Not available: ${s.error ?? 'it did not start'}` : '';
}

type ModeInfo = { id: Mode; label: string; what: string };
const MODES: ModeInfo[] = [
  { id: 'default', label: 'Ask first', what: 'It asks before it changes a file or runs a command' },
  { id: 'acceptEdits', label: 'Edit files', what: 'It changes files in this folder freely, and asks before the rest' },
  { id: 'plan', label: 'Plan', what: 'It reads and thinks, and shows a plan before it changes anything' },
  { id: 'auto', label: 'Auto', what: 'A classifier of Claude Code lets safe actions through and stops the rest' },
  { id: 'bypassPermissions', label: 'YOLO', what: 'It never asks: files, commands and connectors, anywhere on this machine' },
];
/** Antigravity writes files without asking in every mode, whatever the mode is called: only commands and tools are asked about */
const ANTIGRAVITY_MODES: ModeInfo[] = [
  { id: 'default', label: 'Ask first', what: 'It writes files without asking, and asks before it runs a command or uses a connector' },
  { id: 'plan', label: 'Plan', what: 'It plans before it acts. It can still write files without asking' },
  { id: 'auto', label: 'Auto', what: 'It writes files and runs the commands Antigravity takes for safe, and asks before the rest' },
];
/** what an engine's agents may do without asking; none for opencode, whose own settings say it */
export const modesOf = (engine?: string): ModeInfo[] => (engine === 'claude' ? MODES : engine === 'antigravity' ? ANTIGRAVITY_MODES : []);

/** a call that launches a subagent, in any engine's words */
export const isSubagent = (name = '') => ['subagent', 'task', 'Task', 'Agent'].includes(name);

/** a call that runs a shell command, in any engine's words */
export const isCommand = (name = '') => ['bash', 'shell', 'powershell'].includes(name.toLowerCase());

/** what holds an agent: the commands and subagents it waits for, which can go on in the background instead. Antigravity
 *  gives no way to ask for that. */
export function holding(agent: Agent, items: Item[]): Item[] {
  if (agent.engine === 'antigravity' || agent.activity.state !== 'working' || agent.activity.permission) return [];
  return items.filter((i) => i.kind === 'tool' && i.status === 'running' && (isCommand(i.name) || isSubagent(i.name)));
}

/** a tool's name without the MCP prefix Claude Code gives it: mcp__nebula__nebula_agents is nebula_agents */
export const toolBase = (name = '') => name.replace(/^mcp__(.+?)__/, '');

/** a tool's name as a person reads it */
export function toolLabel(name = ''): string {
  return toolBase(name)
    .replace(/^nebula_/, '')
    .replace(/([a-z])([A-Z])/g, '$1 $2')
    .replace(/_/g, ' ')
    .toLowerCase();
}

/** the models under their engine: Claude's in its own order with previous versions last, Antigravity's in its own, then
 *  opencode's, free first. `readers`: only the engines whose agents can be kept from writing files. */
export function modelGroups(models: Model[], readers = false): { id: EngineId; name: string; models: Model[] }[] {
  const of = (id: EngineId) => models.filter((m) => engineOf(m.providerID) === id);
  return [
    { id: 'claude' as const, name: 'Claude', models: of('claude').sort((a, b) => Number(!!a.older) - Number(!!b.older)) },
    { id: 'antigravity' as const, name: 'Antigravity', models: readers ? [] : of('antigravity') },
    { id: 'opencode' as const, name: 'opencode', models: of('opencode').sort((a, b) => Number(!!b.free) - Number(!!a.free) || a.name.localeCompare(b.name)) },
  ].filter((g) => g.models.length);
}
