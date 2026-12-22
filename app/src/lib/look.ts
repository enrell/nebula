// How the window looks, beyond the theme: colors, contrast, fonts and their sizes, motion, how much of each tool call
// shows, how diffs read, and the home screen's background. Kept in the settings (`appearance`) and applied to the
// document as CSS variables and data attributes, so every screen follows without knowing about it.

export type Density = 'detailed' | 'compact';
export type Motion = 'system' | 'reduce' | 'full';
export type DiffView = 'unified' | 'split';
export type DiffMarkers = 'both' | 'color' | 'symbols';
export type HomeBackground = 'dots' | 'grid' | 'glow' | 'none' | 'image';

export interface Look {
  /** tool calls, shell commands: one row each, or a run of them folded into one */
  density: Density;
  /** colors for the dark theme ('' = nebula's own) */
  accent: string;
  background: string;
  foreground: string;
  bubble: string;
  /** how far borders, panels and secondary text stand from the background: 0 to 100, 50 is nebula's own */
  contrast: number;
  uiFont: 'inter' | 'system';
  contentFont: 'ui' | 'inter' | 'system' | 'serif';
  codeFont: 'jetbrains' | 'system';
  /** sizes in pixels */
  uiSize: number;
  codeSize: number;
  terminalSize: number;
  motion: Motion;
  diffView: DiffView;
  diffWrap: boolean;
  diffMarkers: DiffMarkers;
  home: HomeBackground;
}

export const LOOK: Look = {
  density: 'detailed',
  accent: '',
  background: '',
  foreground: '',
  bubble: '',
  contrast: 50,
  uiFont: 'inter',
  contentFont: 'ui',
  codeFont: 'jetbrains',
  uiSize: 13,
  codeSize: 12,
  terminalSize: 12.5,
  motion: 'system',
  diffView: 'unified',
  diffWrap: false,
  diffMarkers: 'both',
  home: 'dots',
};

/** the stored appearance, with nebula's own values where it says nothing (or something no longer valid) */
export function lookOf(stored: unknown): Look {
  const s = stored && typeof stored === 'object' ? (stored as Partial<Look>) : {};
  const out = { ...LOOK };
  for (const k of Object.keys(LOOK) as (keyof Look)[]) {
    const v = s[k];
    if (v !== undefined && v !== null && typeof v === typeof LOOK[k]) (out as Record<string, unknown>)[k] = v;
  }
  out.contrast = clamp(out.contrast, 0, 100);
  out.uiSize = clamp(out.uiSize, 10, 18);
  out.codeSize = clamp(out.codeSize, 9, 18);
  out.terminalSize = clamp(out.terminalSize, 9, 22);
  for (const c of ['accent', 'background', 'foreground', 'bubble'] as const) if (out[c] && !/^#[0-9a-f]{6}$/i.test(out[c])) out[c] = '';
  return out;
}

const clamp = (n: number, lo: number, hi: number) => (Number.isFinite(n) ? Math.min(hi, Math.max(lo, n)) : lo);

/** how light a color is, 0 to 1 (WCAG): what can be read on it follows */
function luminance(hex: string): number {
  const [r, g, b] = [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16) / 255).map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4));
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

const FONTS = {
  inter: "'Inter Variable', 'Inter', system-ui, -apple-system, 'Segoe UI', sans-serif",
  system: "system-ui, -apple-system, 'Segoe UI', Roboto, 'Helvetica Neue', sans-serif",
  serif: "ui-serif, 'Iowan Old Style', 'Charter', Georgia, 'Times New Roman', serif",
  jetbrains: "'JetBrains Mono Variable', 'JetBrains Mono', ui-monospace, 'SFMono-Regular', Consolas, monospace",
  mono: "ui-monospace, 'SFMono-Regular', 'Cascadia Mono', Consolas, Menlo, monospace",
};

/** the look onto the document: variables on <html>, and data attributes the styles select on */
export function applyLook(l: Look, dark: boolean) {
  const root = document.documentElement;
  const set = (k: string, v: string | null) => (v ? root.style.setProperty(k, v) : root.style.removeProperty(k));
  // sizes: the type scale follows the base size
  const k = l.uiSize / 13;
  const px = (n: number) => `${Math.round(n * k * 10) / 10}px`;
  set('--text-xs', l.uiSize === 13 ? null : px(11));
  set('--text-sm', l.uiSize === 13 ? null : px(12));
  set('--text-md', l.uiSize === 13 ? null : px(13));
  set('--text-lg', l.uiSize === 13 ? null : px(15));
  set('--text-xl', l.uiSize === 13 ? null : px(18));
  set('--text-2xl', l.uiSize === 13 ? null : px(22));
  set('--text-code', `${l.codeSize}px`);
  // fonts
  set('--font-ui', l.uiFont === 'inter' ? null : FONTS.system);
  set('--font-content', l.contentFont === 'ui' ? 'var(--font-ui)' : FONTS[l.contentFont]);
  set('--font-mono', l.codeFont === 'jetbrains' ? null : FONTS.mono);
  // colors, in the dark theme only: the light one keeps its own
  const c = (v: string) => (dark && v ? v : null);
  set('--cta', c(l.accent));
  set('--cta-text', c(l.accent) && (luminance(l.accent) > 0.2 ? '#140800' : '#ffffff'));
  set('--bg-1', c(l.background));
  set('--bg', dark && l.background ? `color-mix(in srgb, ${l.background} 88%, black)` : null);
  set('--text', c(l.foreground));
  set('--bubble', c(l.bubble));
  // contrast: lines and secondary text pulled toward the text color (more) or the background (less)
  const d = (l.contrast - 50) / 50;
  if (d === 0) for (const v of ['--line', '--line-2', '--line-3', '--text-2', '--text-3']) set(v, null);
  else {
    const toward = d > 0 ? (dark ? '#ffffff' : '#000000') : dark ? '#000000' : '#ffffff';
    const mix = (base: string, max: number) => `color-mix(in srgb, ${base}, ${toward} ${Math.round(Math.abs(d) * max)}%)`;
    const base = dark ? { line: '#2b2b2b', line2: '#303030', line3: '#3d3d3d', t2: '#b4b4b4', t3: '#8f8f8f' } : { line: '#e7e7ea', line2: '#dadade', line3: '#c4c4ca', t2: '#44474f', t3: '#5f636b' };
    set('--line', mix(base.line, 30));
    set('--line-2', mix(base.line2, 30));
    set('--line-3', mix(base.line3, 30));
    set('--text-2', mix(base.t2, 45));
    set('--text-3', mix(base.t3, 45));
  }
  root.dataset.density = l.density;
  root.dataset.motion = l.motion;
  root.dataset.diffMarkers = l.diffMarkers;
  if (l.diffWrap) root.dataset.diffWrap = '';
  else delete root.dataset.diffWrap;
}

/** whether animations should be left out: the setting, or the system's when it says "system" */
export function reducedMotion(l: Look): boolean {
  return l.motion === 'reduce' || (l.motion === 'system' && matchMedia('(prefers-reduced-motion: reduce)').matches);
}
