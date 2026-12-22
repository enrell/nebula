<script lang="ts">
  // The engines' sessions, to carry on with one as an agent: this folder's, or every folder's. One in another folder is
  // moved here, or resumed in its own folder.
  import { untrack } from 'svelte';
  import { app } from '../lib/app.svelte';
  import { engineName } from '../lib/engine';
  import { ago } from '../lib/format';
  import type { SessionRow } from '../lib/types';
  import Dialog from './Dialog.svelte';
  import Icon from './Icon.svelte';

  let all = $state(false);
  let query = $state('');
  let rows = $state<SessionRow[] | null>(null);
  let busy = $state<string | null>(null);
  let seq = 0;

  async function load() {
    const n = ++seq;
    const r = await app.run<SessionRow[]>('sessions.browse', { all, query });
    // the agents open here are in the navigation already
    if (n === seq) rows = (r ?? []).filter((x) => !x.agent || x.archived);
  }

  $effect(() => {
    if (app.resumeOpen)
      untrack(() => {
        query = '';
        all = false;
        rows = null;
        void load();
      });
  });

  let timer: ReturnType<typeof setTimeout> | undefined;
  function typed() {
    clearTimeout(timer);
    timer = setTimeout(load, 180);
  }

  const name = (dir: string) => dir.split(/[\\/]/).filter(Boolean).pop() ?? dir;

  async function go(r: SessionRow, inFolder?: string) {
    if (busy) return;
    busy = r.id;
    const ok = await app.resume(r.id, inFolder);
    busy = null;
    if (ok) app.resumeOpen = false;
  }
</script>

<Dialog bind:open={app.resumeOpen} title="Resume a session" width={640}>
  <div class="top">
    <label class="search">
      <Icon name="search" size={13} />
      <span class="visually-hidden">Search sessions by title</span>
      <!-- svelte-ignore a11y_autofocus -->
      <input bind:value={query} oninput={typed} placeholder="Search by title" autofocus />
    </label>
    <div class="scope" role="radiogroup" aria-label="Where">
      <button role="radio" aria-checked={!all} class:on={!all} onclick={() => ((all = false), load())}>This folder</button>
      <button role="radio" aria-checked={all} class:on={all} onclick={() => ((all = true), load())}>Every folder</button>
    </div>
  </div>
  <p class="lead faint">The sessions of opencode and Claude Code: the ones you started in a terminal too. A session resumed here becomes an agent, with its whole conversation.</p>
  <ul class="rows scroll" aria-label="Sessions">
    {#if rows === null}
      <li class="none faint">Asking for the sessions…</li>
    {:else}
      {#each rows as r (r.id)}
        <li class="row">
          <div class="main">
            <span class="title ellipsis">{r.title || 'Untitled session'}</span>
            <span class="meta faint">
              <span class="eng">{engineName(r.engine)}</span>{#if r.updated} · {ago(r.updated)}{/if}
              {#if !r.here}<span class="dir mono ellipsis" title={r.directory}>· {r.directory}</span>{/if}
            </span>
          </div>
          {#if r.here || !r.directory}
            <button class="act primary" disabled={!!busy} onclick={() => go(r)}>{busy === r.id ? 'Resuming…' : r.archived ? 'Restore' : 'Resume'}</button>
          {:else}
            <button class="act" disabled={!!busy || app.ws?.dir === r.directory} onclick={() => go(r, r.directory)} title="Open {r.directory} and resume it there">In {name(r.directory)}</button>
            {#if r.engine !== 'claude'}<button class="act primary" disabled={!!busy} onclick={() => go(r)} title="Move it to {app.ws?.dir}: its tools work here from now on">{busy === r.id ? 'Moving…' : 'Move here'}</button>{/if}
          {/if}
        </li>
      {:else}
        <li class="none faint">{query ? 'No session has that in its title.' : all ? 'There are no sessions yet.' : 'No session in this folder yet: look in every folder.'}</li>
      {/each}
    {/if}
  </ul>
</Dialog>

<style>
  .top {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  .search {
    flex: 1;
    display: flex;
    align-items: center;
    gap: 8px;
    height: 30px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    color: var(--text-3);
  }
  .search input {
    flex: 1;
    border: 0;
    outline: none;
    background: transparent;
    color: var(--text);
    font: inherit;
  }
  .scope {
    display: flex;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    overflow: hidden;
  }
  .scope button {
    height: 28px;
    padding: 0 10px;
    border: 0;
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .scope button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .lead {
    margin: 10px 0 8px;
    font-size: var(--text-sm);
  }
  .rows {
    list-style: none;
    margin: 0;
    padding: 0;
    max-height: 52vh;
    overflow-y: auto;
    border-top: 1px solid var(--line);
  }
  .row {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 9px 2px;
    border-bottom: 1px solid var(--line);
  }
  .main {
    flex: 1;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .title {
    font-weight: 500;
  }
  .meta {
    display: flex;
    gap: 4px;
    min-width: 0;
    font-size: var(--text-xs);
  }
  .dir {
    min-width: 0;
  }
  .act {
    height: 26px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    font-size: var(--text-sm);
    white-space: nowrap;
  }
  .act:hover:not(:disabled) {
    background: var(--hover);
  }
  .act.primary {
    border-color: var(--text);
    background: var(--text);
    color: var(--bg);
  }
  .act:disabled {
    opacity: 0.5;
  }
  .none {
    padding: 18px 2px;
  }
</style>
