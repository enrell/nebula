// The two engines agents run on, opencode and Claude Code: what they call the same things, in one place
import type { Agent, Item, Model } from './types';

export const engineName = (engine?: string) => (engine === 'claude' ? 'Claude' : 'opencode');

/** a call that launches a subagent, in either engine's words */
export const isSubagent = (name = '') => ['subagent', 'task', 'Task', 'Agent'].includes(name);

/** a call that runs a shell command, in either engine's words */
export const isCommand = (name = '') => ['bash', 'shell', 'powershell'].includes(name.toLowerCase());

/** what holds an agent: the commands and subagents it waits for, which can go on in the background instead */
export function holding(agent: Agent, items: Item[]): Item[] {
  if (agent.activity.state !== 'working' || agent.activity.permission) return [];
  return items.filter((i) => i.kind === 'tool' && i.status === 'running' && (isCommand(i.name) || isSubagent(i.name)));
}

/** a tool's name without the MCP prefix Claude Code gives it: mcp__nebula__nebula_live_set is nebula_live_set */
export const toolBase = (name = '') => name.replace(/^mcp__(.+?)__/, '');

/** a tool's name as a person reads it */
export function toolLabel(name = ''): string {
  return toolBase(name)
    .replace(/^nebula_/, '')
    .replace(/([a-z])([A-Z])/g, '$1 $2')
    .replace(/_/g, ' ')
    .toLowerCase();
}

/** the models under their engine: Claude's in its own order with previous versions last, then opencode's, free first */
export function modelGroups(models: Model[]): { id: 'claude' | 'opencode'; name: string; models: Model[] }[] {
  const claude = models.filter((m) => m.providerID === 'claude').sort((a, b) => Number(!!a.older) - Number(!!b.older));
  const rest = models.filter((m) => m.providerID !== 'claude').sort((a, b) => Number(!!b.free) - Number(!!a.free) || a.name.localeCompare(b.name));
  return [
    { id: 'claude' as const, name: 'Claude', models: claude },
    { id: 'opencode' as const, name: 'opencode', models: rest },
  ].filter((g) => g.models.length);
}
