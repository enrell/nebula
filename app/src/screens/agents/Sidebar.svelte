<script lang="ts">
  import { flip } from 'svelte/animate';
  import { fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { tokens } from '../../lib/format';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import StateLabel from '../../components/StateLabel.svelte';
  import Icon from '../../components/Icon.svelte';

  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 5000);
    return () => clearInterval(t);
  });
  const MAX = 8;
  const mac = typeof navigator !== 'undefined' && /Mac/.test(navigator.platform);
</script>

<aside class="sidebar" aria-label="Agents">
  <div class="head">
    <span class="label">Agents</span>
    {#if app.agents.length}<span class="faint count" title="nebula runs up to {MAX} agents at once">{app.agents.length} · max {MAX}</span>{/if}
    <button class="add" aria-label="New agent" title="New agent (Ctrl+N); with options: Ctrl+Shift+N" onclick={() => app.quickAgent()} disabled={app.agents.length >= MAX}>
      <Icon name="plus" size={15} />
    </button>
  </div>
  <ul class="list scroll" class:many={app.agents.length > 4}>
    {#each app.agents as a, i (a.session)}
      {@const done = a.playbook ? a.playbook.steps.filter((s) => s.state === 'done').length : 0}
      {@const on = app.selected === a.session}
      <li animate:flip={{ duration: 200 }} in:fly={{ y: 6, duration: 220, easing: cubicOut }}>
        <button class="card" class:on style="--c: var(--agent-{a.color % 8})" onclick={() => app.select(a.session)} aria-current={on ? 'true' : undefined}>
          <span class="top">
            <AgentBadge letter={a.letter} color={a.color} pulse={a.activity.state === 'working'} />
            <span class="name ellipsis">{a.name}</span>
            {#if app.hasNews(a.session)}<span class="news" title="Its summary changed since you last looked" aria-label="new"></span>{/if}
            <kbd class="key" title="Alt+{i + 1}">{mac ? '⌥' : 'Alt '}{i + 1}</kbd>
          </span>
          {#if a.goal}<span class="goal ellipsis" title={a.goal}>{a.goal}</span>{/if}
          {#key a.summary}
            <span class="doing" class:open={on} class:placeholder={!a.summary} in:fly={{ y: 3, duration: 260, easing: cubicOut }}>
              {a.summary || (a.goal ? 'Waiting for its first message.' : 'New: give it its task.')}
            </span>
          {/key}
          {#if a.playbook}
            <span class="pb" title="{a.playbook.name}: {done} of {a.playbook.steps.length} steps">
              <Icon name="book" size={12} />
              <span class="ellipsis">{a.playbook.name}</span>
              <span class="bar"><span style="width: {(done / Math.max(1, a.playbook.steps.length)) * 100}%"></span></span>
              <span class="faint">{done}/{a.playbook.steps.length}</span>
            </span>
          {/if}
          <span class="meta">
            <StateLabel activity={a.activity} {now} open={a.live.filter((l) => l.state === 'open').length} />
            {#if a.activity.tokens}<span class="faint usage">{tokens(a.activity.tokens)} tok</span>{/if}
          </span>
        </button>
      </li>
    {/each}
  </ul>
  {#if app.agents.length && app.agents.length < MAX}
    <button class="new" onclick={() => app.quickAgent()} title="Its first message is its task; with options: Ctrl+Shift+N">
      <Icon name="plus" size={14} /> New agent <kbd>Ctrl N</kbd>
    </button>
  {/if}
</aside>

<style>
  .sidebar {
    display: flex;
    flex-direction: column;
    min-height: 0;
    border-right: 1px solid var(--line);
    background: var(--bg);
  }
  .head {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 12px 10px 6px 16px;
  }
  .count {
    font-size: var(--text-xs);
  }
  .add {
    margin-left: auto;
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .add:hover:not(:disabled) {
    background: var(--hover);
    color: var(--text);
  }
  .list {
    list-style: none;
    margin: 0;
    padding: 4px 8px;
    display: flex;
    flex-direction: column;
    gap: 2px;
    flex: 1;
    min-height: 0;
  }
  .card {
    position: relative;
    width: 100%;
    display: flex;
    flex-direction: column;
    gap: 6px;
    padding: 10px 10px 10px 12px;
    border: 0;
    border-radius: var(--radius-lg);
    background: transparent;
    text-align: left;
    color: var(--text);
    transition: background var(--dur-1) var(--ease);
  }
  .card::before {
    content: '';
    position: absolute;
    left: 0;
    top: 11px;
    bottom: 11px;
    width: 2px;
    border-radius: 2px;
    background: var(--c);
    opacity: 0;
    transform: scaleY(0.4);
    transition: opacity var(--dur-2) var(--ease), transform var(--dur-2) var(--spring);
  }
  .card:hover {
    background: var(--hover);
  }
  .card.on {
    background: var(--raised);
  }
  .card.on::before {
    opacity: 1;
    transform: none;
  }
  .top {
    display: flex;
    align-items: center;
    gap: 9px;
    min-width: 0;
  }
  .name {
    flex: 1;
    font-weight: 600;
    letter-spacing: -0.005em;
  }
  .news {
    width: 7px;
    height: 7px;
    border-radius: 50%;
    background: var(--text);
    flex: none;
    animation: appear var(--dur-3) var(--spring);
  }
  @keyframes appear {
    from {
      transform: scale(0);
    }
  }
  .key {
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .card:hover .key,
  .card.on .key {
    opacity: 1;
  }
  .goal {
    margin-top: -2px;
    font-size: var(--text-xs);
    color: var(--text-3);
  }
  .doing {
    display: -webkit-box;
    -webkit-line-clamp: 4;
    line-clamp: 4;
    -webkit-box-orient: vertical;
    overflow: hidden;
    color: var(--text-2);
    line-height: 1.45;
    font-size: 12.5px;
  }
  /* with many agents, the others keep two lines so the one that needs you stays in view */
  .many .doing:not(.open) {
    -webkit-line-clamp: 2;
    line-clamp: 2;
  }
  .doing.open {
    -webkit-line-clamp: 7;
    line-clamp: 7;
    color: var(--text);
  }
  .doing.placeholder {
    color: var(--text-3);
  }
  .pb {
    display: flex;
    align-items: center;
    gap: 6px;
    font-size: var(--text-xs);
    color: var(--text-2);
  }
  .pb .ellipsis {
    max-width: 110px;
  }
  .bar {
    flex: 1;
    height: 3px;
    border-radius: 3px;
    background: var(--bg-4);
    overflow: hidden;
  }
  .bar span {
    display: block;
    height: 100%;
    background: var(--c);
    border-radius: 3px;
    transition: width 300ms var(--ease);
  }
  .meta {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
    min-width: 0;
  }
  .usage {
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .new {
    margin: 6px 8px 10px;
    display: flex;
    align-items: center;
    gap: 7px;
    padding: 8px 10px;
    border: 0;
    border-radius: var(--radius-lg);
    background: transparent;
    color: var(--text-3);
  }
  .new kbd {
    margin-left: auto;
  }
  .new:hover {
    color: var(--text);
    background: var(--hover);
  }
</style>
