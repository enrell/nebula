import { beforeEach, describe, expect, it, vi } from 'vitest';
import { fade, slide, still } from './motion';

const root = { dataset: {} as Record<string, string> };
const el = {} as Element;

let system = false;
beforeEach(() => {
  system = false;
  vi.stubGlobal('matchMedia', () => ({ matches: system }));
  vi.stubGlobal('document', { documentElement: root });
  vi.stubGlobal('getComputedStyle', () => ({ opacity: '1' }));
  delete root.dataset.motion;
});

describe('motion', () => {
  it('follows the system, unless Appearance says otherwise', () => {
    expect(still()).toBe(false);
    system = true;
    expect(still()).toBe(true);
    root.dataset.motion = 'full';
    expect(still()).toBe(false);
    system = false;
    root.dataset.motion = 'reduce';
    expect(still()).toBe(true);
  });
  it('takes no time when it is still', () => {
    expect(fade(el, { duration: 200 }).duration).toBe(200);
    root.dataset.motion = 'reduce';
    expect(fade(el, { duration: 200, delay: 90 })).toEqual({ duration: 0, delay: 0 });
    expect(slide(el, { duration: 200 })).toEqual({ duration: 0, delay: 0 });
  });
});
