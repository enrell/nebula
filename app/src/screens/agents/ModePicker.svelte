<script lang="ts">
  // What an agent of Claude Code or Antigravity may do without asking (their own permission modes)
  import { fly } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import type { Agent, Mode } from '../../lib/types';
  import { modesOf } from '../../lib/engine';
  import Icon from '../../components/Icon.svelte';

  let { agent }: { agent: Agent } = $props();
  let open = $state(false);
  const MODES = $derived(modesOf(agent.engine));
  const current = $derived(MODES.find((m) => m.id === agent.mode) ?? MODES[0]);

  async function pick(mode: Mode) {
    open = false;
    if (mode !== agent.mode) await app.run('agent.mode', { session: agent.session, mode });
  }
</script>

{#if current}
  <div class="mode">
    <button class="trigger" class:plan={current.id === 'plan'} class:yolo={current.id === 'bypassPermissions'} onclick={() => (open = !open)} aria-expanded={open} aria-label="What it may do: {current.label}" title={current.what}>
      <Icon name="shield" size={12} /><span>{current.label}</span><Icon name="chevron-down" size={11} />
    </button>
    {#if open}
      <div class="pop" role="menu" aria-label="What it may do without asking" transition:fly={{ y: 4, duration: 130 }}>
        {#each MODES as m (m.id)}
          <button role="menuitemradio" aria-checked={current.id === m.id} class:on={current.id === m.id} onclick={() => pick(m.id)}>
            <span class="label">{m.label}{#if current.id === m.id}<Icon name="check" size={12} />{/if}</span>
            <span class="what">{m.what}</span>
          </button>
        {/each}
      </div>
    {/if}
  </div>
{/if}

<svelte:window onclick={(e) => open && !e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains('mode')) && (open = false)} />

<style>
  .mode {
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
    white-space: nowrap;
  }
  .trigger:hover,
  .trigger[aria-expanded='true'] {
    background: var(--hover);
    color: var(--text);
  }
  .trigger.plan {
    color: var(--accent);
  }
  .trigger.yolo {
    color: var(--needs);
  }
  .pop {
    position: absolute;
    right: 0;
    bottom: 30px;
    z-index: 30;
    width: 290px;
    padding: 4px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    display: flex;
    flex-direction: column;
  }
  .pop button {
    display: flex;
    flex-direction: column;
    gap: 2px;
    padding: 7px 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
  }
  .pop button:hover {
    background: var(--hover);
  }
  .pop button.on {
    background: var(--bg-4);
  }
  .label {
    display: flex;
    align-items: center;
    justify-content: space-between;
    font-weight: 500;
  }
  .what {
    color: var(--text-3);
    font-size: var(--text-sm);
    line-height: 1.4;
  }
  @container composer (max-width: 600px) {
    .mode {
      position: static;
    }
    .pop {
      right: 8px;
      bottom: 40px;
      max-width: calc(100% - 16px);
    }
  }
  @container composer (max-width: 480px) {
    .trigger > span {
      display: none;
    }
  }
</style>
