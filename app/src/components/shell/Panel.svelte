<script lang="ts">
  // The right side: tools as tabs beside the agent (Live working, Case, Requests, Tests, Review, Subagents, Files,
  // Terminal, Browser, Side chat, Pull requests). "+" opens the Tools page with what the session touched lately. A tool
  // can take the whole window (expand) and come back.
  import { untrack } from 'svelte';
  import { flip, fly, still } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app, TOOLS, type Tool } from '../../lib/app.svelte';
  import { touched } from '../../lib/recent';
  import Icon from '../Icon.svelte';
  import Aside from '../../screens/agents/Aside.svelte';
  import Case from '../../screens/Case.svelte';
  import Requests from '../../screens/Requests.svelte';
  import Tests from '../../screens/Tests.svelte';
  import Review from '../../screens/Review.svelte';
  import Subagents from '../../tools/Subagents.svelte';
  import Files from '../../tools/Files.svelte';
  import Gallery from '../../tools/Gallery.svelte';
  import Terminal from '../../tools/Terminal.svelte';
  import Chat from '../../tools/Chat.svelte';
  import Browser from '../../tools/Browser.svelte';
  import PullRequests from '../../tools/PullRequests.svelte';

  const meta = (t: Tool) => TOOLS.find((x) => x.id === t)!;
  const recent = $derived.by(() => {
    const a = app.agent;
    if (!a) return [];
    const sessions = [a.session, ...(a.subagents ?? []).map((s) => s.session)];
    return touched(sessions.flatMap((s) => app.timelines[s] ?? []), 12);
  });
  const recentIcon = { file: 'file', link: 'link', pr: 'diff' } as const;

  let shells = $state<string[]>([]);
  $effect(() => {
    const dir = app.ws?.dir;
    const open = new Set(app.projects.map((p) => p.dir));
    const keep = untrack(() => shells).filter((d) => open.has(d) && app.panel.tabs.includes('terminal'));
    if (dir && app.panel.active === 'terminal' && !keep.includes(dir)) keep.push(dir);
    if (keep.join('\n') !== untrack(() => shells).join('\n')) shells = keep;
  });

  // more tabs than fit: the one in use comes into view, and the sides that hide some fade out
  let strip: HTMLDivElement | undefined = $state();
  let past = $state(false);
  let more = $state(false);
  function edges() {
    if (!strip) return;
    past = strip.scrollLeft > 1;
    more = strip.scrollLeft + strip.clientWidth < strip.scrollWidth - 1;
  }
  $effect(() => {
    const tab = app.panel.active;
    void app.panel.tabs.length;
    if (!strip) return;
    const seen = new ResizeObserver(() => {
      strip?.querySelector(`[data-tool="${tab}"]`)?.scrollIntoView({ inline: 'nearest', block: 'nearest', behavior: still() ? 'auto' : 'smooth' });
      edges();
    });
    seen.observe(strip);
    return () => seen.disconnect();
  });

  async function openRecent(r: (typeof recent)[number]) {
    if (r.kind === 'file') {
      app.openTool('files');
      app.fileToOpen = r.value;
    } else if (r.kind === 'pr') {
      app.openTool('prs');
    } else {
      app.openTool('browser');
      app.browserUrl = r.value;
    }
  }
</script>

<aside class="panel" class:expanded={app.panel.expanded} aria-label="Tools" in:fly={{ x: 16, duration: 200, easing: cubicOut }}>
  <header class="bar">
    <div class="tabs" role="tablist" aria-label="Open tools" class:left={past} class:right={more} bind:this={strip} onscroll={edges} onwheel={(e) => !e.deltaX && strip && (strip.scrollLeft += e.deltaY)}>
    {#each app.panel.tabs as t (t)}
      {@const m = meta(t)}
      <div class="tab" class:on={app.panel.active === t} data-tool={t} animate:flip={{ duration: 180 }} in:fly={{ x: 8, duration: 160, easing: cubicOut }}>
        <button role="tab" aria-selected={app.panel.active === t} onclick={() => (app.panel.active = t)}><Icon name={m.icon} size={13} /> {m.label}</button>
        <button class="close" aria-label="Close {m.label}" title="Close" onclick={() => app.closeTool(t)}><Icon name="x" size={11} /></button>
      </div>
    {/each}
    </div>
    <button class="tool" class:on={app.panel.active === 'launcher'} aria-label="Open a tool" title="Tools" onclick={() => (app.panel.active = 'launcher')}><Icon name="plus" size={14} /></button>
    <span class="grow"></span>
    <button class="tool" aria-label={app.panel.expanded ? 'Back beside the agent' : 'Use the whole window'} title={app.panel.expanded ? 'Back beside the agent' : 'Use the whole window'} onclick={() => (app.panel.expanded = !app.panel.expanded)}><Icon name={app.panel.expanded ? 'collapse' : 'expand'} size={14} /></button>
    <button class="tool" aria-label="Hide the panel" title="Hide (Ctrl+\)" onclick={() => ((app.panel.open = false), (app.panel.expanded = false))}><Icon name="x" size={14} /></button>
  </header>

  <!-- a workspace's shell goes on while another tool or another workspace is in view -->
  {#each shells as dir (dir)}
    <div class="body shell" hidden={!(app.panel.active === 'terminal' && dir === app.ws?.dir)}><Terminal {dir} /></div>
  {/each}
  {#key app.ws?.dir}
  <div class="body" hidden={app.panel.active === 'terminal'}>
    {#if app.panel.active === 'launcher'}
      <div class="launcher scroll">
        <div class="lwrap">
          <h3>Tools</h3>
          <div class="grid">
            {#each app.tools as t (t.id)}
              <button class="card" onclick={() => app.openTool(t.id)} title={t.hint}>
                <Icon name={t.icon} size={14} />
                <span class="ellipsis">{t.label}</span>
                {#if app.keyOf(t.id)}<span class="k">{app.keyOf(t.id)}</span>{/if}
              </button>
            {/each}
          </div>
          <h3>Recent</h3>
          {#if recent.length}
            <ul class="recent">
              {#each recent as r (r.kind + r.value)}
                <li><button onclick={() => openRecent(r)} title={r.value}><Icon name={recentIcon[r.kind]} size={13} /><span class="ellipsis">{r.label}</span><span class="faint k">{r.kind === 'pr' ? 'pull request' : r.kind}</span></button></li>
              {/each}
            </ul>
          {:else}
            <p class="faint empty">Files, links and pull requests from this session show up here.</p>
          {/if}
        </div>
      </div>
    {:else if app.panel.active === 'live'}
      {#if app.agent}<Aside agent={app.agent} embedded onclose={() => (app.panel.open = false)} />{:else}<p class="faint empty pad">Open an agent to see what it tries.</p>{/if}
    {:else if app.panel.active === 'case'}<Case />
    {:else if app.panel.active === 'requests'}<Requests />
    {:else if app.panel.active === 'tests'}<Tests />
    {:else if app.panel.active === 'review'}<Review />
    {:else if app.panel.active === 'subagents'}<Subagents />
    {:else if app.panel.active === 'gallery'}<Gallery />
    {:else if app.panel.active === 'files'}<Files />
    {:else if app.panel.active === 'chat'}<Chat />
    {:else if app.panel.active === 'browser'}<Browser />
    {:else if app.panel.active === 'prs'}<PullRequests />{/if}
  </div>
  {/key}
</aside>

<style>
  .body[hidden] {
    display: none;
  }
  .panel {
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
    background: var(--bg-1);
    border-left: 1px solid var(--line);
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 4px;
    height: 44px;
    padding: 0 8px;
    border-bottom: 1px solid var(--line);
  }
  .tabs {
    --l: 0px;
    --r: 0px;
    display: flex;
    gap: 4px;
    min-width: 0;
    overflow-x: auto;
    scrollbar-width: none;
    mask-image: linear-gradient(90deg, transparent, black var(--l), black calc(100% - var(--r)), transparent);
  }
  .tabs.left {
    --l: 28px;
  }
  .tabs.right {
    --r: 28px;
  }
  .tab {
    display: flex;
    align-items: center;
    height: 28px;
    border-radius: var(--radius);
    color: var(--text-2);
    flex: none;
  }
  .tab button[role='tab'] {
    display: flex;
    align-items: center;
    gap: 7px;
    height: 28px;
    padding: 0 4px 0 10px;
    border: 0;
    background: transparent;
    color: inherit;
    min-width: 110px;
    font-size: var(--text-sm);
    font-weight: 500;
    white-space: nowrap;
  }
  .tab .close {
    display: grid;
    place-items: center;
    width: 20px;
    height: 20px;
    margin-right: 4px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-3);
    opacity: 0;
  }
  .tab:hover .close,
  .tab.on .close {
    opacity: 1;
  }
  .tab .close:hover {
    background: var(--hover);
    color: var(--text);
  }
  .tab:hover {
    background: var(--hover);
  }
  .tab.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .tool {
    display: grid;
    place-items: center;
    width: 28px;
    height: 28px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
    flex: none;
  }
  .tool:hover,
  .tool.on {
    background: var(--hover);
    color: var(--text);
  }
  .grow {
    flex: 1;
  }
  .body {
    flex: 1;
    min-height: 0;
    position: relative;
    overflow: hidden;
  }
  .body > :global(*) {
    height: 100%;
  }
  .launcher {
    height: 100%;
    overflow-y: auto;
    display: flex;
    justify-content: center;
  }
  .lwrap {
    width: min(460px, 100% - 48px);
    padding: 15vh 0 40px;
  }
  h3 {
    margin: 0 0 12px;
    font-size: var(--text-md);
    font-weight: 600;
  }
  .grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 6px 16px;
    margin-bottom: 32px;
  }
  .card {
    display: flex;
    align-items: center;
    gap: 10px;
    height: 44px;
    padding: 0 12px;
    border: 0;
    border-radius: var(--radius);
    background: var(--bg-3);
    color: var(--text);
    font-size: var(--text-sm);
    text-align: left;
    min-width: 0;
    transition: background var(--dur-1) var(--ease);
  }
  .card:hover {
    background: var(--bg-4);
  }
  .card span:not(.k) {
    flex: 1;
  }
  .k {
    font-size: 11px;
    color: var(--text-3);
    white-space: nowrap;
  }
  .recent {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .recent button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 10px;
    height: 32px;
    padding: 0 10px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    text-align: left;
  }
  .recent button:hover {
    background: var(--hover);
    color: var(--text);
  }
  .recent .ellipsis {
    flex: 1;
  }
  .empty {
    padding: 4px 12px;
    font-size: var(--text-sm);
  }
  .pad {
    padding: 24px;
  }
</style>
