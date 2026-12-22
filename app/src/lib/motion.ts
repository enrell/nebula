// The movements every screen uses. Svelte runs its transitions by itself, out of reach of the stylesheet's rule for
// reduced motion: here they last nothing when Appearance, or the system, asks for less of it.
import { flip as sFlip } from 'svelte/animate';
import * as t from 'svelte/transition';

/** as reducedMotion() in look.ts, read from the page */
export function still(): boolean {
  const m = document.documentElement.dataset.motion;
  return m === 'reduce' || (m !== 'full' && matchMedia('(prefers-reduced-motion: reduce)').matches);
}

const NONE = { duration: 0, delay: 0 };
const calm =
  <P>(move: (n: Element, p?: P) => t.TransitionConfig) =>
  (n: Element, p?: P): t.TransitionConfig =>
    still() ? NONE : move(n, p);

export const fade = calm(t.fade);
export const fly = calm(t.fly);
export const slide = calm(t.slide);
export const scale = calm(t.scale);

export const flip: typeof sFlip = (n, at, p) => (still() ? NONE : sFlip(n, at, p));

export function crossfade(p: Parameters<typeof t.crossfade>[0]): ReturnType<typeof t.crossfade> {
  const [send, receive] = t.crossfade(p);
  const quiet =
    (move: typeof send): typeof send =>
    (n, k) => {
      const go = move(n, k);
      return () => (still() ? NONE : go());
    };
  return [quiet(send), quiet(receive)];
}
