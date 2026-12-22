import { describe, expect, it } from 'vitest';
import { touched } from './recent';
import type { Item } from './types';

describe('what a session touched', () => {
  it('finds files, links and pull requests, newest first, once each', () => {
    const items: Item[] = [
      { id: '1', kind: 'tool', time: 1, name: 'read', input: { filePath: '/w/src/auth/refresh.ts' }, title: 'src/auth/refresh.ts' },
      { id: '2', kind: 'text', time: 2, text: 'See https://github.com/acme/app/pull/42. Also https://docs.example.com/x, and again https://docs.example.com/x' },
      { id: '3', kind: 'tool', time: 3, name: 'edit', input: { filePath: '/w/src/auth/refresh.ts' } },
      { id: '4', kind: 'tool', time: 4, name: 'bash', input: { command: 'curl https://api.example.com/v2/me' } },
    ];
    const t = touched(items);
    expect(t.map((x) => [x.kind, x.label])).toEqual([
      ['link', 'api.example.com/v2/me'],
      ['file', 'auth/refresh.ts'],
      ['pr', 'github.com/acme/app/pull/42'],
      ['link', 'docs.example.com/x'],
    ]);
  });
});
