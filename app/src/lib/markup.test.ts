import { describe, expect, it } from 'vitest';
import { moved, named, rectOf, slip, within } from './markup';

describe('marks on an image', () => {
  it('a rectangle from any two corners, inside the picture', () => {
    expect(rectOf([10, 20], [4, 50])).toEqual({ x: 4, y: 20, w: 6, h: 30 });
    expect(within({ x: -5, y: 90, w: 50, h: 50 }, 100, 100)).toEqual({ x: 0, y: 90, w: 45, h: 10 });
    expect(within({ x: 200, y: 0, w: 5, h: 5 }, 100, 100)).toEqual({ x: 99, y: 0, w: 1, h: 5 });
  });
  it('a crop is moved whole, or by a corner that may cross the other', () => {
    const r = { x: 10, y: 10, w: 20, h: 20 };
    expect(moved(r, '', 200, -50, 100, 100)).toEqual({ x: 80, y: 0, w: 20, h: 20 });
    expect(moved(r, 'se', 5, 5, 100, 100)).toEqual({ x: 10, y: 10, w: 25, h: 25 });
    expect(moved(r, 'nw', 40, 0, 100, 100)).toEqual({ x: 30, y: 10, w: 20, h: 20 });
  });
  it('a click that did not move marks nothing', () => {
    expect(slip({ kind: 'box', from: [5, 5], to: [6, 6], color: '' }, 800, 600)).toBe(true);
    expect(slip({ kind: 'arrow', from: [5, 5], to: [60, 6], color: '' }, 800, 600)).toBe(false);
    expect(slip({ kind: 'text', at: [0, 0], text: ' ', color: '' }, 800, 600)).toBe(true);
  });
  it('is named by what it is', () => {
    expect([named('shot.png', 'image/jpeg'), named('shot.png', 'image/png'), named('a.jpeg', 'image/jpeg')]).toEqual(['shot.jpg', 'shot.png', 'a.jpeg']);
  });
});
