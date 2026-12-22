// Formatting the UI shares: times, durations, sizes, tokens, money, and JWTs

/** an agent as it is called on screen: its letter and its name (a task's agents carry the number in their name) */
export function called(a: { letter: string; name: string }): string {
  return a.name.startsWith(`${a.letter} · `) ? a.name : `${a.letter} · ${a.name}`;
}

export function ago(ms: number, now = Date.now()): string {
  const s = Math.max(0, Math.round((now - ms) / 1000));
  if (s < 5) return 'now';
  if (s < 60) return `${s}s ago`;
  const m = Math.round(s / 60);
  if (m < 60) return `${m}m ago`;
  const h = Math.round(m / 60);
  if (h < 24) return `${h}h ago`;
  return `${Math.round(h / 24)}d ago`;
}

export function duration(ms: number): string {
  if (!isFinite(ms) || ms < 0) return '';
  if (ms < 1000) return `${Math.round(ms)} ms`;
  const s = ms / 1000;
  if (s < 60) return `${s < 10 ? s.toFixed(1) : Math.round(s)} s`;
  const m = Math.floor(s / 60);
  if (m >= 60) return `${Math.floor(m / 60)}h ${m % 60}m`;
  return `${m}m ${Math.floor(s % 60)}s`;
}

/** A shell command in one line that says what it runs: the scripts it writes on the way (heredocs) are left out */
export function commandLine(command: string): string {
  const out: string[] = [];
  let end: string | null = null;
  for (const line of command.split('\n')) {
    if (end !== null) {
      if (line.trim() === end) end = null;
      continue;
    }
    const doc = line.match(/<<-?\s*(['"]?)([A-Za-z_]\w*)\1/);
    if (doc) end = doc[2];
    const text = line.replace(/\s+/g, ' ').trim();
    // a line that only writes the script says nothing when something runs after it
    if (text) out.push(doc && /^cat\s*>/.test(text) && !/[;|&]/.test(text) ? `\0${text}` : text);
  }
  const runs = out.filter((l) => !l.startsWith('\0'));
  return (runs.length ? runs : out.map((l) => l.replace('\0', ''))).join(' ⏎ ');
}

export function tokens(n: number): string {
  if (n < 1000) return `${n}`;
  if (n < 1_000_000) return `${(n / 1000).toFixed(n < 10_000 ? 1 : 0)}k`;
  return `${(n / 1_000_000).toFixed(1)}M`;
}

export function money(usd: number): string {
  if (!usd) return '$0';
  if (usd < 0.01) return '<$0.01';
  return `$${usd.toFixed(2)}`;
}

export function clock(ms: number): string {
  const d = new Date(ms);
  return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`;
}

export interface Jwt {
  header: Record<string, unknown>;
  payload: Record<string, unknown>;
  expires?: number;
  issued?: number;
}

function b64url(s: string): string {
  const pad = s.length % 4 ? '='.repeat(4 - (s.length % 4)) : '';
  const b = atob(s.replace(/-/g, '+').replace(/_/g, '/') + pad);
  const bytes = Uint8Array.from(b, (c) => c.charCodeAt(0));
  return new TextDecoder().decode(bytes);
}

/** A JWT's header and claims, when the text is one (with or without "Bearer ") */
export function decodeJwt(text: string): Jwt | null {
  const t = text.trim().replace(/^bearer\s+/i, '');
  const parts = t.split('.');
  if (parts.length !== 3 || !/^eyJ/.test(parts[0])) return null;
  try {
    const header = JSON.parse(b64url(parts[0]));
    const payload = JSON.parse(b64url(parts[1]));
    if (typeof header !== 'object' || typeof payload !== 'object' || !header || !payload) return null;
    const exp = typeof payload.exp === 'number' ? payload.exp * 1000 : undefined;
    const iat = typeof payload.iat === 'number' ? payload.iat * 1000 : undefined;
    return { header, payload, expires: exp, issued: iat };
  } catch {
    return null;
  }
}

/** When a time is ahead: "in 4m", "expired 2h ago" */
export function until(ms: number, now = Date.now()): string {
  const d = ms - now;
  if (d <= 0) return `expired ${ago(ms, now)}`;
  const s = Math.round(d / 1000);
  if (s < 60) return `in ${s}s`;
  const m = Math.round(s / 60);
  if (m < 60) return `in ${m}m`;
  const h = Math.round(m / 60);
  if (h < 48) return `in ${h}h`;
  return `in ${Math.round(h / 24)}d`;
}

/** A secret shown without its middle: "eyJh…k3Q (212 chars)" */
export function mask(value: string): string {
  if (value.length <= 12) return '•'.repeat(Math.max(4, value.length));
  return `${value.slice(0, 6)}…${value.slice(-4)} (${value.length} chars)`;
}

export function fieldText(v: unknown): string {
  if (v === null || v === undefined) return '';
  if (typeof v === 'string') return v;
  if (typeof v === 'number' || typeof v === 'boolean') return String(v);
  return JSON.stringify(v);
}

const LABELS: Record<string, string> = { latency_ms: 'Latency (ms)', analyzed_by: 'Analyzed by', x_unit: 'X unit', api_key: 'API key', url: 'URL', jwt: 'JWT' };
/** a field's name as a person reads it: "analyzed_by" is "Analyzed by" */
export function fieldLabel(k: string): string {
  return LABELS[k] ?? k.charAt(0).toUpperCase() + k.slice(1).replace(/_/g, ' ');
}

/** what an attribute says, without its entities */
export function plainText(s: string): string {
  const of: Record<string, string> = { quot: '"', apos: "'", lt: '<', gt: '>', amp: '&' };
  return s.replace(/&(quot|apos|lt|gt|amp|#(\d{1,6}));/g, (_, name: string, n?: string) => (n ? String.fromCodePoint(Math.min(+n, 0x10ffff)) : of[name]));
}

/** a request's path for matching: without the query, the fragment or a trailing slash, in lowercase */
export function routeKey(path: string): string {
  let p = path.trim();
  try {
    if (/^https?:\/\//i.test(p)) p = new URL(p).pathname;
  } catch {
    // not a URL: the text itself
  }
  p = p.split(/[?#]/)[0];
  if (p.length > 1) p = p.replace(/\/+$/, '');
  return p.toLowerCase();
}

/** what went wrong with a call, in words a person can act on. A core on another machine can be older than the window. */
export function failure(message: string, host: string | null): string {
  if (host && message.startsWith('unknown method ')) return `${host} runs an older nebula-core, which cannot do this. Update it there and connect again`;
  return message;
}
