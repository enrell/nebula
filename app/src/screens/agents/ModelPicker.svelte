<script lang="ts">
  import { fly } from 'svelte/transition';
  import { app } from '../../lib/app.svelte';
  import type { Agent, Model } from '../../lib/types';
  import Icon from '../../components/Icon.svelte';

  let { agent }: { agent: Agent } = $props();
  let open = $state(false);
  let q = $state('');
  const models = $derived(
    [...(app.ws?.models ?? [])]
      .filter((m) => !q || `${m.name} ${m.providerID}/${m.id}`.toLowerCase().includes(q.toLowerCase()))
      .sort((a, b) => Number(!!b.free) - Number(!!a.free) || a.name.localeCompare(b.name)),
  );
  const current = $derived(agent.model ?? app.ws?.defaultModel ?? null);
  const label = $derived.by(() => {
    if (!current) return 'Default model';
    const m = app.ws?.models.find((x) => x.id === current.id && x.providerID === current.providerID);
    return m?.name ?? current.id;
  });

  async function pick(m: Model) {
    open = false;
    q = '';
    await app.run('agent.model', { session: agent.session, model: { id: m.id, providerID: m.providerID } });
  }
</script>

<div class="picker">
  <button class="trigger" onclick={() => (open = !open)} aria-expanded={open} title="The model this agent uses">
    <Icon name="sparkle" size={13} />
    <span class="ellipsis">{label}</span>
    <Icon name="chevron-down" size={12} />
  </button>
  {#if open}
    <div class="pop" transition:fly={{ y: -4, duration: 140 }}>
      <!-- svelte-ignore a11y_autofocus -->
      <input placeholder="Search models" bind:value={q} autofocus aria-label="Search models" onkeydown={(e) => e.key === 'Escape' && (open = false)} />
      <ul class="scroll">
        {#each models as m (m.providerID + '/' + m.id)}
          <li>
            <button class:on={current?.id === m.id && current?.providerID === m.providerID} onclick={() => pick(m)}>
              <span class="ellipsis">{m.name}</span>
              {#if m.free}<span class="free">free</span>{/if}
              <span class="prov faint mono">{m.providerID}</span>
            </button>
          </li>
        {:else}
          <li class="faint none">No model matches</li>
        {/each}
      </ul>
    </div>
  {/if}
</div>

<svelte:window onclick={(e) => open && !(e.target as HTMLElement).closest('.picker') && (open = false)} />

<style>
  .picker {
    position: relative;
  }
  .trigger {
    display: flex;
    align-items: center;
    gap: 6px;
    max-width: 220px;
    height: 28px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .trigger:hover {
    color: var(--text);
    background: var(--bg-2);
  }
  .pop {
    position: absolute;
    right: 0;
    top: 32px;
    z-index: 25;
    width: 320px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    overflow: hidden;
  }
  input {
    width: 100%;
    height: 34px;
    padding: 0 11px;
    border: 0;
    border-bottom: 1px solid var(--line-2);
    background: transparent;
    outline: none;
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 4px;
    max-height: 320px;
  }
  li button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 6px 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
  }
  li button:hover {
    background: var(--bg-4);
  }
  li button.on {
    background: var(--accent-bg);
  }
  .free {
    font-size: 10px;
    font-weight: 600;
    padding: 0 5px;
    border-radius: 6px;
    color: var(--ok);
    background: var(--ok-bg);
  }
  .prov {
    margin-left: auto;
    font-size: 10.5px;
  }
  .none {
    padding: 10px;
    font-size: var(--text-sm);
  }
</style>
