// Text as it is written. Models send it in bursts; here it is shown at an even pace, as Markdown from its first word:
// how much of it shows (Pace), and which part of the Markdown can still change (Blocks, mend).
import { marked } from 'marked';

/** How much of a text shows, frame by frame: as fast as it comes, never far behind, without jumps */
export class Pace {
  /** characters shown, as a fraction of one is kept between frames */
  at: number;
  private speed = 60;
  constructor(at = 0) {
    this.at = at;
  }

  /** `total`: characters there are; `done`: no more will come */
  step(ms: number, total: number, done: boolean): number {
    const dt = Math.min(ms, 100) / 1000;
    const left = total - this.at;
    if (left <= 0) {
      this.at = total;
      return total;
    }
    // back from another window, or a long text at once: only its end is worth watching
    if (left > 1600) this.at = total - 400;
    const wanted = Math.max(45, left / (done ? 0.16 : 0.42));
    this.speed += (wanted - this.speed) * Math.min(1, dt * (wanted > this.speed ? 10 : 5));
    this.at = Math.min(total, this.at + this.speed * dt);
    return Math.floor(this.at);
  }
}

/** Markdown read as it grows: blocks that ended are read once, the last one again each time */
export class Blocks {
  private kept = '';
  closed: string[] = [];
  open = '';

  read(text: string): void {
    if (!text.startsWith(this.kept)) {
      this.kept = '';
      this.closed = [];
    }
    const tokens = marked.lexer(text.slice(this.kept.length));
    let last = tokens.length - 1;
    while (last > 0 && tokens[last].type === 'space') last--;
    for (const t of tokens.slice(0, Math.max(0, last))) {
      if (t.type !== 'space') this.closed.push(t.raw);
      this.kept += t.raw;
    }
    this.open = text.slice(this.kept.length);
  }
}

/** The block being written, with what it has open closed, so its marks never show as characters and then vanish */
export function mend(raw: string): string {
  // code: all of it is text, but the fence that is about to close it
  if (/^\s*(`{3,}|~{3,})/.test(raw)) return raw.replace(/\n(`{1,2}|~{1,2})$/, '');
  // a table shows once the line under its names is whole
  if (/^\s*\|/.test(raw) && !/^\s*\|[^\n]*\n[ \t|:-]+\n/.test(raw)) return '';
  let s = raw
    // a line that so far is only a mark: a bullet, a number, a heading, a quote, a box, a rule or a fence
    .replace(/(^|\n)[ \t]*(?:(?:[-*+]|\d{1,3}[.)]?)(?:[ \t]+\[[ xX]?\]?)?|#{1,6}|>|[-=*_]{2,}|[`~]{1,2})[ \t]*$/, '$1');
  // marks pair up inside a paragraph, a list item or a cell: the last one is what grows
  const from = Math.max(s.lastIndexOf('\n\n') + 1, s.search(/\n[ \t]*(?:[-*+]|\d+[.)]|>)[ \t][^\n]*$/) + 1, /^\s*\|/.test(s) ? s.lastIndexOf('|') + 1 : 0);
  const mark = s.slice(from).match(/^[ \t]*(?:[-*+]|\d+[.)])[ \t]+/)?.[0].length ?? 0;
  s = s.slice(0, from + mark) + inline(s.slice(from + mark));
  return s;
}

function inline(s: string): string {
  const open: { c: string; n: number }[] = [];
  let i = 0;
  while (i < s.length) {
    const c = s[i];
    if (c === '\\') {
      if (i === s.length - 1) return inline(s.slice(0, i));
      i += 2;
    } else if (c === '`') {
      const run = s.slice(i).match(/^`+/)![0];
      const rest = s.slice(i + run.length);
      const end = rest.search(new RegExp('(?<!`)' + run + '(?!`)'));
      if (end < 0) {
        const code = rest.replace(/`+$/, '');
        if (!code.trim()) return inline(s.slice(0, i));
        return s.slice(0, i) + run + code + run + closers(open);
      }
      i += run.length * 2 + end;
    } else if (c === '[') {
      const whole = s.slice(i).match(/^\[[^\]\n]*\]\([^)\n]*\)/);
      // still without its address: its words (an image has none to show)
      const part = s.slice(i).match(/^\[([^\]\n]*)(?:\](?:\([^)\n]*)?)?$/);
      if (whole) i += whole[0].length;
      else if (part) {
        const image = s[i - 1] === '!';
        s = image ? s.slice(0, i - 1) : s.slice(0, i) + part[1];
        if (image) break;
      } else i++;
    } else if (c === '*' || c === '_' || c === '~') {
      const n = s.slice(i).match(c === '*' ? /^\*+/ : c === '_' ? /^_+/ : /^~+/)![0].length;
      const before = s[i - 1] ?? ' ';
      const after = s[i + n];
      const word = (x: string) => /[\p{L}\p{N}]/u.test(x);
      const top = open.at(-1);
      const all = open.filter((o) => o.c === c).reduce((sum, o) => sum + o.n, 0);
      if (after === undefined) {
        // the last thing there is: it ends what is open, or it says nothing yet
        if (!(top?.c === c && n === all && /\S/.test(before))) return inline(s.slice(0, i));
        close(open, c, n);
      } else if (top?.c === c && /\S/.test(before) && (c !== '_' || !word(after))) close(open, c, n);
      else if (/\S/.test(after) && (c !== '_' || !word(before)) && (c !== '~' || n === 2)) open.push({ c, n });
      i += n;
    } else i++;
  }
  const kept = s.trimEnd();
  return open.length ? kept + closers(open) : s;
}

function close(open: { c: string; n: number }[], c: string, n: number) {
  while (n > 0 && open.at(-1)?.c === c) {
    const top = open.at(-1)!;
    const less = Math.min(n, top.n);
    n -= less;
    top.n -= less;
    if (!top.n) open.pop();
  }
}

const closers = (open: { c: string; n: number }[]) => [...open].reverse().map((o) => o.c.repeat(o.n)).join('');
