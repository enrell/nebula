<script lang="ts">
  import { tick } from 'svelte';
  import { focusHere } from '../../lib/focus';
  import { fade, fly, still } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { called, duration, money, tokens } from '../../lib/format';
  import type { Agent } from '../../lib/types';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import StateLabel from '../../components/StateLabel.svelte';
  import Icon from '../../components/Icon.svelte';
  import ShowTools from './ShowTools.svelte';
  import Button from '../../components/Button.svelte';
  import TimelineItem from './TimelineItem.svelte';
  import { copy, timelineMarkdown } from '../../lib/export';
  import Permission from './Permission.svelte';
  import Composer from './Composer.svelte';
  import QuestionCard from './QuestionCard.svelte';
  import PlanCard from './PlanCard.svelte';
  import { holding, isSubagent, toolLabel } from '../../lib/engine';
  import { Follow } from '../../lib/follow.svelte';
  import BackgroundJobs from './BackgroundJobs.svelte';
  import HeldHint from './HeldHint.svelte';

  let { agent }: { agent: Agent } = $props();

  const items = $derived(app.timelines[agent.session] ?? []);
  const loading = $derived(app.timelineLoading[agent.session] && !items.length);
  const SHOW = 240;
  let showAll = $state(false);
  const shown = $derived(showAll || items.length <= SHOW ? items : items.slice(-SHOW));

  // what the conversation shows, item by item, or (Appearance > Tool calls: compact) with runs of tool calls folded
  const FOLDABLE = (it: (typeof items)[number]) => (it.kind === 'tool' && !isSubagent(it.name)) || it.kind === 'shell';
  const blocks = $derived.by(() => {
    const compact = app.look.density === 'compact';
    const out: { key: string; items: typeof items; running: boolean; failed: number }[] = [];
    for (const it of shown) {
      const last = out[out.length - 1];
      if (compact && FOLDABLE(it) && last && FOLDABLE(last.items[0])) last.items.push(it);
      else out.push({ key: it.id, items: [it], running: false, failed: 0 });
    }
    for (const b of out) {
      b.running = b.items.some((x) => x.status === 'running' || x.status === 'streaming');
      b.failed = b.items.filter((x) => x.status === 'error').length;
    }
    return out;
  });
  let unfolded = $state<Record<string, boolean>>({});
  function toolNames(list: typeof items) {
    const names = [...new Set(list.map((x) => (x.kind === 'shell' ? 'shell' : toolLabel(x.name ?? 'tool'))))];
    return names.slice(0, 5).join(', ') + (names.length > 5 ? '…' : '');
  }

  const follow = new Follow();
  let unread = $state(false);
  let editingGoal = $state(false);
  let goal = $state('');
  let editingName = $state(false);
  let name = $state('');
  let menu = $state(false);
  let box = $state<HTMLElement>();
  let unmark: ReturnType<typeof setTimeout> | undefined;

  // what came while the person was reading further up
  let lastLen = 0;
  $effect(() => {
    const n = items.length * 1e6 + (items.at(-1)?.text?.length ?? 0);
    if (follow.on) unread = false;
    else if (n > lastLen) unread = true;
    lastLen = n;
  });
  // one asked for in the Overview: brought into view, and marked for a moment
  let found = $state<string | null>(null);
  $effect(() => {
    const id = app.itemToShow;
    if (!id) return;
    if (!shown.some((x) => x.id === id) && items.some((x) => x.id === id)) showAll = true;
    app.itemToShow = null;
    follow.leave();
    found = id;
    void tick().then(() => box?.querySelector(`[data-item="${CSS.escape(id)}"]`)?.scrollIntoView({ block: 'start', behavior: still() ? 'auto' : 'smooth' }));
    clearTimeout(unmark);
    unmark = setTimeout(() => (found = null), 1600);
  });
  // the first ones are there when it opens; what comes later comes in
  let opened = $state(false);
  $effect(() => {
    if (opened || loading) return;
    const t = setTimeout(() => (opened = true), 300);
    return () => clearTimeout(t);
  });
  const enter = (n: Element) => (opened ? fly(n, { y: 6, duration: 240, easing: cubicOut }) : { duration: 0 });

  async function saveGoal() {
    editingGoal = false;
    if (goal.trim() !== agent.goal) await app.run('agent.update', { session: agent.session, goal: goal.trim() });
  }

  async function saveName() {
    editingName = false;
    if (name.trim() && name.trim() !== agent.name) await app.run('agent.update', { session: agent.session, name: name.trim() });
  }

  const working = $derived(agent.activity.state === 'working');
  // the command or subagent it waits for goes on by itself, and the agent goes on too
  const held = $derived(holding(agent, items));
  async function background() {
    if ((await app.run('agent.background', { session: agent.session })) === false) app.toast('info', 'It had already ended');
  }
  function keys(e: KeyboardEvent) {
    if (e.key === 'Escape' && menu) menu = false;
    if (!(e.ctrlKey || e.metaKey)) return;
    if (e.key === '.' && working) void app.run('agent.interrupt', { session: agent.session });
    // a terminal's Ctrl+B is its shell's
    if (e.key.toLowerCase() === 'b' && !e.shiftKey && !e.altKey && !e.repeat && held.length && !(e.target as HTMLElement).closest?.('.xterm')) {
      e.preventDefault();
      void background();
    }
  }
  let elapsed = $state(0);
  $effect(() => {
    if (!working) return;
    const t = setInterval(() => (elapsed = Date.now() - agent.activity.since), 500);
    return () => clearInterval(t);
  });
  async function copyIt(what: string, value: string) {
    menu = false;
    const ok = await copy(value);
    app.toast(ok ? 'ok' : 'error', ok ? `${what} copied` : `Could not copy the ${what.toLowerCase()}`);
  }
</script>

<section class="session" style="--c: var(--agent-{agent.color % 8})" aria-label="{called(agent)}">
  <header class="head">
    <button class="crumb-ws" onclick={() => app.showHome()} title="{app.ws?.dir ?? ''}: the start screen"><Icon name={app.mode === 'general' ? 'chat' : 'folder'} size={14} /> <span class="ellipsis">{app.mode === 'general' ? 'General' : app.ws?.name}</span></button>
    <span class="slash" aria-hidden="true">/</span>
    {#if editingName}
      <input class="name-edit" bind:value={name} use:focusHere onblur={saveName} onkeydown={(e) => (e.key === 'Enter' ? saveName() : e.key === 'Escape' && (editingName = false))} aria-label="Agent name" />
    {:else}
      <h1 class="name" title="{called(agent)}{agent.goal ? `\nGoal: ${agent.goal}` : ''}{'\n'}Double-click to rename">
        <button class="plain" ondblclick={() => ((name = agent.name), (editingName = true))}>{agent.name}</button>
      </h1>
    {/if}
    {#if agent.task}<button class="to-task" onclick={() => app.openTask(agent.task!)} title="The task it works on"><Icon name="board" size={12} /> Task {agent.task}</button>{/if}
    <div class="more">
      <button class="icon-btn" aria-label="More" aria-expanded={menu} onclick={() => (menu = !menu)}><Icon name="more" size={15} /></button>
      {#if menu}
        <div class="menu" role="menu" transition:fly={{ y: -4, duration: 130 }}>
          <button role="menuitem" onclick={() => ((menu = false), (goal = agent.goal), (editingGoal = true))}><Icon name="target" size={14} /> {agent.goal ? 'Edit goal' : 'Set a goal'}</button>
          <button role="menuitem" onclick={() => ((menu = false), (name = agent.name), (editingName = true))}><Icon name="pencil" size={14} /> Rename</button>
          <button role="menuitem" onclick={() => ((menu = false), app.loadTimeline(agent.session, true))}><Icon name="refresh" size={14} /> Reload conversation</button>
          {#if agent.engine === 'opencode'}<button role="menuitem" onclick={() => ((menu = false), (app.moving = agent.session))}><Icon name="folder" size={14} /> Move to another folder…</button>{/if}
          <div class="sep" role="separator"></div>
          <button role="menuitem" onclick={() => copyIt('Session ID', agent.session)}><Icon name="copy" size={14} /> Copy session ID</button>
          <button role="menuitem" onclick={() => copyIt('Working directory', agent.dir || (app.ws?.dir ?? ''))}><Icon name="folder" size={14} /> Copy working directory</button>
          <button role="menuitem" onclick={() => copyIt('Conversation', timelineMarkdown(`${called(agent)}`, items))}><Icon name="note" size={14} /> Copy as Markdown</button>
          <div class="sep" role="separator"></div>
          <button role="menuitem" class="danger" onclick={() => ((menu = false), app.archive(agent.session))}><Icon name="archive" size={14} /> Archive agent</button>
          {#if agent.activity.tokens}
            <div class="usage" title="{agent.activity.steps} steps{agent.activity.firstTokenMs ? `, first token in ${duration(agent.activity.firstTokenMs)}` : ''}">{tokens(agent.activity.tokens)} tokens · {money(agent.activity.cost)}</div>
          {/if}
        </div>
      {/if}
    </div>
    <div class="spacer"></div>
    {#if working && elapsed > 1500}<span class="faint mono elapsed" transition:fade={{ duration: 120 }}>{duration(elapsed)}</span>{/if}
    <StateLabel activity={agent.activity} />
    {#if working}
      <Button size="sm" icon="stop" onclick={() => app.run('agent.interrupt', { session: agent.session })} title="Stop the agent (Ctrl+.)">Stop</Button>
    {/if}
    <ShowTools />
  </header>
  {#if editingGoal}
    <div class="goal" transition:fly={{ y: -4, duration: 130 }}>
      <span class="label">Goal</span>
      <input bind:value={goal} use:focusHere onblur={saveGoal} onkeydown={(e) => (e.key === 'Enter' ? saveGoal() : e.key === 'Escape' && (editingGoal = false))} placeholder="What this agent is here to find out" aria-label="Goal" />
    </div>
  {/if}

  <div class="timeline scroll selectable" use:follow.attach bind:this={box}>
    <div class="inner">
      {#if loading}
        <div class="skeleton" aria-label="Loading the conversation">
          {#each [72, 90, 56] as w, i (i)}<span style="width: {w}%"></span>{/each}
        </div>
      {:else if !items.length}
        <div class="first" in:fade={{ duration: 200 }}>
          <AgentBadge letter={agent.letter} color={agent.color} size={34} />
          <h2>{agent.name}</h2>
          <p class="muted">{#if app.mode === 'general'}{agent.goal} Ask anything below. What it makes is kept in this conversation's folder.{:else}{agent.goal || 'No goal yet.'} Send the first message below.{app.mode === 'investigation' ? ' The agent records what stays true in the case catalog.' : ''}{/if}</p>
        </div>
      {:else}
        {#if items.length > shown.length}
          <button class="earlier" onclick={() => ((opened = false), (showAll = true))}>Show {items.length - shown.length} earlier</button>
        {/if}
        {#each blocks as b (b.key)}
          {#if b.items.length === 1}
            <div in:enter data-item={b.key} class:found={found === b.key}><TimelineItem item={b.items[0]} color={agent.color} session={agent.session} held={held.includes(b.items[0])} /></div>
          {:else}
            <!-- Appearance > Tool calls: compact folds a run of tool calls into one row -->
            <div class="fold" in:enter>
              <button class="fold-row" onclick={() => (unfolded[b.key] = !unfolded[b.key])} aria-expanded={!!unfolded[b.key]}>
                <Icon name="bolt" size={12} />
                <span>{b.running ? 'Using' : 'Used'} {b.items.length} tools</span>
                <span class="faint ellipsis">{toolNames(b.items)}</span>
                {#if b.items.some((i) => held.includes(i))}<HeldHint />{/if}
                {#if b.failed}<span class="fold-bad">{b.failed} failed</span>{/if}
                <Icon name={unfolded[b.key] ? 'chevron-down' : 'chevron-right'} size={13} />
              </button>
              {#if unfolded[b.key]}
                <div class="fold-items">
                  {#each b.items as item (item.id)}<TimelineItem {item} color={agent.color} session={agent.session} held={held.includes(item)} />{/each}
                </div>
              {/if}
            </div>
          {/if}
        {/each}
      {/if}
      {#if working && !items.some((i) => i.streaming || i.status === 'running')}
        <div class="thinking" transition:fade={{ duration: 150 }}><span></span><span></span><span></span></div>
      {/if}
    </div>
  </div>

  <div class="jump-at">
  {#if !follow.on && items.length}
    <button class="jump" class:unread onclick={() => follow.end()} aria-label={unread ? undefined : 'To the end'} title="To the end" transition:fly={{ y: 8, duration: 180, easing: cubicOut }}>
      <Icon name="chevron-down" size={14} />{#if unread} New activity{/if}
    </button>
  {/if}
  </div>

  {#if agent.activity.permission}
    {@const p = agent.activity.permission}
    {#key p.id}
      {#if p.questions?.length}<QuestionCard {agent} permission={p} />
      {:else if p.plan !== undefined && p.plan !== null}<PlanCard {agent} permission={p} />
      {:else}<Permission {agent} permission={p} />{/if}
    {/key}
  {/if}
  {#if agent.activity.state === 'error' && agent.activity.error}
    <div class="error-bar" transition:fly={{ y: 6, duration: 160 }}><Icon name="alert" size={14} /> <span class="selectable">{agent.activity.error}</span></div>
  {/if}

  {#if agent.jobs?.length}<div class="jobs" data-act><BackgroundJobs {agent} /></div>{/if}
  {#if agent.rewound && !working}<div class="went-back faint" transition:fade={{ duration: 120 }}>Went back to here <button onclick={() => app.undoRewind(agent.session)}>Undo</button></div>{/if}
  <Composer {agent} onsend={() => follow.end()} />
</section>

<svelte:window onclick={(e) => menu && !e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains('more')) && (menu = false)} onkeydown={keys} />

<style>
  /* the message the Overview was asked for */
  .found :global(.user) {
    border-color: var(--text-3);
    transition: border-color var(--dur-2) var(--ease);
  }
  .to-task {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    height: 22px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .to-task:hover {
    background: var(--hover);
    color: var(--text);
  }
  .session {
    position: relative;
    container: session / inline-size;
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
    background: var(--bg-1);
  }
  .head {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 44px;
    flex: none;
    padding: 0 14px 0 calc(22px + var(--lead, 0px));
    min-width: 0;
  }
  .crumb-ws {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    max-width: 200px;
    height: 26px;
    margin-left: -6px;
    padding: 0 6px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .crumb-ws:hover {
    background: var(--hover);
    color: var(--text);
  }
  .slash {
    color: var(--text-3);
  }
  /* beside a wide panel the room is for the agent's name: the navigation already says the folder's */
  @container session (max-width: 520px) {
    .crumb-ws span {
      display: none;
    }
  }
  .name {
    margin: 0;
    font-size: var(--text-md);
    font-weight: 500;
    letter-spacing: -0.01em;
    min-width: 0;
  }
  .plain {
    border: 0;
    background: none;
    height: 26px;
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
    font-size: var(--text-md);
    font-weight: 500;
    width: 260px;
  }
  .elapsed {
    font-size: var(--text-xs);
  }
  .spacer {
    flex: 1;
  }
  .usage {
    padding: 6px 9px 3px;
    border-top: 1px solid var(--line);
    margin-top: 4px;
    color: var(--text-3);
    font-size: var(--text-xs);
  }
  .sep {
    height: 1px;
    margin: 4px 0;
    background: var(--line);
  }
  .goal {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 0 22px 8px;
  }
  .label {
    color: var(--text-3);
    font-size: var(--text-xs);
  }
  .goal input {
    flex: 1;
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
    left: 0;
    top: 32px;
    z-index: 20;
    min-width: 200px;
    white-space: nowrap;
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
    overflow-x: hidden;
  }
  /* nothing in a turn widens the column: long lines wrap or end in an ellipsis */
  .inner > :global(*) {
    min-width: 0;
    max-width: 100%;
  }
  .inner {
    max-width: 792px;
    margin: 0 auto;
    padding: 20px 24px 28px;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .jobs {
    padding: 4px 12px 0;
  }
  .went-back {
    width: 100%;
    max-width: 792px;
    margin: 0 auto;
    padding: 4px 16px 0;
    font-size: var(--text-xs);
  }
  .went-back button {
    padding: 2px 4px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
    font-size: inherit;
  }
  .went-back button:hover {
    color: var(--text);
    background: var(--hover);
  }
  .fold-row {
    display: flex;
    align-items: center;
    gap: 8px;
    width: 100%;
    min-width: 0;
    padding: 4px 6px;
    margin: 2px -6px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
    text-align: left;
    white-space: nowrap;
  }
  .fold-row:hover {
    background: var(--hover);
    color: var(--text);
  }
  .fold-bad {
    color: var(--bad);
  }
  .fold-items {
    display: flex;
    flex-direction: column;
    gap: 6px;
    margin: 4px 0 4px 6px;
    padding-left: 10px;
    border-left: 1px solid var(--line-2);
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
    border-radius: var(--radius);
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
  .jump-at {
    position: relative;
  }
  .jump.unread {
    padding: 6px 12px;
  }
  .jump {
    position: absolute;
    left: 50%;
    bottom: 12px;
    transform: translateX(-50%);
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 6px;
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
    width: calc(100% - 24px);
    max-width: 768px;
    margin: 0 auto 8px;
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
