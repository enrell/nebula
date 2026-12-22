// A row wider than its place (tabs, steps, filters): the wheel moves it, and the sides that hide some of it say so
// (.strip in base.css fades them). `keep`: a selector for what should stay in view.
import { still } from './motion';

export function strip(el: HTMLElement, keep?: string) {
  const mark = () => {
    el.toggleAttribute('data-left', el.scrollLeft > 1);
    el.toggleAttribute('data-right', el.scrollLeft + el.clientWidth < el.scrollWidth - 1);
  };
  const show = () => {
    if (keep) el.querySelector(keep)?.scrollIntoView({ inline: 'nearest', block: 'nearest', behavior: still() ? 'auto' : 'smooth' });
    mark();
  };
  const wheel = (e: WheelEvent) => {
    if (e.deltaX || el.scrollWidth <= el.clientWidth) return;
    // a list inside it that goes up and down keeps the wheel
    for (let x = e.target as HTMLElement | null; x && x !== el; x = x.parentElement) if (x.scrollHeight > x.clientHeight + 1 && getComputedStyle(x).overflowY === 'auto') return;
    e.preventDefault();
    el.scrollLeft += e.deltaY;
  };
  el.addEventListener('scroll', mark, { passive: true });
  el.addEventListener('wheel', wheel, { passive: false });
  const size = new ResizeObserver(show);
  size.observe(el);
  const inside = new MutationObserver(mark);
  inside.observe(el, { childList: true });
  return {
    update(next?: string) {
      keep = next;
      // after what is selected was drawn
      queueMicrotask(show);
    },
    destroy() {
      size.disconnect();
      inside.disconnect();
      el.removeEventListener('scroll', mark);
      el.removeEventListener('wheel', wheel);
    },
  };
}
