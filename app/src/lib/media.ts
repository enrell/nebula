// Images, videos, sounds and 3D models of the workspace: which files a text names, and their bytes, read in pieces
// through the core so they show the same over SSH
import type { MediaFile } from './types';

export type MediaKind = MediaFile['kind'];

const KINDS: Record<string, MediaKind> = {};
for (const [kind, exts] of [
  ['image', 'png jpg jpeg webp gif avif bmp svg'],
  ['video', 'mp4 m4v webm mov ogv'],
  ['audio', 'mp3 wav ogg oga opus flac m4a'],
  ['model', 'glb gltf stl obj'],
] as const)
  for (const e of exts.split(' ')) KINDS[e] = kind;

export function kindOf(path: string): MediaKind | undefined {
  return KINDS[/\.([a-z0-9]+)$/i.exec(path)?.[1].toLowerCase() ?? ''];
}

const clean = (p: string) => {
  let s = p.trim().replace(/^file:\/\//, '');
  try {
    s = decodeURIComponent(s);
  } catch {
    // a % that is part of the name
  }
  return s;
};

/** the paths to such files a message names: in a link, between backquotes, or bare; never an address of the web */
export function mediaPaths(text: string): string[] {
  const out: { at: number; path: string }[] = [];
  const add = (p: string, at: number) => {
    const s = clean(p);
    if (kindOf(s) && !/^[a-z][a-z0-9+.-]+:/i.test(s) && !/[*?{}\n]/.test(s)) out.push({ at, path: s });
  };
  // what was read already leaves as many blanks: places stay those of the text
  const blank = (s: string) => ' '.repeat(s.length);
  let rest = text.replace(/\]\(\s*<?([^)>\n]+?)>?(?:\s+"[^"]*")?\s*\)/g, (m, p, at: number) => (add(p, at), blank(m)));
  rest = rest.replace(/`([^`\n]+)`/g, (m, p, at: number) => (add(p, at), blank(m)));
  rest = rest.replace(/\b[a-z][a-z0-9+.-]+:\/\/\S+/gi, blank);
  for (const m of rest.matchAll(/(?:[A-Za-z]:)?[^\s"'`()<>[\],;|*]+\.[A-Za-z0-9]{2,4}(?![\w/])/g)) add(m[0], m.index);
  return [...new Set(out.sort((a, b) => a.at - b.at).map((x) => x.path))];
}

/** where a file is: an agent's folder, a task's worktree, else the workspace */
export interface Place {
  session?: string;
  task?: number;
}

type Call = <T>(method: string, params: Record<string, unknown>) => Promise<T>;
interface Piece {
  mime: string;
  size: number;
  next: number;
  end: boolean;
  data: string;
}

function bytes(b64: string): Uint8Array<ArrayBuffer> {
  const s = atob(b64);
  const out = new Uint8Array(s.length);
  for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
  return out;
}

export async function readMedia(call: Call, f: MediaFile, place: Place, progress?: (done: number) => void, stop?: () => boolean): Promise<Blob> {
  const parts: Uint8Array<ArrayBuffer>[] = [];
  for (let at = 0; ; ) {
    const p = await call<Piece>('media.read', { ...place, path: f.path, at });
    if (stop?.()) throw new Error('stopped');
    parts.push(bytes(p.data));
    at = p.next;
    progress?.(p.size ? at / p.size : 1);
    if (p.end) return new Blob(parts, { type: p.mime });
  }
}

// ---- what is on screen, kept once however many times it shows, and a while after

const KEEP = 160 << 20;
interface Held {
  url: Promise<string>;
  refs: number;
  size: number;
}
const held = new Map<string, Held>();

function sweep() {
  let total = [...held.values()].reduce((s, h) => s + h.size, 0);
  for (const [k, h] of held) {
    if (total <= KEEP) return;
    if (h.refs) continue;
    held.delete(k);
    total -= h.size;
    void h.url.then(URL.revokeObjectURL, () => {});
  }
}

/** its blob: address and what lets it go; the same file as it was at that time is read once */
export function hold(scope: string, call: Call, f: MediaFile, place: Place, progress?: (done: number) => void): { url: Promise<string>; release: () => void } {
  const key = `${scope}\n${f.path}\n${f.time}\n${f.size}`;
  let h = held.get(key);
  if (!h) {
    h = { refs: 0, size: f.size, url: readMedia(call, f, place, progress).then((b) => URL.createObjectURL(b)) };
    held.set(key, h);
    h.url.catch(() => held.delete(key));
  }
  const mine = h;
  mine.refs++;
  let done = false;
  return {
    url: mine.url,
    release: () => {
      if (done) return;
      done = true;
      mine.refs--;
      sweep();
    },
  };
}

// ---- small pictures for the gallery, a few at a time

const small = new Map<string, Promise<string | null>>();
let running = 0;
const queue: (() => void)[] = [];
async function turn<T>(fn: () => Promise<T>): Promise<T> {
  if (running >= 3) await new Promise<void>((r) => queue.push(r));
  running++;
  try {
    return await fn();
  } finally {
    running--;
    queue.shift()?.();
  }
}

export function shrink(w: number, h: number, side: number): [number, number] {
  const k = Math.min(1, side / Math.max(w, h, 1));
  return [Math.max(1, Math.round(w * k)), Math.max(1, Math.round(h * k))];
}

async function draw(src: CanvasImageSource, w: number, h: number, side: number): Promise<string> {
  const c = document.createElement('canvas');
  [c.width, c.height] = shrink(w, h, side);
  c.getContext('2d')!.drawImage(src, 0, 0, c.width, c.height);
  const b = await new Promise<Blob | null>((r) => c.toBlob(r, 'image/webp', 0.85));
  if (!b) throw new Error('no picture');
  return URL.createObjectURL(b);
}

function frameOf(url: string, side: number): Promise<string> {
  return new Promise((ok, no) => {
    const v = document.createElement('video');
    const t = setTimeout(() => no(new Error('no frame')), 8000);
    v.muted = true;
    v.preload = 'auto';
    v.onloadeddata = () => (v.currentTime = Math.min(0.5, (v.duration || 1) / 2));
    v.onseeked = () => (clearTimeout(t), draw(v, v.videoWidth, v.videoHeight, side).then(ok, no));
    v.onerror = () => (clearTimeout(t), no(new Error('not played here')));
    v.src = url;
  });
}

let plays: boolean | undefined;
/** Whether this window plays sound and video. On Linux that is GStreamer's plugins: without them WebKit ends the whole
    page at the first player that gets a file, so none is made. WAV is what every window that plays anything plays. */
export function canPlay(): boolean {
  return (plays ??= document.createElement('audio').canPlayType('audio/wav') !== '');
}
export const NO_PLAYER = 'Sound and video need the GStreamer plugins (gst-plugins-base, gst-plugins-good and gst-libav).';

/** a small picture of a file, or null for one that has none (a sound, a long video, one that cannot be read) */
export function thumb(scope: string, call: Call, f: MediaFile, place: Place, side = 360): Promise<string | null> {
  const key = `${scope}\n${f.path}\n${f.time}\n${side}`;
  let p = small.get(key);
  if (!p) {
    p = turn(async () => {
      if (f.kind === 'audio' || (f.kind === 'video' && !canPlay()) || f.size > (f.kind === 'video' ? 40 : 80) << 20) return null;
      const url = URL.createObjectURL(await readMedia(call, f, place));
      try {
        if (f.kind === 'video') return await frameOf(url, side);
        if (f.kind === 'model') return await (await import('./model3d')).picture(url, f.path, side);
        const img = new Image();
        img.src = url;
        await img.decode();
        return await draw(img, img.naturalWidth || side, img.naturalHeight || side, side);
      } finally {
        URL.revokeObjectURL(url);
      }
    }).catch(() => null);
    small.set(key, p);
    if (small.size > 800) {
      const [k, old] = small.entries().next().value!;
      small.delete(k);
      void old.then((u) => u && URL.revokeObjectURL(u));
    }
  }
  return p;
}

export const sizeText = (n: number) => (n < 1024 ? `${n} B` : n < 1 << 20 ? `${Math.round(n / 1024)} KB` : `${(n / (1 << 20)).toFixed(1)} MB`);
