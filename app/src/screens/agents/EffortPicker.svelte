<script lang="ts">
  // How hard the agent's model thinks: opencode's variants of it (low, high, max…), shown only for models that have them
  import { fly } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import type { Agent } from '../../lib/types';
  import Icon from '../../components/Icon.svelte';

  let { agent }: { agent: Agent } = $props();
  let open = $state(false);
  const model = $derived(app.modelOf(agent));
  const variants = $derived(model?.variants ?? []);
  const current = $derived(agent.model?.variant ?? '');

  async function pick(v: string) {
    open = false;
    if (!model) return;
    await app.run('agent.model', { session: agent.session, model: { id: model.id, providerID: model.providerID, ...(v ? { variant: v } : {}) } });
  }
</script>

{#if variants.length}
  <div class="effort">
    <button class="trigger" onclick={() => (open = !open)} aria-expanded={open} title="How hard {model?.name} thinks (its effort)">
      <Icon name="bolt" size={12} /><span>{current || 'Default'}</span><Icon name="chevron-down" size={11} />
    </button>
    {#if open}
      <div class="pop" role="menu" aria-label="Effort" transition:fly={{ y: 4, duration: 130 }}>
        <button role="menuitemradio" aria-checked={!current} class:on={!current} onclick={() => pick('')}>Default</button>
        {#each variants as v (v)}
          <button role="menuitemradio" aria-checked={current === v} class:on={current === v} onclick={() => pick(v)}>{v}</button>
        {/each}
      </div>
    {/if}
  </div>
{/if}

<!-- the path as it was when the click began: what the click replaced still counts as inside -->
<svelte:window onclick={(e) => open && !e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains('effort')) && (open = false)} />

<style>
  .effort {
    position: relative;
    flex: none;
  }
  .trigger {
    display: flex;
    align-items: center;
    gap: 5px;
    height: 24px;
    padding: 0 6px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
    text-transform: capitalize;
  }
  .trigger:hover,
  .trigger[aria-expanded='true'] {
    background: var(--hover);
    color: var(--text);
  }
  .pop {
    position: absolute;
    right: 0;
    bottom: 30px;
    z-index: 30;
    min-width: 140px;
    padding: 4px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    display: flex;
    flex-direction: column;
  }
  .pop button {
    height: 28px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
    text-transform: capitalize;
  }
  .pop button:hover {
    background: var(--hover);
  }
  .pop button.on {
    background: var(--bg-4);
  }
  @container composer (max-width: 600px) {
    .effort {
      position: static;
    }
    .pop {
      right: 8px;
      bottom: 40px;
      max-width: calc(100% - 16px);
    }
  }
</style>
