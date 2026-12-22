import { marked } from 'marked';
import { describe, expect, it } from 'vitest';
import { Blocks, mend, Pace } from './stream';

describe('text as it is written', () => {
  it('shows bursts at an even pace, and never falls behind', () => {
    const p = new Pace();
    let total = 0;
    let before = 0;
    let most = 0;
    let far = 0;
    for (let f = 0; f < 600; f++) {
      // 40 characters every 200 ms
      if (f % 12 === 0) total += 40;
      const at = p.step(1000 / 60, total, false);
      expect(at).toBeGreaterThanOrEqual(before);
      if (f > 120) (most = Math.max(most, at - before)), (far = Math.max(far, total - at));
      before = at;
    }
    expect(most).toBeLessThanOrEqual(6);
    expect(far).toBeLessThan(160);
    let frames = 0;
    while (p.step(1000 / 60, total, true) < total) frames++;
    expect(frames).toBeLessThan(45);
  });

  it('catches up at once after an absence', () => {
    const p = new Pace(10);
    expect(p.step(16, 9000, false)).toBeGreaterThan(8500);
  });

  it('reads ended blocks once', () => {
    const b = new Blocks();
    const text = '# Title\n\nOne *two*.\n\n- a\n- b\n\n```js\nlet x;\n\nlet y;\n```\n\nEnd';
    for (let i = 1; i <= text.length; i++) b.read(text.slice(0, i));
    expect(b.closed.map((x) => x.trim())).toEqual(['# Title', 'One *two*.', '- a\n- b', '```js\nlet x;\n\nlet y;\n```']);
    expect(b.open).toBe('End');
    b.read('Another');
    expect([b.closed, b.open]).toEqual([[], 'Another']);
  });

  it('never shows a mark as a character, whatever the prefix', () => {
    const text = [
      '## What **fails**',
      'The refresh never sends **`x-device-sig`**, so *every* `POST /auth` is a ***real*** 401 (see [the docs](https://a.b/c)). It is ~~not~~ random.',
      '- **One**: `a` and *b*\n- [ ] two\n  - nested `c`\n* three',
      '1. first\n2. **second**',
      '| window | success |\n|---|:--:|\n| **0** | `1` |',
      '```http\nPOST /x\n\nGET /y\n```',
      '~~~\nplain\n~~~',
      '> quoted **words**',
      '---',
      'The end, `done`.',
    ].join('\n\n');
    const b = new Blocks();
    const bad: string[] = [];
    let before = 0;
    for (let i = 1; i <= text.length; i++) {
      b.read(text.slice(0, i));
      const words = [...b.closed, mend(b.open)].map((x) => marked.parse(x) as string).join('').replace(/<[^>]+>/g, '');
      if (/[*`~|[\]]|\]\(|^#|\n[-#]+\s*$/.test(words)) bad.push(text.slice(Math.max(0, i - 30), i));
      // nothing that showed goes away again
      const n = words.replace(/\s/g, '').length;
      if (n < before - 1) bad.push(`shrinks: ${text.slice(Math.max(0, i - 30), i)}`);
      before = n;
    }
    expect(bad).toEqual([]);
  });

  it('closes what is open', () => {
    expect(mend('It is **very')).toBe('It is **very**');
    expect(mend('It is **very*')).toBe('It is **very**');
    expect(mend('It is **very** and')).toBe('It is **very** and');
    expect(mend('It is **')).toBe('It is ');
    expect(mend('run `npm ci')).toBe('run `npm ci`');
    expect(mend('run `')).toBe('run ');
    expect(mend('sends **`x-dev')).toBe('sends **`x-dev`**');
    expect(mend('sends **`')).toBe('sends ');
    expect(mend('sends **`x`*')).toBe('sends **`x`**');
    expect(mend('an *`x')).toBe('an *`x`*');
    expect(mend('2 * 3 is 6')).toBe('2 * 3 is 6');
    expect(mend('an *odd')).toBe('an *odd*');
    expect(mend('see [the docs](https://exa')).toBe('see the docs');
    expect(mend('see [the do')).toBe('see the do');
    expect(mend('see [the docs](https://a.b)')).toBe('see [the docs](https://a.b)');
    expect(mend('- one\n- ')).toBe('- one\n');
    expect(mend('- one\n- *two')).toBe('- one\n- *two*');
    expect(mend('| a | b |')).toBe('');
    expect(mend('| a | b |\n|---|---|\n| 1')).toBe('| a | b |\n|---|---|\n| 1');
    expect(mend('Words\n--').trim()).toBe('Words');
    expect(mend('```js\nconst a = `x')).toBe('```js\nconst a = `x');
  });
});
