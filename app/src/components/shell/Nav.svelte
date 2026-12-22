<script lang="ts">
  // The left side of the window: the kind of work, search, a new agent, the pages, then that work's open workspaces with
  // their agents (each with its state; they work whether in view or not) and the recent ones, and at the bottom the
  // connection and settings.
  import { flip, fly, slide } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { called, ago } from '../../lib/format';
  import { MODE_INFO, modeInfo } from '../../lib/modes';
  import type { Project, WorkMode } from '../../lib/types';
  import Icon from '../Icon.svelte';
  import Resizer from './Resizer.svelte';
  
  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 15_000);
    return () => clearInterval(t);
  });
  const status = $derived(app.ws?.server.status ?? (app.connected ? 'none' : 'down'));
  const statusText: Record<string, string> = {
    running: 'opencode',
    starting: 'Starting opencode…',
    reconnecting: 'Reconnecting…',
    failed: 'opencode failed',
    none: 'No workspace',
    down: 'Core not reachable',
  };
  let retrying = $state(false);
  async function retry() {
    retrying = true;
    await app.run('server.restart');
    retrying = false;
  }
  const name = (dir: string) => dir.split(/[\\/]/).filter(Boolean).pop() ?? dir;
  // the recent folders that are not open
  const others = $derived((app.settings?.recent ?? []).filter((d) => d !== app.snap?.generalDir && app.modeOf(d) === app.mode && !app.projects.some((p) => p.dir === d)).slice(0, 8));
  const home = $derived(app.snap?.generalDir);
  // the conversations about no folder come first, on their own
  const shown = $derived(app.projects.filter((p) => p.mode === app.mode).sort((a, b) => Number(b.dir === home) - Number(a.dir === home)));
  const board = $derived(app.projects.find((p) => p.dir === app.ws?.dir)?.board);
  const forYou = (p: Project) => (modeInfo(p.mode).board ? (p.board?.yours ?? 0) + (p.board?.blocked ?? 0) : 0);
  const waitingIn = (m: WorkMode) => app.projects.filter((p) => p.mode === m).reduce((n, p) => n + p.agents.filter((a) => a.activity.state === 'waiting').length + forYou(p), 0);
  const workingIn = (m: WorkMode) => app.projects.some((p) => p.mode === m && p.agents.some((a) => a.activity.state === 'working'));
  // the board's agents are on their tasks' cards: here only while they work or wait
  const listed = (p: Project) => p.agents.filter((a) => !a.task || a.session === app.selected || a.activity.state === 'waiting' || a.activity.state === 'working');
  const ordered = (p: Project) => listed(p).sort((x, y) => (p.dir === home ? y.created - x.created : (x.task ?? 0) - (y.task ?? 0) || x.letter.localeCompare(y.letter)));
  /** the folder whose "use it for" row is open */
  let using = $state<string | null>(null);
  function another() {
    if (app.mode === 'investigation') app.newInvestigation();
    else if (app.mode === 'general') app.showHome();
    else {
      app.showHome();
      app.pickFolder = true;
    }
  }
  /** the open ones whose agents are folded away */
  let shut = $state<Record<string, boolean>>({});
  let othersOpen = $state(true);
  const waitingWord = (a: (typeof app.agents)[number]) => (a.activity.permission ? 'Needs you' : a.activity.question ? 'Asked you' : 'Needs you');
</script>

<nav class="nav" class:shut={!app.navOpen} aria-label="nebula">
  <Resizer side="nav" label="Resize the navigation" />
  <div class="first">
  <div class="modes" role="radiogroup" aria-label="Kind of work">
    {#each MODE_INFO as m, i (m.id)}
      {@const n = waitingIn(m.id)}
      <button role="radio" aria-checked={app.mode === m.id} class:on={app.mode === m.id} aria-label={m.label + (n ? `, ${n} waiting for you` : '')} title="{m.label} (Ctrl+Shift+{i + 1}){n ? ` · ${n} waiting for you` : ''}" onclick={() => app.setMode(m.id)}>
        <Icon name={m.icon} size={14} />
        <span class="mlabel"><span>{m.label}</span></span>
        {#if app.mode !== m.id && (n || workingIn(m.id))}<span class="mdot" class:needs={!!n}></span>{/if}
      </button>
    {/each}
  </div>
  <button class="tool" aria-label="Hide the navigation" title="Hide it (Ctrl+Shift+\)" onclick={() => app.toggleNav()}><Icon name="sidebar" size={15} /></button>
  </div>
  <button class="search" onclick={() => (app.palette = true)}>
    <Icon name="search" size={14} />
    <span>Search or jump to</span>
    <kbd>Ctrl K</kbd>
  </button>

  <div class="items">
    <button class="item" onclick={() => app.showHome()} title="Type its task and it starts (Ctrl+N); with options: Ctrl+Shift+N">
      <Icon name="plus" size={13} /> New {app.info.agent}
    </button>
    {#if app.info.board}
      <button class="item" class:on={app.view === 'board'} disabled={!app.ws} title="Tasks that agents plan, implement and review (Ctrl+2)" onclick={() => app.openTask(null)}>
        <Icon name="board" size={13} /> Board
        {#if board?.yours || board?.blocked}<span class="count needs" title="{board.yours} ready for you, {board.blocked} stopped">{board.yours + board.blocked}</span>
        {:else if board?.working}<span class="spin count" title="{board.working} at work"></span>{/if}
      </button>
    {/if}
    <button class="item" class:on={app.view === 'automations'} onclick={() => (app.view = 'automations')}>
      <Icon name="refresh" size={13} /> Automations
    </button>
    {#if app.info.codeReview}
      <button class="item" class:on={app.view === 'codereview'} onclick={() => (app.view = 'codereview')}>
        <Icon name="diff" size={13} /> Code Review
      </button>
    {/if}
  </div>

  <div class="section scroll">
    <div class="shead">
      <span>{app.info.many}</span>
      <button class="tool" title="New {app.info.one}" aria-label="New {app.info.one}" onclick={another}><Icon name="plus" size={14} /></button>
    </div>

    {#each shown as p (p.dir)}
      {@const inView = p.dir === app.ws?.dir}
      {@const folded = shut[p.dir] && !inView}
      {@const flat = p.dir === home}
      <div class="ws" class:away={!inView} in:slide={{ duration: 180, easing: cubicOut }} out:slide={{ duration: 140 }}>
        {#if !flat}<div class="phead">
          <button class="folder open" onclick={() => (inView ? (app.view = 'agents') : app.openWorkspace(p.dir))} aria-current={inView ? 'true' : undefined} title={app.remote ? `${p.dir} on ${app.remote}` : p.dir}>
            <Icon name="folder" size={13} />
            <span class="ellipsis">{p.name}</span>
            {#if app.remote}<span class="host mono">{app.remote}</span>{/if}
            {#if !inView && forYou(p)}<span class="count needs" title="Tasks waiting for you on its board">{forYou(p)}</span>{/if}
            {#if p.server.status !== 'running' && !inView}<span class="off" title={p.server.error ?? p.server.status}></span>{/if}
          </button>
          {#if !inView && p.agents.length}
            <button class="tool" aria-label="{folded ? 'Show' : 'Hide'} the agents of {p.name}" aria-expanded={!folded} onclick={() => (shut[p.dir] = !folded)}><Icon name={folded ? 'chevron-right' : 'chevron-down'} size={12} /></button>
          {/if}
          <button class="tool" aria-label="Use {p.name} for something else" title="Use it for something else" aria-expanded={using === p.dir} onclick={() => (using = using === p.dir ? null : p.dir)}><Icon name="more" size={12} /></button>
          <button class="tool close" aria-label="Close {p.name}" title="Close it: its agents stop, their conversations stay" onclick={() => app.closeWorkspace(p.dir)}><Icon name="x" size={12} /></button>
        </div>{/if}
        {#if using === p.dir}
          <div class="use" transition:slide={{ duration: 140 }}>
            <span class="faint">Use it for</span>
            {#each MODE_INFO.filter((m) => m.id !== p.mode) as m (m.id)}
              <button onclick={() => ((using = null), app.useFor(p.dir, m.id))} title="Its agents get {m.label}'s instructions, tools, connectors and default model"><Icon name={m.icon} size={12} /> {m.label}</button>
            {/each}
          </div>
        {/if}
        {#if !folded}
          <ul class="agents">
            {#each ordered(p) as a (a.session)}
              {@const on = app.selected === a.session && app.view === 'agents'}
              {@const st = a.activity.state}
              <li animate:flip={{ duration: 200 }} in:fly={{ y: 4, duration: 200, easing: cubicOut }}>
                <button
                  class="agent"
                  class:on
                  style="--c: var(--agent-{a.color % 8})"
                  onclick={() => app.select(a.session)}
                  aria-current={on ? 'true' : undefined}
                  title="{a.task ? 'Task ' : ''}{called(a)}{a.summary || a.goal ? `\n${a.summary || a.goal}` : ''}{a.playbook ? `\n${a.playbook.name}: ${a.playbook.steps.filter((s) => s.state === 'done').length} of ${a.playbook.steps.length} steps` : ''}{inView ? `\nAlt+${app.agents.indexOf(a) + 1}` : ''}"
                >
                  <span class="dot-c" class:pulse={st === 'working'} aria-hidden="true"></span>
                  <span class="name ellipsis">{a.name}</span>
                  {#if app.hasNews(a.session)}<span class="news" title="Its summary changed since you last looked"></span>{/if}
                  {#if a.subagents?.some((s) => s.status === 'running') || a.jobs?.some((j) => j.status === 'running')}<span class="spin" title="Running in the background: {a.subagents.filter((s) => s.status === 'running').length} subagents, {(a.jobs ?? []).filter((j) => j.status === 'running').length} commands"></span>{/if}
                  {#if st === 'waiting'}<span class="needs">{waitingWord(a)}</span>
                  {:else}<span class="when">{st === 'working' ? 'now' : ago(a.activity.since, now)}</span>{/if}
                </button>
              </li>
            {/each}
          </ul>
        {/if}
      </div>
    {/each}
    {#if !shown.some((p) => p.agents.length) && !shown.some((p) => p.dir !== home) && !app.opening}
      <p class="nothing">{app.mode === 'general' ? 'Nothing here yet. Ask something and it starts.' : `No ${app.info.one} open.`}</p>
    {/if}
    {#if app.opening}
      <div class="folder opening" transition:slide={{ duration: 160 }}><span class="spin"></span><span class="ellipsis">{name(app.opening)}</span></div>
    {/if}

    {#if others.length}
      <button class="more-head" onclick={() => (othersOpen = !othersOpen)} aria-expanded={othersOpen}>
        <Icon name={othersOpen ? 'chevron-down' : 'chevron-right'} size={12} /> Recent {app.info.many.toLowerCase()}
      </button>
      {#if othersOpen}
        <ul class="others" transition:slide={{ duration: 160 }}>
          {#each others as dir (dir)}
            <li><button class="folder" onclick={() => app.openWorkspace(dir)} title={dir} disabled={app.loading}><Icon name="folder" size={13} /><span class="ellipsis">{name(dir)}</span></button></li>
          {/each}
        </ul>
      {/if}
    {/if}
  </div>

  <footer class="foot">
    <span class="server s-{status}" title={app.ws?.server.error ?? app.serverError ?? app.ws?.server.url ?? ''}>
      <span class="dot" aria-hidden="true"></span>
      <span class="ellipsis">{statusText[status] ?? status}{#if status === 'running' && app.ws}{' '}<span class="faint">{app.ws.server.version}</span>{/if}</span>
    </span>
    {#if status === 'failed' && app.ws}<button class="again" disabled={retrying} onclick={retry}>{retrying ? 'Starting…' : 'Try again'}</button>{/if}
    <button class="tool" aria-label="Settings" title="Settings (Ctrl+,)" onclick={() => (app.openSettings())}><Icon name="settings" size={15} /></button>
    <button class="tool" aria-label="Command palette" title="Everything else (Ctrl+K)" onclick={() => (app.palette = true)}><Icon name="more" size={15} /></button>
  </footer>
</nav>

<style>
  .nav {
    position: relative;
    min-width: 0;
    display: flex;
    flex-direction: column;
    min-height: 0;
    padding: 10px 8px 8px;
    background: var(--nav-bg);
    border-right: 1px solid var(--line);
  }
  /* closed it keeps what was folded and scrolled */
  .nav.shut {
    visibility: hidden;
    overflow: hidden;
    padding: 0;
    border: 0;
  }
  .first {
    display: flex;
    align-items: center;
    gap: 4px;
    margin-bottom: 8px;
  }
  .first .modes {
    flex: 1;
    min-width: 0;
  }
  /* the active kind says its name; the others are their icons */
  .modes {
    display: flex;
    gap: 2px;
    padding: 2px;
    border-radius: calc(var(--radius) + 2px);
    background: var(--raised);
  }
  .modes button {
    position: relative;
    display: flex;
    align-items: center;
    justify-content: center;
    flex: 1 1 0;
    height: 28px;
    min-width: 24px;
    padding: 0 4px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
    font-size: var(--text-sm);
    font-weight: 500;
    transition: flex-grow var(--dur-3) var(--ease), background var(--dur-2) var(--ease), color var(--dur-2) var(--ease);
  }
  .modes button:hover {
    color: var(--text);
  }
  .modes button.on {
    flex-grow: 4.2;
    background: var(--bg-4);
    color: var(--text);
  }
  /* the narrow sidebar: the whole name of the longest one */
  @media (max-width: 1010px) {
    .modes {
      gap: 0;
    }
    .modes button.on {
      flex-grow: 5.8;
    }
  }
  .mlabel {
    display: grid;
    grid-template-columns: 0fr;
    transition: grid-template-columns var(--dur-3) var(--ease);
  }
  .mlabel span {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    padding-left: 0;
    transition: padding var(--dur-3) var(--ease);
  }
  .on .mlabel {
    grid-template-columns: 1fr;
  }
  .on .mlabel span {
    padding-left: 7px;
  }
  .mdot {
    position: absolute;
    top: 5px;
    right: calc(50% - 12px);
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--text-3);
    box-shadow: 0 0 0 2px var(--raised);
  }
  .mdot.needs {
    background: var(--needs);
  }
  .use {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 4px;
    padding: 4px 9px 8px 12px;
    font-size: var(--text-sm);
  }
  .use .faint {
    width: 100%;
  }
  .use button {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 24px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-xs);
  }
  .use button:hover {
    background: var(--hover);
    color: var(--text);
  }
  .nothing {
    margin: 4px 9px 10px;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .search {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 26px;
    padding: 0 4px 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
    font-size: var(--text-sm);
    text-align: left;
  }
  .search span {
    flex: 1;
  }
  .search:hover {
    background: var(--raised-2);
    color: var(--text-2);
  }
  .items {
    display: flex;
    flex-direction: column;
    gap: 1px;
    margin: 10px 0 14px;
  }
  .item,
  .folder {
    display: flex;
    align-items: center;
    gap: 9px;
    height: 30px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    font-size: 12.5px;
    text-align: left;
    width: 100%;
    min-width: 0;
  }
  .item:hover:not(:disabled),
  .folder:hover:not(:disabled) {
    background: var(--hover);
    color: var(--text);
  }
  .item.on {
    background: var(--raised-2);
    color: var(--text);
  }
  .count {
    margin-left: auto;
  }
  .item:disabled {
    opacity: 0.45;
  }
  .section {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    margin: 0 -8px;
    padding: 0 8px;
  }
  .shead {
    display: flex;
    align-items: center;
    height: 28px;
    padding: 0 4px 0 9px;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .shead span {
    flex: 1;
  }
  .tool {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-3);
  }
  .tool:hover {
    background: var(--hover);
    color: var(--text);
  }
  .phead {
    display: flex;
    align-items: center;
  }
  .phead .close,
  .phead .tool {
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .phead:hover .tool,
  .phead .tool:focus-visible {
    opacity: 1;
  }
  .ws.away .folder.open {
    color: var(--text-2);
  }
  .off {
    width: 5px;
    height: 5px;
    margin-left: auto;
    border-radius: 50%;
    background: var(--bad);
    flex: none;
  }
  .opening {
    color: var(--text-2);
  }
  .folder.open {
    color: var(--text);
  }
  .host {
    margin-left: auto;
    padding: 0 5px;
    border-radius: var(--radius-sm);
    background: var(--accent-bg);
    color: var(--accent);
    font-size: 10.5px;
    line-height: 16px;
  }
  .agents,
  .others {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .agents {
    margin: 2px 0 8px;
  }
  .agent {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 8px;
    height: 30px;
    padding: 0 9px 0 12px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    color: var(--text-2);
    font-size: 12.5px;
  }
  .agent:hover {
    background: var(--hover);
  }
  .agent.on {
    background: var(--bg-4);
  }
  .dot-c {
    position: relative;
    width: 6px;
    height: 6px;
    margin: 0 4px 0 3px;
    border-radius: 50%;
    background: var(--c);
    flex: none;
  }
  .dot-c.pulse::after {
    content: '';
    position: absolute;
    inset: -3px;
    border-radius: 50%;
    box-shadow: 0 0 0 1.5px var(--c);
    animation: ring 1.6s var(--ease) infinite;
  }
  @keyframes ring {
    0% {
      opacity: 0.6;
      transform: scale(0.7);
    }
    100% {
      opacity: 0;
      transform: scale(1.4);
    }
  }
  .name {
    flex: 1;
    color: var(--text);
  }
  .agent:not(.on) .name {
    color: var(--text-2);
  }
  .agent:not(.on):hover .name {
    color: var(--text);
  }
  .when {
    color: var(--text-3);
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .needs {
    color: var(--needs);
    font-size: var(--text-xs);
    font-weight: 500;
    white-space: nowrap;
  }
  .news {
    width: 5px;
    height: 5px;
    border-radius: 50%;
    background: var(--text);
    flex: none;
  }
  .spin {
    width: 9px;
    height: 9px;
    flex: none;
    border-radius: 50%;
    border: 1.5px solid var(--line-3);
    border-top-color: var(--text);
    animation: spin 0.7s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .more-head {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 26px;
    padding: 0 9px;
    border: 0;
    background: transparent;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .more-head:hover {
    color: var(--text-2);
  }
  .foot {
    display: flex;
    align-items: center;
    gap: 2px;
    padding-top: 8px;
    border-top: 1px solid var(--line);
  }
  .again {
    height: 22px;
    padding: 0 7px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text);
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .again:hover:not(:disabled) {
    background: var(--hover);
  }
  .server {
    flex: 1;
    min-width: 0;
    display: flex;
    align-items: center;
    gap: 7px;
    padding: 0 6px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .dot {
    width: 7px;
    height: 7px;
    border-radius: 50%;
    background: var(--text-3);
    flex: none;
  }
  .s-running .dot {
    background: var(--ok);
  }
  .s-starting .dot,
  .s-reconnecting .dot {
    background: var(--needs);
  }
  .s-failed .dot,
  .s-down .dot {
    background: var(--bad);
  }
</style>
