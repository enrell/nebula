<script lang="ts">
  import { app, VIEWS } from '../lib/app.svelte';
  import Icon from './Icon.svelte';

  const status = $derived(app.ws?.server.status ?? (app.connected ? 'none' : 'down'));
  const unanalyzed = $derived((app.ws?.catalog ?? []).filter((e) => e.kind === 'request' && !(e.fields.analyzed === true || (typeof e.fields.analyzed_by === 'string' && e.fields.analyzed_by))).length);
  // one underline that slides to the screen in view
  let tabEls = $state<Record<string, HTMLElement | undefined>>({});
  let bar = $state({ left: 0, width: 0 });
  $effect(() => {
    const el = tabEls[app.view];
    void app.waiting.length;
    void unanalyzed;
    if (!el) return;
    const place = () => (bar = { left: el.offsetLeft + 10, width: el.offsetWidth - 20 });
    place();
    const ro = new ResizeObserver(place);
    ro.observe(el);
    return () => ro.disconnect();
  });
  const statusText: Record<string, string> = {
    running: 'opencode',
    starting: 'Starting opencode…',
    reconnecting: 'Reconnecting…',
    failed: 'opencode failed',
    none: 'No workspace',
    down: 'Core not reachable',
  };
</script>

<header class="bar" data-tauri-drag-region>
  <div class="brand" data-tauri-drag-region>
    <svg class="mark" width="18" height="18" viewBox="0 0 24 24" aria-hidden="true">
      <circle cx="12" cy="12" r="9" fill="none" stroke="currentColor" stroke-width="1.6" opacity="0.45" />
      <circle cx="12" cy="12" r="4.2" fill="currentColor" />
      <circle cx="19" cy="6.5" r="1.6" fill="var(--accent)" />
    </svg>
    {#if app.ws}
      <button class="ws" onclick={() => (app.palette = true)} title={app.remote ? `${app.ws.dir} on ${app.remote}` : app.ws.dir}>
        {#if app.remote}<span class="host mono" title="The workspace is on {app.remote}, over SSH">{app.remote}</span>{/if}
        <span class="ellipsis">{app.ws.name}</span>
        <Icon name="chevron-down" size={12} />
      </button>
    {:else}
      <span class="name">nebula</span>
    {/if}
  </div>

  {#if app.ws}
    <nav class="tabs" aria-label="Screens">
      {#each VIEWS as v (v.id)}
        <button class="tab" bind:this={tabEls[v.id]} class:on={app.view === v.id} aria-current={app.view === v.id ? 'page' : undefined} onclick={() => (v.id === 'agents' && app.waiting.length ? app.jumpWaiting() : (app.view = v.id))} title={v.id === 'agents' && app.waiting.length ? `${app.waiting.length} waiting for you: opens the next one (Ctrl+J)` : `${v.label} (Ctrl+${v.key})`}>
          {v.label}
          {#if v.id === 'agents' && app.waiting.length}<span class="count warn" aria-label="{app.waiting.length} waiting for you">{app.waiting.length}</span>{/if}
          {#if v.id === 'case' && app.unseen}<span class="dot-new" aria-label="{app.unseen} changed since you looked" title="{app.unseen} changed since you looked"></span>{/if}
          {#if v.id === 'requests' && unanalyzed}<span class="count warn" aria-label="{unanalyzed} not analyzed" title="{unanalyzed} requests no agent analyzed">{unanalyzed}</span>{/if}
        </button>
      {/each}
      <span class="underline" aria-hidden="true" style="left: {bar.left}px; width: {bar.width}px"></span>
    </nav>
  {/if}

  <div class="right" data-tauri-drag-region>
    <span class="server s-{status}" title={app.serverError ?? app.ws?.server.url ?? ''}>
      <span class="dot" aria-hidden="true"></span>
      {statusText[status] ?? status}{#if status === 'running' && app.ws}<span class="faint"> {app.ws.server.version}</span>{/if}
    </span>
    <button class="search" onclick={() => (app.palette = true)} aria-label="Command palette">
      <Icon name="search" size={14} />
      <span>Search or run a command</span>
      <kbd>Ctrl K</kbd>
    </button>
    <button class="icon-btn" aria-label="Settings" title="Settings (Ctrl+,)" onclick={() => (app.settingsOpen = true)}>
      <Icon name="settings" size={16} />
    </button>
  </div>
</header>

<style>
  .bar {
    display: flex;
    align-items: center;
    gap: var(--space-4);
    padding: 0 var(--space-3) 0 var(--space-4);
    background: var(--bg);
    border-bottom: 1px solid var(--line);
    min-width: 0;
  }
  .brand {
    display: flex;
    align-items: center;
    gap: 8px;
    min-width: 0;
    flex: 0 1 auto;
  }
  .mark {
    color: var(--text);
    flex: none;
  }
  .name {
    font-weight: 600;
    letter-spacing: -0.01em;
  }
  .ws {
    display: flex;
    align-items: center;
    gap: 5px;
    max-width: 240px;
    height: 28px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    font-weight: 600;
    letter-spacing: -0.01em;
  }
  .ws:hover {
    background: var(--bg-3);
  }
  .ws :global(.icon) {
    color: var(--text-3);
  }
  .tabs {
    position: relative;
    display: flex;
    align-items: stretch;
    height: 100%;
    gap: 2px;
  }
  .tab {
    position: relative;
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 0 10px;
    border: 0;
    background: transparent;
    color: var(--text-3);
    font-weight: 500;
    transition: color var(--dur-1) var(--ease);
  }
  .tab:hover {
    color: var(--text-2);
  }
  .tab.on {
    color: var(--text);
  }
  .underline {
    position: absolute;
    bottom: -1px;
    height: 2px;
    border-radius: 2px;
    background: var(--text);
    transition: left 220ms var(--ease), width 220ms var(--ease);
  }
  .dot-new {
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--accent);
  }
  .host {
    padding: 0 6px;
    border-radius: 4px;
    background: var(--accent-bg);
    color: var(--accent);
    font-size: 11px;
    line-height: 18px;
  }
  .count {
    min-width: 17px;
    height: 17px;
    padding: 0 5px;
    border-radius: 9px;
    font-size: 10.5px;
    font-weight: 600;
    line-height: 17px;
    text-align: center;
    color: var(--text);
    background: var(--bg-4);
  }
  .count.warn {
    color: var(--needs);
    background: var(--needs-bg);
  }
  .right {
    margin-left: auto;
    display: flex;
    align-items: center;
    gap: var(--space-2);
    min-width: 0;
  }
  .server {
    display: flex;
    align-items: center;
    gap: 6px;
    font-size: var(--text-sm);
    color: var(--text-2);
    white-space: nowrap;
    margin-right: 4px;
  }
  .dot {
    width: 7px;
    height: 7px;
    border-radius: 50%;
    background: var(--text-3);
  }
  .s-running .dot {
    background: var(--ok);
  }
  .s-starting .dot,
  .s-reconnecting .dot {
    background: var(--warn);
    animation: blink 1s ease-in-out infinite;
  }
  .s-failed .dot,
  .s-down .dot {
    background: var(--bad);
  }
  @keyframes blink {
    50% {
      opacity: 0.3;
    }
  }
  .search {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 28px;
    width: 260px;
    padding: 0 6px 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-1);
    color: var(--text-3);
    transition: border-color var(--dur-1) var(--ease);
  }
  .search span {
    flex: 1;
    text-align: left;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .search:hover {
    border-color: var(--line-3);
    color: var(--text-2);
  }
  .icon-btn {
    display: grid;
    place-items: center;
    width: 30px;
    height: 30px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .icon-btn:hover {
    background: var(--bg-3);
    color: var(--text);
  }
  @media (max-width: 1100px) {
    .search span,
    .search kbd {
      display: none;
    }
    .search {
      width: 30px;
      justify-content: center;
      padding: 0;
    }
  }
</style>
