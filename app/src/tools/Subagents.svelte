<script lang="ts">
  // Every subagent the agent launched, running first, then done: a click opens its conversation
  import { slide } from 'svelte/transition';
  import { app } from '../lib/app.svelte';
  import { duration } from '../lib/format';
  import Icon from '../components/Icon.svelte';

  const agent = $derived(app.agent);
  const subs = $derived(agent?.subagents ?? []);
  const groups = $derived([
    { id: 'running', label: 'Running', list: subs.filter((s) => s.status === 'running') },
    { id: 'done', label: 'Done', list: subs.filter((s) => s.status === 'completed') },
    { id: 'failed', label: 'Failed or stopped', list: subs.filter((s) => s.status !== 'running' && s.status !== 'completed') },
  ].filter((g) => g.list.length));
  let closed = $state<Record<string, boolean>>({});
  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 1000);
    return () => clearInterval(t);
  });
</script>

<div class="subs scroll">
  {#each groups as g (g.id)}
    <button class="ghead" onclick={() => (closed[g.id] = !closed[g.id])} aria-expanded={!closed[g.id]}>
      <Icon name={closed[g.id] ? 'chevron-right' : 'chevron-down'} size={12} /> {g.label} <span class="faint n">{g.list.length}</span>
    </button>
    {#if !closed[g.id]}
      <ul transition:slide={{ duration: 160 }}>
        {#each g.list as s (s.session)}
          <li>
            <button class="row" class:on={app.sub === s.session} onclick={() => app.openSub(s.session)}>
              {#if s.status === 'running'}<span class="spin" aria-hidden="true"></span>{/if}
              <span class="title ellipsis">{s.description || s.title}</span>
              <span class="faint kind">{s.agent}</span>
              <span class="faint mono t">{duration((s.completed ?? now) - s.started)}</span>
            </button>
          </li>
        {/each}
      </ul>
    {/if}
  {:else}
    <p class="empty faint">{agent ? `${agent.name} launched no subagent yet. Ask it to split the work: “use subagents to…”.` : 'Open an agent to see its subagents.'}</p>
  {/each}
</div>

<style>
  .subs {
    height: 100%;
    overflow-y: auto;
    padding: 8px;
  }
  ul {
    list-style: none;
    margin: 0 0 8px;
    padding: 0;
  }
  .ghead {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 7px;
    height: 32px;
    padding: 0 10px;
    border: 0;
    border-radius: var(--radius);
    background: var(--raised);
    color: var(--text);
    font-weight: 500;
    text-align: left;
  }
  .n {
    font-weight: 400;
    font-size: var(--text-sm);
  }
  .row {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 9px;
    height: 34px;
    padding: 0 10px 0 30px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
  }
  .row:hover,
  .row.on {
    background: var(--hover);
  }
  .title {
    min-width: 0;
  }
  .kind {
    flex: 1;
    font-size: var(--text-sm);
  }
  .t {
    font-size: 11px;
  }
  .spin {
    position: absolute;
    margin-left: -18px;
    width: 9px;
    height: 9px;
    border-radius: 50%;
    border: 1.5px solid var(--line-3);
    border-top-color: var(--accent);
    animation: spin 0.7s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .empty {
    padding: 24px 12px;
    font-size: var(--text-sm);
    text-align: center;
  }
</style>
