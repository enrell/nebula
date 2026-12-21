<script lang="ts">
  import { tick } from 'svelte';
  import { fade, fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { duration, money, tokens } from '../../lib/format';
  import type { Agent } from '../../lib/types';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import StateLabel from '../../components/StateLabel.svelte';
  import Icon from '../../components/Icon.svelte';
  import Button from '../../components/Button.svelte';
  import TimelineItem from './TimelineItem.svelte';
  import Permission from './Permission.svelte';
  import Composer from './Composer.svelte';
  import ModelPicker from './ModelPicker.svelte';

  let { agent }: { agent: Agent } = $props();

  const items = $derived(app.timelines[agent.session] ?? []);
  const loading = $derived(app.timelineLoading[agent.session] && !items.length);
  const SHOW = 240;
  let showAll = $state(false);
  const shown = $derived(showAll || items.length <= SHOW ? items : items.slice(-SHOW));

  // the first of the agent's items after the examiner's message (or after context) opens its turn
  const AGENT_KINDS = new Set(['text', 'reasoning', 'tool', 'shell', 'error']);
  function turnStart(i: number) {
    const it = shown[i];
    if (!AGENT_KINDS.has(it.kind)) return false;
    const prev = shown[i - 1];
    return !prev || prev.kind === 'user' || prev.kind === 'context';
  }

  let scroller: HTMLDivElement | undefined = $state();
  let atBottom = $state(true);
  let unread = $state(false);
  let editingGoal = $state(false);
  let goal = $state('');
  let editingName = $state(false);
  let name = $state('');
  let menu = $state(false);

  function onScroll() {
    if (!scroller) return;
    atBottom = scroller.scrollHeight - scroller.scrollTop - scroller.clientHeight < 48;
    if (atBottom) unread = false;
  }

  async function toBottom(smooth = false) {
    await tick();
    scroller?.scrollTo({ top: scroller.scrollHeight, behavior: smooth ? 'smooth' : 'auto' });
    unread = false;
  }

  // stays at the end while the agent writes, unless the examiner scrolled up to read
  let lastLen = 0;
  let lastText = 0;
  $effect(() => {
    const n = items.length;
    const t = items[n - 1]?.text?.length ?? 0;
    if (n !== lastLen || t !== lastText) {
      const grew = n > lastLen;
      lastLen = n;
      lastText = t;
      if (atBottom) void toBottom();
      else if (grew) unread = true;
    }
  });

  $effect(() => {
    void agent.session;
    void toBottom();
  });

  async function saveGoal() {
    editingGoal = false;
    if (goal.trim() !== agent.goal) await app.run('agent.update', { session: agent.session, goal: goal.trim() });
  }

  async function saveName() {
    editingName = false;
    if (name.trim() && name.trim() !== agent.name) await app.run('agent.update', { session: agent.session, name: name.trim() });
  }

  const working = $derived(agent.activity.state === 'working');
  let elapsed = $state(0);
  $effect(() => {
    if (!working) return;
    const t = setInterval(() => (elapsed = Date.now() - agent.activity.since), 500);
    return () => clearInterval(t);
  });
</script>

<section class="session" style="--c: var(--agent-{agent.color % 8})" aria-label="{agent.letter} · {agent.name}">
  <header class="head">
    <div class="row1">
      <AgentBadge letter={agent.letter} color={agent.color} size={26} />
      {#if editingName}
        <!-- svelte-ignore a11y_autofocus -->
        <input class="name-edit" bind:value={name} autofocus onblur={saveName} onkeydown={(e) => (e.key === 'Enter' ? saveName() : e.key === 'Escape' && (editingName = false))} aria-label="Agent name" />
      {:else}
        <h1 class="name" title="Double-click to rename">
          <button class="plain" ondblclick={() => ((name = agent.name), (editingName = true))}>{agent.name}</button>
        </h1>
      {/if}
      <StateLabel activity={agent.activity} />
      {#if working && elapsed > 1500}<span class="faint mono elapsed" transition:fade={{ duration: 120 }}>{duration(elapsed)}</span>{/if}
      <div class="spacer"></div>
      <ModelPicker {agent} />
      {#if agent.activity.tokens}
        <span class="usage faint" title="{agent.activity.steps} steps{agent.activity.firstTokenMs ? `, first token in ${duration(agent.activity.firstTokenMs)}` : ''}">{tokens(agent.activity.tokens)} tok · {money(agent.activity.cost)}</span>
      {/if}
      {#if working}
        <Button size="sm" icon="stop" onclick={() => app.run('agent.interrupt', { session: agent.session })} title="Stop the agent (Ctrl+.)">Stop</Button>
      {/if}
      <div class="more">
        <button class="icon-btn" aria-label="More" aria-expanded={menu} onclick={() => (menu = !menu)}><Icon name="more" size={16} /></button>
        {#if menu}
          <div class="menu" role="menu" transition:fly={{ y: -4, duration: 130 }}>
            <button role="menuitem" onclick={() => ((menu = false), app.run('agent.summarize', { session: agent.session }))}><Icon name="refresh" size={14} /> Summarize now</button>
            <button role="menuitem" onclick={() => ((menu = false), (name = agent.name), (editingName = true))}><Icon name="pencil" size={14} /> Rename</button>
            <button role="menuitem" onclick={() => ((menu = false), app.loadTimeline(agent.session, true))}><Icon name="refresh" size={14} /> Reload conversation</button>
            <button role="menuitem" class="danger" onclick={() => ((menu = false), app.archive(agent.session))}><Icon name="archive" size={14} /> Archive agent</button>
          </div>
        {/if}
      </div>
    </div>
    <div class="goal">
      <span class="label">Goal</span>
      {#if editingGoal}
        <!-- svelte-ignore a11y_autofocus -->
        <input bind:value={goal} autofocus onblur={saveGoal} onkeydown={(e) => (e.key === 'Enter' ? saveGoal() : e.key === 'Escape' && (editingGoal = false))} placeholder="What this agent is here to find out" aria-label="Goal" />
      {:else}
        <button class="goal-text plain" class:unset={!agent.goal} onclick={() => ((goal = agent.goal), (editingGoal = true))}>{agent.goal || 'Set a goal: what this agent is here to find out'}</button>
      {/if}
    </div>
  </header>

  <div class="timeline scroll selectable" bind:this={scroller} onscroll={onScroll}>
    <div class="inner">
      {#if loading}
        <div class="skeleton" aria-label="Loading the conversation">
          {#each [72, 90, 56] as w, i (i)}<span style="width: {w}%"></span>{/each}
        </div>
      {:else if !items.length}
        <div class="first" in:fade={{ duration: 200 }}>
          <AgentBadge letter={agent.letter} color={agent.color} size={34} />
          <h2>{agent.name}</h2>
          <p class="muted">{agent.goal || 'No goal yet.'} Send the first message below. The agent keeps you posted on the live panel and records what stays true in the case catalog.</p>
        </div>
      {:else}
        {#if items.length > shown.length}
          <button class="earlier" onclick={() => (showAll = true)}>Show {items.length - shown.length} earlier</button>
        {/if}
        {#each shown as item, i (item.id)}
          {#if turnStart(i)}
            <div class="turn" aria-hidden="true"><AgentBadge letter={agent.letter} color={agent.color} size={18} /><span>{agent.name}</span></div>
          {/if}
          <TimelineItem {item} color={agent.color} session={agent.session} />
        {/each}
      {/if}
      {#if working && !items.some((i) => i.streaming || i.status === 'running')}
        <div class="thinking" transition:fade={{ duration: 150 }}><span></span><span></span><span></span></div>
      {/if}
    </div>
  </div>

  {#if unread && !atBottom}
    <button class="jump" onclick={() => toBottom(true)} transition:fly={{ y: 8, duration: 180, easing: cubicOut }}>
      <Icon name="chevron-down" size={14} /> New activity
    </button>
  {/if}

  {#if agent.activity.permission}
    <Permission {agent} permission={agent.activity.permission} />
  {/if}
  {#if agent.activity.state === 'error' && agent.activity.error}
    <div class="error-bar" transition:fly={{ y: 6, duration: 160 }}><Icon name="alert" size={14} /> <span class="selectable">{agent.activity.error}</span></div>
  {/if}

  <Composer {agent} />
</section>

<svelte:window onclick={(e) => menu && !(e.target as HTMLElement).closest('.more') && (menu = false)} onkeydown={(e) => (e.ctrlKey || e.metaKey) && e.key === '.' && working && app.run('agent.interrupt', { session: agent.session })} />

<style>
  .session {
    position: relative;
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
    background: var(--bg-1);
  }
  .head {
    padding: 12px 20px 10px;
    border-bottom: 1px solid var(--line);
    display: flex;
    flex-direction: column;
    gap: 8px;
    background: linear-gradient(color-mix(in srgb, var(--c) 5%, var(--bg-1)), var(--bg-1));
  }
  .row1 {
    display: flex;
    align-items: center;
    gap: 10px;
    min-width: 0;
  }
  .name {
    margin: 0;
    font-size: var(--text-lg);
    font-weight: 600;
    letter-spacing: -0.01em;
    min-width: 0;
  }
  .plain {
    border: 0;
    background: none;
    padding: 0;
    text-align: left;
    font: inherit;
    color: inherit;
    max-width: 100%;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .name-edit,
  .goal input {
    height: 28px;
    padding: 0 8px;
    border: 1px solid var(--accent);
    border-radius: var(--radius);
    background: var(--bg-2);
    outline: none;
  }
  .name-edit {
    font-size: var(--text-lg);
    font-weight: 600;
    width: 260px;
  }
  .elapsed {
    font-size: var(--text-xs);
  }
  .spacer {
    flex: 1;
  }
  .usage {
    font-size: var(--text-sm);
    white-space: nowrap;
  }
  .goal {
    display: flex;
    align-items: baseline;
    gap: 10px;
    min-width: 0;
    padding-left: 36px;
  }
  .goal input {
    flex: 1;
  }
  .goal-text {
    color: var(--text-2);
    white-space: normal;
    line-height: 1.45;
    cursor: text;
  }
  .goal-text:hover {
    color: var(--text);
  }
  .goal-text.unset {
    color: var(--text-3);
  }
  .more {
    position: relative;
  }
  .icon-btn {
    display: grid;
    place-items: center;
    width: 28px;
    height: 28px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .icon-btn:hover {
    background: var(--bg-3);
    color: var(--text);
  }
  .menu {
    position: absolute;
    right: 0;
    top: 32px;
    z-index: 20;
    min-width: 200px;
    padding: 5px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    display: flex;
    flex-direction: column;
  }
  .menu button {
    display: flex;
    align-items: center;
    gap: 9px;
    padding: 7px 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
  }
  .menu button:hover {
    background: var(--bg-4);
  }
  .menu .danger {
    color: var(--bad);
  }
  .timeline {
    flex: 1;
    min-height: 0;
  }
  .inner {
    max-width: 848px;
    margin: 0 auto;
    padding: 20px 24px 28px;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .turn {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 10px 0 2px;
    font-size: var(--text-sm);
    font-weight: 600;
    color: var(--text-2);
  }
  .earlier {
    align-self: center;
    margin-bottom: 8px;
    padding: 4px 12px;
    border: 1px solid var(--line-2);
    border-radius: 20px;
    background: var(--bg-2);
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .first {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 8px;
    padding: 12vh 0 0;
    max-width: 520px;
  }
  .first h2 {
    margin: 4px 0 0;
    font-size: var(--text-xl);
    font-weight: 600;
    letter-spacing: -0.015em;
  }
  .first p {
    margin: 0;
  }
  .skeleton {
    display: flex;
    flex-direction: column;
    gap: 12px;
    padding-top: 8px;
  }
  .skeleton span {
    height: 12px;
    border-radius: 6px;
    background: linear-gradient(90deg, var(--bg-3), var(--bg-4), var(--bg-3));
    background-size: 200% 100%;
    animation: shimmer 1.2s linear infinite;
  }
  @keyframes shimmer {
    to {
      background-position: -200% 0;
    }
  }
  .thinking {
    display: flex;
    gap: 4px;
    padding: 10px 2px;
  }
  .thinking span {
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--c);
    animation: bounce 1.1s var(--ease) infinite;
  }
  .thinking span:nth-child(2) {
    animation-delay: 0.15s;
  }
  .thinking span:nth-child(3) {
    animation-delay: 0.3s;
  }
  @keyframes bounce {
    0%,
    80%,
    100% {
      opacity: 0.25;
      transform: translateY(0);
    }
    40% {
      opacity: 1;
      transform: translateY(-3px);
    }
  }
  .jump {
    position: absolute;
    left: 50%;
    bottom: 150px;
    transform: translateX(-50%);
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 6px 12px;
    border: 0;
    border-radius: 20px;
    background: var(--bg-4);
    box-shadow: var(--shadow-pop);
    color: var(--text);
    font-size: var(--text-sm);
    z-index: 5;
  }
  .error-bar {
    display: flex;
    align-items: flex-start;
    gap: 8px;
    margin: 0 20px 8px;
    padding: 8px 12px;
    border-radius: var(--radius);
    background: var(--bad-bg);
    color: var(--bad);
    font-size: var(--text-sm);
  }
  .error-bar :global(.icon) {
    margin-top: 2px;
  }
</style>
