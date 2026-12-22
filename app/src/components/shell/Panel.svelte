<script lang="ts">
  // The right side: tools as tabs beside the agent (Overview, Case, Requests, Tests, Review, Subagents, Files,
  // Terminal, Browser, Side chat, Pull requests). "+" opens the Tools page with what the session touched lately. A tool
  // can take the whole window (expand) and come back.
  import { flip, fly } from '../../lib/motion';
  import { strip } from '../../lib/strip';
  import { cubicOut } from 'svelte/easing';
  import { app, TOOLS, type Tool } from '../../lib/app.svelte';
  import { touched } from '../../lib/recent';
  import Resizer from './Resizer.svelte';
  import Icon from '../Icon.svelte';
  import Overview from '../../screens/agents/Overview.svelte';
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
  {#if !app.tight && !app.panel.expanded}<Resizer side="panel" label="Resize the tools" />{/if}
  <header class="bar">
    <div class="tabs strip" role="tablist" aria-label="Open tools" use:strip={`[data-tool="${app.panel.active}"]`}>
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
    <button class="tool" aria-label="Hide the panel" title="Hide it (Ctrl+\)" onclick={() => ((app.panelOpen = false), (app.panel.expanded = false))}><Icon name="panel" size={15} /></button>
  </header>

  {#key app.ws?.dir}
  <div class="body">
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
    {:else if app.panel.active === 'overview'}
      {#if app.agent}{#key app.agent.session}<Overview agent={app.agent} />{/key}{/if}
    {:else if app.panel.active === 'terminal'}<Terminal dir={app.ws!.dir} />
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
  .panel {
    position: relative;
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
    padding: 0 8px 0 calc(8px + var(--lead, 0px) * 1.2);
    border-bottom: 1px solid var(--line);
  }
  .tabs {
    display: flex;
    gap: 4px;
    min-width: 0;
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
    padding: 0 6px 0 10px;
    border: 0;
    background: transparent;
    color: inherit;
    font-size: var(--text-sm);
    font-weight: 500;
    white-space: nowrap;
  }
  .tab .close {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    margin-right: 2px;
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
    /* a tool lays itself out by the room it has here, not by the window's */
    container: tool / inline-size;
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
    padding: clamp(24px, 12vh, 120px) 0 40px;
  }
  h3 {
    margin: 0 0 12px;
    font-size: var(--text-md);
    font-weight: 600;
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(200px, 1fr));
    gap: 6px;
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
</style>
