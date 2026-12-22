<script lang="ts">
  // The left side of the window: search, a new agent, the pages, then the investigations with the agents of the one
  // that is open (each with its state and what it is doing), and at the bottom the connection and settings.
  import { flip } from 'svelte/animate';
  import { fly, slide } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { ago } from '../../lib/format';
  import Icon from '../Icon.svelte';
  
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
  const name = (dir: string) => dir.split(/[\\/]/).filter(Boolean).pop() ?? dir;
  // the other investigations: the recent folders, the open one first
  const others = $derived((app.settings?.recent ?? []).filter((d) => d !== app.ws?.dir).slice(0, 8));
  let othersOpen = $state(true);
    const waitingWord = (a: (typeof app.agents)[number]) => (a.activity.permission ? 'Needs you' : a.activity.question ? 'Asked you' : 'Needs you');
</script>

<nav class="nav" aria-label="nebula">
  <button class="search" onclick={() => (app.palette = true)}>
    <Icon name="search" size={14} />
    <span>Search or jump to</span>
    <kbd>Ctrl K</kbd>
  </button>

  <div class="items">
    <button class="item" onclick={() => app.showHome()} title="Type its task and it starts (Ctrl+N); with options: Ctrl+Shift+N">
      <Icon name="plus" size={13} /> New agent
    </button>
    <button class="item" class:on={app.view === 'automations'} onclick={() => (app.view = 'automations')}>
      <Icon name="refresh" size={13} /> Automations
    </button>
    <button class="item" class:on={app.view === 'codereview'} onclick={() => (app.view = 'codereview')}>
      <Icon name="diff" size={13} /> Code Review
    </button>
  </div>

  <div class="section scroll">
    <div class="shead">
      <span>Investigations</span>
      <button class="tool" title="New investigation" aria-label="New investigation" onclick={() => app.newInvestigation()}><Icon name="plus" size={14} /></button>
    </div>

    {#if app.ws}
      <div class="ws">
        <button class="folder open" onclick={() => (app.view = 'agents')} title={app.remote ? `${app.ws.dir} on ${app.remote}` : app.ws.dir}>
          <Icon name="folder" size={13} />
          <span class="ellipsis">{app.ws.name}</span>
          {#if app.remote}<span class="host mono">{app.remote}</span>{/if}
        </button>
        <ul class="agents">
          {#each app.agents as a, i (a.session)}
            {@const on = app.selected === a.session && app.view === 'agents'}
            {@const st = a.activity.state}
            <li animate:flip={{ duration: 200 }} in:fly={{ y: 4, duration: 200, easing: cubicOut }}>
              <button
                class="agent"
                class:on
                style="--c: var(--agent-{a.color % 8})"
                onclick={() => app.select(a.session)}
                aria-current={on ? 'true' : undefined}
                title="{a.letter} · {a.name}{a.summary || a.goal ? `\n${a.summary || a.goal}` : ''}{a.playbook ? `\n${a.playbook.name}: ${a.playbook.steps.filter((s) => s.state === 'done').length} of ${a.playbook.steps.length} steps` : ''}\nAlt+{i + 1}"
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
      </div>
    {/if}

    {#if others.length}
      <button class="more-head" onclick={() => (othersOpen = !othersOpen)} aria-expanded={othersOpen}>
        <Icon name={othersOpen ? 'chevron-down' : 'chevron-right'} size={12} /> {app.ws ? 'Other investigations' : 'Recent investigations'}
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
    <span class="server s-{status}" title={app.serverError ?? app.ws?.server.url ?? ''}>
      <span class="dot" aria-hidden="true"></span>
      <span class="ellipsis">{statusText[status] ?? status}{#if status === 'running' && app.ws}{' '}<span class="faint">{app.ws.server.version}</span>{/if}</span>
    </span>
    <button class="tool" aria-label="Settings" title="Settings (Ctrl+,)" onclick={() => (app.settingsPage = true)}><Icon name="settings" size={15} /></button>
    <button class="tool" aria-label="Command palette" title="Everything else (Ctrl+K)" onclick={() => (app.palette = true)}><Icon name="more" size={15} /></button>
  </footer>
</nav>

<style>
  .nav {
    display: flex;
    flex-direction: column;
    min-height: 0;
    padding: 10px 8px 8px;
    background: var(--nav-bg);
    border-right: 1px solid var(--line);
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
