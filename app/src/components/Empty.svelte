<script lang="ts">
  // A place with nothing in it yet: what will be here, how it gets here, and what to do about it
  import type { Snippet } from 'svelte';
  import { fade } from '../lib/motion';
  import Icon from './Icon.svelte';
  let { icon, title, children, actions }: { icon: string; title: string; children?: Snippet; actions?: Snippet } = $props();
</script>

<div class="empty" in:fade={{ duration: 160 }}>
  <Icon name={icon} size={22} stroke={1.5} />
  <h3>{title}</h3>
  {#if children}<p>{@render children()}</p>{/if}
  {#if actions}<div class="actions">{@render actions()}</div>{/if}
</div>

<style>
  .empty {
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    min-height: min(100%, 420px);
    max-width: 380px;
    margin: 0 auto;
    padding: 32px 24px;
    color: var(--text-3);
    text-align: center;
  }
  h3 {
    margin: 12px 0 4px;
    color: var(--text);
    font-size: var(--text-md);
    font-weight: 600;
  }
  p {
    margin: 0;
    font-size: var(--text-sm);
    line-height: 1.55;
    overflow-wrap: anywhere;
    text-wrap: pretty;
  }
  .actions {
    display: flex;
    flex-wrap: wrap;
    justify-content: center;
    gap: 6px;
    margin-top: 14px;
  }
</style>
