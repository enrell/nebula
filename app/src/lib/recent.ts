// What a session touched, for the panel's Recent list: the files its tools read or changed, the links it visited or
// gave, and the pull or merge requests it named. Newest first, each once.
import type { Item } from './types';

export interface Touched {
  kind: 'file' | 'link' | 'pr';
  label: string;
  value: string;
  time: number;
}

const URL_RE = /https?:\/\/[^\s)<>"'`\]]+/g;
const PR_RE = /\/(pull|merge_requests)\/\d+/;
const FILE_TOOLS = new Set(['read', 'write', 'edit', 'patch', 'multiedit', 'apply_patch']);

function short(path: string): string {
  const parts = path.split(/[\\/]/).filter(Boolean);
  return parts.slice(-2).join('/') || path;
}

export function touched(items: Item[], max = 30): Touched[] {
  const seen = new Map<string, Touched>();
  const add = (t: Touched) => {
    const k = `${t.kind}:${t.value}`;
    const prev = seen.get(k);
    if (!prev || prev.time < t.time) seen.set(k, t);
  };
  for (const it of items) {
    const time = it.ended ?? it.time ?? 0;
    const input = (it.input ?? {}) as Record<string, unknown>;
    const base = (it.name ?? '').split(/[_.]/).pop()?.toLowerCase() ?? '';
    if (it.kind === 'tool' && FILE_TOOLS.has(base)) {
      const p = (input.filePath ?? input.file_path ?? input.path ?? it.title) as string | undefined;
      if (typeof p === 'string' && p.trim()) add({ kind: 'file', label: short(p.trim()), value: p.trim(), time });
    }
    const text = [it.kind === 'text' || it.kind === 'user' ? it.text : '', it.kind === 'tool' ? JSON.stringify(it.input ?? '') : ''].join(' ');
    for (const m of text.match(URL_RE) ?? []) {
      const url = m.replace(/[.,;:]+$/, '');
      add({ kind: PR_RE.test(url) ? 'pr' : 'link', label: url.replace(/^https?:\/\//, ''), value: url, time });
    }
  }
  return [...seen.values()].sort((a, b) => b.time - a.time).slice(0, max);
}
