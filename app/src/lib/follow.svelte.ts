// A conversation that grows: its end stays in view, gliding, until the person scrolls up to read
import { still } from './motion';

const NEAR = 48;

export class Follow {
  /** the end is in view, and stays there */
  on = $state(true);
  private box?: HTMLElement;
  private frame = 0;
  private top = 0;
  /** the person has the pointer down on it, or last touched it then */
  private held = false;
  /** how tall it all was at the last scroll */
  private size = 0;
  private asked = -1e9;
  private started = 0;

  /** `use:` it on the element that scrolls; what grows is its first child */
  attach = (box: HTMLElement) => {
    this.box = box;
    this.started = performance.now();
    this.on = true;
    const grew = new ResizeObserver(() => this.on && this.glide());
    grew.observe(box);
    if (box.firstElementChild) grew.observe(box.firstElementChild);
    // the browser moves it too, when something above folds or the window changes: what counts is the person's hand, or a
    // move while nothing changed size (a scrollbar being dragged is not always told)
    const scrolled = () => {
      const left = box.scrollHeight - box.scrollTop - box.clientHeight;
      const size = box.scrollHeight + box.clientHeight;
      const theirs = this.held || performance.now() - this.asked < 700 || size === this.size;
      this.size = size;
      if (left < NEAR) {
        if (!this.on && !(theirs && box.scrollTop < this.top)) this.on = true;
      } else if (theirs && box.scrollTop < this.top - 1) this.stop();
      this.top = box.scrollTop;
    };
    const touched = () => (this.asked = performance.now());
    // the wheel says it before the gliding can take it back
    const wheel = (e: WheelEvent) => {
      touched();
      if (e.deltaY < 0 && box.scrollTop > 0) this.stop();
    };
    const down = () => (this.held = true);
    const up = () => {
      if (this.held) touched();
      this.held = false;
    };
    const on = [
      [box, 'scroll', scrolled],
      [box, 'wheel', wheel],
      [box, 'keydown', touched],
      [box, 'touchmove', touched],
      [box, 'pointerdown', down],
      [window, 'pointerup', up],
      [window, 'pointercancel', up],
    ] as [EventTarget, string, EventListener][];
    for (const [target, name, fn] of on) target.addEventListener(name, fn, { passive: true });
    this.jump();
    return {
      destroy: () => {
        cancelAnimationFrame(this.frame);
        grew.disconnect();
        for (const [target, name, fn] of on) target.removeEventListener(name, fn);
      },
    };
  };

  private stop() {
    this.on = false;
    cancelAnimationFrame(this.frame);
    this.frame = 0;
  }

  /** the person goes to read something further up */
  leave() {
    this.asked = performance.now();
    this.stop();
  }

  jump() {
    this.on = true;
    if (this.box) this.box.scrollTop = this.box.scrollHeight;
  }

  /** back to the end */
  end() {
    this.on = true;
    this.glide(true);
  }

  private glide(asked = false) {
    const box = this.box;
    if (!box || this.frame) return;
    const gap = box.scrollHeight - box.clientHeight - box.scrollTop;
    // just opened, or far away: there at once
    if (still() || performance.now() - this.started < 700 || (!asked && gap > box.clientHeight)) return void (box.scrollTop = box.scrollHeight);
    if (gap > box.clientHeight * 1.5) box.scrollTop = box.scrollHeight - box.clientHeight * 2.5;
    let at = box.scrollTop;
    let last = performance.now();
    const tick = (now: number) => {
      this.frame = 0;
      if (!this.on) return;
      const goal = box.scrollHeight - box.clientHeight;
      const left = goal - at;
      if (left <= 0.5) return void (box.scrollTop = goal);
      at += Math.max(left * (1 - Math.exp(-(now - last) / 90)), 0.3);
      last = now;
      box.scrollTop = at;
      this.frame = requestAnimationFrame(tick);
    };
    this.frame = requestAnimationFrame(tick);
  }
}
