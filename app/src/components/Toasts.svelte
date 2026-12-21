<script lang="ts">
  import { flip } from 'svelte/animate';
  import { fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import Icon from './Icon.svelte';
  const icons = { info: 'dot', ok: 'check', warn: 'alert', error: 'alert' } as const;
</script>

<div class="toasts" role="status" aria-live="polite">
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
    bottom: 16px;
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
  .t-ok :global(.icon:first-child) {
    color: var(--ok);
  }
  .t-warn :global(.icon:first-child) {
    color: var(--warn);
  }
  .t-error :global(.icon:first-child) {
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
    padding: 3px;
    border-radius: 4px;
  }
  button:hover {
    color: var(--text);
    background: var(--bg-3);
  }
</style>
