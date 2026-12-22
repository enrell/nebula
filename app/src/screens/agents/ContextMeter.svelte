<script lang="ts">
  // How full the agent's context is: a ring in the composer, and what fills it, the plan's limits and Compact on a click
  import { fly } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import { tokens, until } from '../../lib/format';
  import type { Agent, Limit } from '../../lib/types';
  import { engineName } from '../../lib/engine';
  import { watch } from '../../lib/watch.svelte';

  let { agent }: { agent: Agent } = $props();
  let open = $state(false);
  let compacting = $state(false);
  const use = $derived(agent.context ?? null);
  const pct = $derived(use?.percentage ?? (use?.max ? (use.total * 100) / use.max : null));
  const level = $derived(pct === null ? 'ok' : pct >= 85 ? 'bad' : pct >= 65 ? 'warn' : 'ok');
  const parts = $derived([...(use?.categories ?? [])].filter((c) => c.kind === 'used' && c.tokens > 0).sort((a, b) => b.tokens - a.tokens));
  const most = $derived(parts[0]?.tokens ?? 1);
  const busy = $derived(agent.activity.state === 'working');
  const R = 6;
  const LEN = 2 * Math.PI * R;

  // asked again each time the agent stops: that is when it changed
  watch(() => [agent.session, agent.model, busy, app.ws?.server.status], () => {
    if (!busy) void app.loadContext(agent.session);
  });

  const windows = $derived.by(() => {
    if (agent.engine === 'opencode') return [];
    const w = app.snap?.[agent.engine].limits?.unifiedWindows ?? {};
    const names: Record<string, string> = { five_hour: '5 hours', seven_day: 'Week' };
    return Object.entries(w)
      .filter(([k, v]) => names[k] && typeof (v as Limit).utilization === 'number')
      .map(([k, v]) => ({ name: names[k], pct: Math.round((v as Limit).utilization! * 100), resets: (v as Limit).resetsAt }));
  });

  async function compact() {
    compacting = true;
    open = false;
    await app.run('agent.compact', { session: agent.session });
    compacting = false;
    void app.loadContext(agent.session);
  }
</script>

{#if use || windows.length}
  <div class="ctx">
    <button class="trigger l-{level}" onclick={() => (open = !open)} aria-expanded={open} aria-label="Context: {pct === null ? 'size unknown' : `${Math.round(pct)}% used`}" title={use ? `${tokens(use.total)}${use.max ? ` of ${tokens(use.max)}` : ''} tokens of context used` : 'Context and limits'}>
      <svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true">
        <circle cx="8" cy="8" r={R} class="track" />
        <circle cx="8" cy="8" r={R} class="fill" stroke-dasharray={LEN} stroke-dashoffset={LEN * (1 - Math.min(100, Math.max(pct ?? 0, use ? 2 : 0)) / 100)} />
      </svg>
      {#if pct !== null}<span>{pct < 1 ? '<1' : Math.round(pct)}%</span>{/if}
    </button>
    {#if open}
      <div class="pop" role="dialog" aria-label="Context" transition:fly={{ y: 4, duration: 130 }}>
        {#if use}
          <div class="top"><span class="t">Context</span><span class="mono">{tokens(use.total)}{#if use.max}{' '}<span class="faint">of {tokens(use.max)}</span>{/if}</span></div>
          {#if parts.length}
            <ul>
              {#each parts.slice(0, 8) as p (p.name)}
                <li><span class="ellipsis">{p.name}</span><span class="bar"><span style="width: {(p.tokens * 100) / most}%"></span></span><span class="mono faint">{tokens(p.tokens)}</span></li>
              {/each}
            </ul>
          {:else}
            <p class="faint">What fills it shows after its next answer.</p>
          {/if}
        {/if}
        {#if windows.length}
          <div class="top lim"><span class="t">{engineName(agent.engine)} plan</span><span class="faint">{(agent.engine !== 'opencode' && app.snap?.[agent.engine].plan) || ''}</span></div>
          <ul>
            {#each windows as w (w.name)}
              <li title={w.resets ? `Starts again ${until(w.resets * 1000)}` : ''}><span>{w.name}</span><span class="bar" class:hot={w.pct >= 85}><span style="width: {Math.min(100, w.pct)}%"></span></span><span class="mono faint">{w.pct}%</span></li>
            {/each}
          </ul>
        {/if}
        {#if use}
          <button class="compact" onclick={compact} disabled={busy || compacting} title="Replaces the conversation so far with a summary of it, which frees the context">{compacting ? 'Compacting…' : busy ? 'Compact when it stops' : 'Compact now'}</button>
        {/if}
      </div>
    {/if}
  </div>
{/if}

<svelte:window onclick={(e) => open && !e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains('ctx')) && (open = false)} />

<style>
  .ctx {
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
    color: var(--text-3);
    font-size: var(--text-xs);
    font-variant-numeric: tabular-nums;
  }
  .trigger:hover,
  .trigger[aria-expanded='true'] {
    background: var(--hover);
    color: var(--text);
  }
  circle {
    fill: none;
    stroke-width: 2;
  }
  .track {
    stroke: var(--line-3);
  }
  .fill {
    stroke: var(--text-2);
    stroke-linecap: round;
    transform: rotate(-90deg);
    transform-origin: 8px 8px;
    transition: stroke-dashoffset 500ms var(--ease);
  }
  .l-warn,
  .l-warn .fill {
    color: var(--needs);
    stroke: var(--needs);
  }
  .l-bad,
  .l-bad .fill {
    color: var(--bad);
    stroke: var(--bad);
  }
  .pop {
    position: absolute;
    right: 0;
    bottom: 30px;
    z-index: 30;
    width: 290px;
    padding: 12px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    font-size: var(--text-sm);
  }
  .top {
    display: flex;
    justify-content: space-between;
    margin-bottom: 8px;
  }
  .top.lim {
    margin-top: 14px;
  }
  .t {
    font-weight: 500;
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  li {
    display: grid;
    grid-template-columns: 96px 1fr 44px;
    align-items: center;
    gap: 8px;
    color: var(--text-2);
  }
  li .mono {
    text-align: right;
    font-size: var(--text-xs);
  }
  .bar {
    height: 4px;
    border-radius: 2px;
    background: var(--bg-4);
    overflow: hidden;
  }
  .bar span {
    display: block;
    height: 100%;
    border-radius: 2px;
    background: var(--text-3);
    transition: width 400ms var(--ease);
  }
  .bar.hot span {
    background: var(--bad);
  }
  p {
    margin: 0;
  }
  .compact {
    width: 100%;
    height: 28px;
    margin-top: 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
  }
  .compact:hover:not(:disabled) {
    background: var(--hover);
  }
  .compact:disabled {
    color: var(--text-3);
  }
  @container composer (max-width: 600px) {
    .ctx {
      position: static;
    }
    .pop {
      right: 8px;
      bottom: 40px;
      max-width: calc(100% - 16px);
    }
  }
</style>
