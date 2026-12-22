<script lang="ts">
  import { flip, fly } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import Icon from './Icon.svelte';

  // it never sits on what is there to be pressed: the message box, a question, the buttons at the foot of a dialog
  // (each says so with data-act). It goes above them, one after the other, and back down when they leave.
  const FOOT = 16;
  let list: HTMLElement;
  let foot = $state(FOOT);
  function place() {
    const { offsetHeight: h, offsetWidth: w } = list;
    if (!h) return;
    const left = innerWidth - FOOT - w;
    const acts = [...document.querySelectorAll('[data-act]')].map((e) => e.getBoundingClientRect()).filter((r) => r.height && r.right > left);
    let at = FOOT;
    for (let i = 0; i <= acts.length; i++) {
      const [top, bottom] = [innerHeight - at - h, innerHeight - at];
      const hit = acts.find((r) => r.top < bottom && r.bottom > top);
      if (!hit) break;
      at = innerHeight - hit.top + 8;
    }
    // no room over them
    foot = innerHeight - at - h < 8 ? FOOT : at;
  }
  $effect(() => {
    if (!app.toasts.length) return;
    // on each frame while one shows: a screen changes under it, a message box or a command's output grows, and it moves
    // before that is painted
    let next = 0;
    const each = () => {
      place();
      next = requestAnimationFrame(each);
    };
    each();
    return () => cancelAnimationFrame(next);
  });

  const icons = { info: 'dot', ok: 'check', warn: 'alert', error: 'alert' } as const;
</script>

<div class="toasts" bind:this={list} style="bottom: {foot}px" role="status" aria-live="polite">
  {#each app.toasts as t (t.id)}
    <div class="toast t-{t.level}" animate:flip={{ duration: 180 }} in:fly={{ y: 10, duration: 200, easing: cubicOut }} out:fly={{ x: 16, duration: 160 }}>
      <Icon name={icons[t.level]} size={15} />
      <span class="selectable">{t.text}</span>
      {#if t.action}<button class="act" onclick={() => (t.action!.run(), app.dismiss(t.id))}>{t.action.label}</button>{/if}
      <button aria-label="Dismiss" onclick={() => app.dismiss(t.id)}><Icon name="x" size={13} /></button>
    </div>
  {/each}
</div>

<style>
  .toasts {
    position: fixed;
    right: 16px;
    display: flex;
    flex-direction: column;
    gap: 8px;
    z-index: 80;
    max-width: min(420px, calc(100vw - 32px));
  }
  .toast {
    display: flex;
    align-items: flex-start;
    gap: 10px;
    padding: 10px 10px 10px 12px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    line-height: 1.45;
  }
  .toast :global(.icon) {
    margin-top: 2px;
  }
  .t-ok > :global(.icon) {
    color: var(--ok);
  }
  .t-warn > :global(.icon) {
    color: var(--warn);
  }
  .t-error > :global(.icon) {
    color: var(--bad);
  }
  span {
    flex: 1;
    overflow-wrap: anywhere;
  }
  button {
    border: 0;
    background: transparent;
    color: var(--text-3);
    min-width: 24px;
    min-height: 24px;
    padding: 3px 5px;
    border-radius: var(--radius);
  }
  button:hover {
    color: var(--text);
    background: var(--bg-3);
  }
</style>
