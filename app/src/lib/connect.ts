// Connectors nebula knows by name, and what the forms of providers and connectors share
import { MODE_INFO } from './modes';
import type { ConnectMethod, Connector, WorkMode } from './types';

export const WORK_MODES: { id: WorkMode; label: string }[] = MODE_INFO.map(({ id, label }) => ({ id, label }));

export const KNOWN: { connector: Connector; what: string }[] = [
  {
    connector: { id: 'higgsfield', name: 'Higgsfield', url: 'https://mcp.higgsfield.ai/mcp', modes: ['general', 'games'], ask: true },
    what: 'Images, video and audio. It needs a paid plan, and each generation spends its credits.',
  },
  {
    connector: { id: 'tripo', name: 'Tripo', command: ['uvx', 'tripo-mcp'], modes: ['games'], ask: true },
    what: '3D models. Its server is an alpha that works through Blender, with the Tripo add-on running in it.',
  },
  {
    connector: { id: 'unreal', name: 'Unreal Editor', url: 'http://127.0.0.1:8000/mcp', modes: ['games'], ask: false },
    what: 'Levels, Blueprints and assets, in the Unreal editor open on this machine. Epic calls it experimental: keep the project in git.',
  },
];

/** the connector of an open Unreal editor, by whatever name it has (core/src/unreal.rs) */
export const isUnreal = (c: Connector) => /unreal/i.test(`${c.id} ${c.name}`);

/** a provider's name for a method, or what the method is */
export const methodLabel = (m: ConnectMethod) => m.label || { key: 'API key', oauth: 'Sign in', external: 'Credentials of this machine', env: 'Environment variable', command: 'Command' }[m.type];

/** in a shell of either system: quoted only when it has to be */
const quote = (s: string) => (/^[\w./:@%+=,-]+$/.test(s) ? s : `'${s.replaceAll("'", `'\\''`)}'`);

/** what signs Claude Code in to a connector: its own commands, run by the person in a terminal */
export const claudeSignIn = (c: Connector) => `claude mcp add --scope user --transport http ${c.id} ${quote(c.url ?? '')} && claude mcp login ${c.id}`;

/** a dollar price per million tokens, short: $0.15, $3, free */
export function price(n?: number): string {
  if (n === undefined || n === null) return '';
  if (n === 0) return '0';
  return n < 0.01 ? n.toFixed(3) : n < 10 && n % 1 ? n.toFixed(2).replace(/0$/, '') : String(Math.round(n * 100) / 100);
}
