// What every screen owes, checked on the rendered page: text that can be read (WCAG AA), controls that say what they
// are and can be hit, and nothing cut, covered or pushed out of the window.
export interface Finding {
  rule: 'contrast' | 'name' | 'target' | 'cut' | 'untold' | 'outside' | 'sideways' | 'covered' | 'over' | 'id';
  at: string;
  text: string;
  more: string;
}

/** runs in the page */
export function look(): Finding[] {
  type RGBA = [number, number, number, number];
  const out: Finding[] = [];
  const ctx = Object.assign(document.createElement('canvas'), { width: 1, height: 1 }).getContext('2d', { willReadFrequently: true })!;
  const colors = new Map<string, RGBA>();
  const rgba = (c: string): RGBA => {
    let v = colors.get(c);
    if (!v) {
      ctx.clearRect(0, 0, 1, 1);
      ctx.fillStyle = c;
      ctx.fillRect(0, 0, 1, 1);
      const d = ctx.getImageData(0, 0, 1, 1).data;
      colors.set(c, (v = [d[0], d[1], d[2], d[3] / 255]));
    }
    return v;
  };
  const over = (a: RGBA, b: RGBA): RGBA => [0, 1, 2].map((i) => a[i] * a[3] + b[i] * (1 - a[3])).concat(1) as RGBA;
  const lum = (c: RGBA) => {
    const f = (v: number) => ((v /= 255) <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4);
    return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]);
  };
  const ratio = (a: RGBA, b: RGBA) => {
    const [x, y] = [lum(a), lum(b)].sort((p, q) => q - p);
    return (x + 0.05) / (y + 0.05);
  };
  const where = (e: Element) => {
    const parts: string[] = [];
    for (let n: Element | null = e; n && parts.length < 4 && n.id !== 'app'; n = n.parentElement) {
      const cls = [...n.classList].filter((c) => !c.startsWith('svelte-') && !c.startsWith('s-')).slice(0, 2);
      parts.unshift(n.tagName.toLowerCase() + cls.map((c) => '.' + c).join(''));
    }
    return parts.join(' > ');
  };
  const spot = (r: DOMRect) => `${Math.round(r.left)},${Math.round(r.top)}-${Math.round(r.right)},${Math.round(r.bottom)}`;
  const add = (rule: Finding['rule'], e: Element, more = '') => out.push({ rule, at: where(e), text: (e.textContent ?? '').replace(/\s+/g, ' ').trim().slice(0, 60), more });
  const shown = (e: Element) => e.checkVisibility({ opacityProperty: true, visibilityProperty: true }) && !e.closest('[inert], [aria-hidden="true"], .visually-hidden, .xterm');
  /** the part of it that can be seen: cut by the window and by what scrolls or clips around it */
  const seen = (e: Element, r: { left: number; top: number; right: number; bottom: number } = e.getBoundingClientRect()) => {
    let [l, t, rr, b] = [r.left, r.top, r.right, r.bottom];
    const fixed = getComputedStyle(e).position === 'fixed';
    for (let n = fixed ? null : e.parentElement; n; n = n.parentElement) {
      const s = getComputedStyle(n);
      if (s.overflowX !== 'visible' || s.overflowY !== 'visible') {
        const q = n.getBoundingClientRect();
        [l, t, rr, b] = [Math.max(l, q.left), Math.max(t, q.top), Math.min(rr, q.right), Math.min(b, q.bottom)];
      }
      if (s.position === 'fixed') break;
    }
    return { l: Math.max(0, l), t: Math.max(0, t), r: Math.min(innerWidth, rr), b: Math.min(innerHeight, b), w: rr - l, h: b - t };
  };
  const modal = [...document.querySelectorAll('[aria-modal="true"]')].filter((d) => d.checkVisibility()).at(-1);
  const all = [...(modal ?? document.body).querySelectorAll('*')].filter(shown);

  for (const e of all) {
    const s = getComputedStyle(e);
    const own = [...e.childNodes].some((n) => n.nodeType === 3 && n.textContent!.trim());
    const v = seen(e);
    if (v.w <= 1 || v.h <= 1) continue;
    if (own || e instanceof HTMLInputElement || e instanceof HTMLTextAreaElement) {
      // contrast, over what is really behind it
      const off = !!e.closest(':disabled, [aria-disabled="true"]');
      let fg = rgba(s.color);
      let bg: RGBA = [0, 0, 0, 0];
      let alpha = 1;
      let picture = false;
      for (let n: Element | null = e; n; n = n.parentElement) {
        const c = getComputedStyle(n);
        alpha *= +c.opacity;
        if (c.backgroundImage !== 'none' && bg[3] < 1) picture = true;
        if (bg[3] < 1) {
          const under = rgba(c.backgroundColor);
          const a = bg[3] + under[3] * (1 - bg[3]);
          if (a > 0) bg = [0, 1, 2].map((i) => (bg[i] * bg[3] + under[i] * under[3] * (1 - bg[3])) / a).concat(a) as RGBA;
        }
      }
      bg = over(bg, rgba(getComputedStyle(document.body).backgroundColor));
      if (!off && !picture && fg[3] > 0) {
        fg = over([fg[0], fg[1], fg[2], fg[3] * alpha], bg);
        const size = parseFloat(s.fontSize);
        const need = size >= 24 || (size >= 18.66 && +s.fontWeight >= 700) ? 3 : 4.5;
        const r = ratio(fg, bg);
        if (r < need - 0.05) add('contrast', e, `${r.toFixed(2)} of ${need}, ${s.fontSize}`);
      }
      // text cut: with an ellipsis it has to be told somewhere (App.svelte does it for .ellipsis), without one it is lost
      if (own && e.scrollWidth > e.clientWidth + 1 && s.overflowX !== 'visible' && s.overflowX !== 'auto' && s.overflowX !== 'scroll' && s.display !== 'inline') {
        if (s.textOverflow !== 'ellipsis') add('cut', e, `${e.scrollWidth} in ${e.clientWidth}`);
        else if (!e.closest('[title], .ellipsis') && !e.querySelector('[title]')) add('untold', e, `${e.scrollWidth} in ${e.clientWidth}`);
      }
    }
    const r = e.getBoundingClientRect();
    const slides = e.closest('pre, table, .table-box, .strip, .tabs, .diff, .code, [data-sideways]');
    if (!slides && own && s.display !== 'inline' && (r.right > innerWidth + 1 || r.left < -1) && v.w > 1 && v.r - v.l < r.width - 1) add('outside', e, `${Math.round(r.left)}..${Math.round(r.right)} of ${innerWidth}`);
    if ((s.overflowX === 'auto' || s.overflowX === 'scroll') && e.scrollWidth > e.clientWidth + 1 && !slides) add('sideways', e, `${e.scrollWidth} in ${e.clientWidth}`);
  }

  // text drawn over other text: a column too narrow for its word
  const layer = (e: Element) => {
    for (let n: Element | null = e; n; n = n.parentElement) if (['absolute', 'fixed', 'sticky'].includes(getComputedStyle(n).position)) return n;
    return null;
  };
  const lines = all.flatMap((e) => {
    const texts = [...e.childNodes].filter((n) => n.nodeType === 3 && n.textContent!.trim());
    if (!texts.length) return [];
    const own = getComputedStyle(e).overflowX !== 'visible' ? e.getBoundingClientRect() : { left: -Infinity, top: -Infinity, right: Infinity, bottom: Infinity };
    return texts.flatMap((n) => {
      const range = document.createRange();
      range.selectNodeContents(n);
      return [...range.getClientRects()].map((q) => {
        return { e, ...seen(e, { left: Math.max(q.left, own.left), right: Math.min(q.right, own.right), top: Math.max(q.top, own.top), bottom: Math.min(q.bottom, own.bottom) }) };
      });
    });
  });
  const told = new Set<Element>();
  lines.forEach((a, i) => {
    for (const b of lines.slice(i + 1)) {
      if (a.e === b.e || told.has(a.e) || a.e.contains(b.e) || b.e.contains(a.e)) continue;
      const [w, h] = [Math.min(a.r, b.r) - Math.max(a.l, b.l), Math.min(a.b, b.b) - Math.max(a.t, b.t)];
      if (w <= 2 || h <= 4 || layer(a.e) !== layer(b.e)) continue;
      told.add(a.e);
      add('over', a.e, `${Math.round(w)}x${Math.round(h)} on "${(b.e.textContent ?? '').trim().slice(0, 30)}"`);
    }
  });

  const hits = all.filter((e) => e.matches('button, a[href], input, select, textarea, [role="button"], [role="switch"], [role="radio"], [role="tab"], [role="menuitem"]'));
  const box = hits.map((e) => e.getBoundingClientRect());
  hits.forEach((e, i) => {
    const label = e.getAttribute('aria-label') || (e.getAttribute('aria-labelledby') ?? '').split(' ').map((id) => document.getElementById(id)?.textContent).join('') || [...((e as HTMLInputElement).labels ?? [])].map((l) => l.textContent).join('') || e.getAttribute('title') || (e.matches('input, select, textarea') ? '' : e.textContent);
    if (!label?.trim()) add('name', e, e.outerHTML.slice(0, 120));
    const v = seen(e);
    if (v.w < 4 || v.h < 4) return;
    const r = box[i];
    const [x, y] = [r.left + r.width / 2, r.top + r.height / 2];
    if ((r.width < 24 || r.height < 24) && !e.closest('p, li, .md') && !(e instanceof HTMLInputElement && e.type !== 'button')) {
      // WCAG 2.5.8: a small one is fine when nothing else is within 24px of its middle
      const near = box.findIndex((q, j) => j !== i && !hits[j].contains(e) && !e.contains(hits[j]) && Math.hypot(Math.max(q.left - x, 0, x - q.right), Math.max(q.top - y, 0, y - q.bottom)) < 12);
      if (near >= 0) add('target', e, `${Math.round(r.width)}x${Math.round(r.height)} beside ${where(hits[near]).split(' > ').at(-1)}`);
    }
    if (x > v.l && x < v.r && y > v.t && y < v.b) {
      const top = document.elementFromPoint(x, y);
      if (top && !e.contains(top) && !top.contains(e) && !(e as HTMLInputElement).labels?.length && !(top.closest('.toasts') && !e.closest('[data-act]')) && !top.closest('[role="menu"], [role="listbox"], .pop, [role="dialog"], [role="tooltip"]') && getComputedStyle(e).pointerEvents !== 'none') add('covered', e, `at ${spot(r)} by ${where(top)} at ${spot((top.closest('.toast') ?? top).getBoundingClientRect())} of ${innerWidth}x${innerHeight}`);
    }
  });
  const ids = new Map<string, number>();
  for (const e of document.querySelectorAll('[id]')) ids.set(e.id, (ids.get(e.id) ?? 0) + 1);
  for (const [id, n] of ids) if (n > 1) out.push({ rule: 'id', at: `#${id}`, text: '', more: `${n} times` });
  return out;
}
