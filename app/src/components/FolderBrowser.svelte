<script lang="ts">
  // The folders of the machine nebula-core runs on (another one, over SSH), to choose a workspace there by clicking
  // and typing instead of writing its path: a breadcrumb, the subfolders filtered as you type, a new folder, and the
  // folders that already are workspaces marked. Keys: ↑ ↓ move, Enter goes in, Backspace on an empty filter goes up,
  // Ctrl+Enter opens the folder you are in, or the path typed in the filter (/srv/x, ~/cases); Enter goes to that path.
  import { untrack } from 'svelte';
  import { fly } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import Icon from './Icon.svelte';
  import Button from './Button.svelte';

  interface Folder {
    name: string;
    path: string;
    workspace: boolean;
    git: boolean;
  }
  interface Listing {
    dir: string;
    parent: string | null;
    home: string;
    sep: string;
    folders: Folder[];
    more: boolean;
  }

  let { onopen, action = 'Open this folder' }: { onopen: (dir: string) => void; action?: string } = $props();
  let listing = $state<Listing | null>(null);
  let filter = $state('');
  let index = $state(0);
  let hidden = $state(false);
  let error = $state('');
  let naming = $state(false);
  let newName = $state('');
  let input: HTMLInputElement | undefined = $state();
  let list: HTMLUListElement | undefined = $state();

  const isPath = $derived(/^(~|\/|[A-Za-z]:[\\/])/.test(filter.trim()));
  const shown = $derived(isPath || !listing ? [] : listing.folders.filter((f) => f.name.toLowerCase().includes(filter.trim().toLowerCase())));
  // the breadcrumb: the home folder as ~, then each folder down to this one
  const crumbs = $derived.by(() => {
    if (!listing) return [];
    const { dir, home, sep } = listing;
    const out: { label: string; path: string }[] = [];
    let rest = dir;
    if (dir === home || dir.startsWith(home + sep)) {
      out.push({ label: '~', path: home });
      rest = dir.slice(home.length);
    } else {
      const root = sep === '/' ? '/' : dir.slice(0, 3);
      out.push({ label: root, path: root });
      rest = dir.slice(root.length);
    }
    let at = out[0].path;
    for (const part of rest.split(sep).filter(Boolean)) {
      at = at.endsWith(sep) ? at + part : at + sep + part;
      out.push({ label: part, path: at });
    }
    return out;
  });

  // a deep folder keeps one line: the first, then … for the middle (it goes there), then the last three
  const shownCrumbs = $derived(crumbs.length <= 5 ? crumbs : [crumbs[0], { label: '…', path: crumbs[crumbs.length - 4].path }, ...crumbs.slice(-3)]);

  // the folder being read, if any: only the last one asked for is shown
  let reading: Promise<boolean> | null = null;
  let asked = 0;
  function go(dir: string): Promise<boolean> {
    return (reading = read(dir, ++asked));
  }
  async function read(dir: string, n: number): Promise<boolean> {
    const typed = filter;
    const r = await app.run<Listing>('fs.list', { dir, hidden }).catch(() => null);
    if (n !== asked) return false;
    reading = null;
    if (!r) {
      error = `Cannot open ${dir}`;
      return false;
    }
    error = '';
    listing = r;
    if (filter === typed) filter = ''; // what was typed meanwhile stays
    index = 0;
    naming = false;
    list?.scrollTo({ top: 0 });
    input?.focus();
    return true;
  }

  // the folder in view is the answer: a path typed, or a folder still being read, is waited for, never the one before
  async function choose() {
    const ok = await (isPath ? go(filter.trim()) : (reading ?? true));
    if (ok && listing) onopen(listing.dir);
  }

  // where to start: next to the last workspace opened there, else the home folder
  $effect(() => {
    if (listing) return;
    const last = app.settings?.recent[0];
    untrack(() => void go(last ? last.replace(/[\\/][^\\/]+[\\/]?$/, '') || '~' : '~'));
  });

  function key(e: KeyboardEvent) {
    if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') {
      e.preventDefault();
      void choose();
    } else if (e.key === 'ArrowDown') {
      e.preventDefault();
      index = Math.min(index + 1, shown.length - 1);
      scroll();
    } else if (e.key === 'ArrowUp') {
      e.preventDefault();
      index = Math.max(index - 1, 0);
      scroll();
    } else if (e.key === 'Enter') {
      e.preventDefault();
      if (isPath) void go(filter.trim());
      else if (shown[index]) void go(shown[index].path);
    } else if (e.key === 'Backspace' && !filter && listing?.parent) {
      e.preventDefault();
      void go(listing.parent);
    }
  }
  function scroll() {
    queueMicrotask(() => list?.querySelector('.on')?.scrollIntoView({ block: 'nearest' }));
  }
  async function make() {
    if (!listing || !newName.trim()) return;
    const r = await app.run<{ path: string }>('fs.mkdir', { dir: listing.dir, name: newName.trim() });
    newName = '';
    if (r) await go(r.path);
  }
</script>

<div class="browser">
  <div class="head">
    <nav class="crumbs" aria-label="Folder">
      {#each shownCrumbs as c, i (c.path)}
        {#if i > 0 && !/[\\/]$/.test(shownCrumbs[i - 1].label)}<span class="sep" aria-hidden="true">/</span>{/if}
        <button class="crumb mono" class:here={c.path === listing?.dir} title={c.label === '…' ? c.path : undefined} onclick={() => go(c.path)}>{c.label}</button>
      {/each}
    </nav>
    <button class="tool" class:on={hidden} title={hidden ? 'Hide hidden folders' : 'Show hidden folders'} aria-pressed={hidden} onclick={() => ((hidden = !hidden), listing && go(listing.dir))}><Icon name="eye" size={14} /></button>
    <button class="tool" title="New folder here" onclick={() => ((naming = true), queueMicrotask(() => document.getElementById('fb-new')?.focus()))}><Icon name="plus" size={14} /></button>
  </div>

  <label class="filter">
    <Icon name="search" size={14} />
    <span class="visually-hidden">Filter folders, or type a path</span>
    <!-- svelte-ignore a11y_autofocus -->
    <input bind:this={input} bind:value={filter} onkeydown={key} oninput={() => (index = 0)} placeholder="Filter, or type a path: ~/cases" autocomplete="off" spellcheck="false" autofocus />
    {#if isPath}<span class="go faint">Enter to go there</span>{/if}
  </label>

  {#if naming}
    <form class="newrow" transition:fly={{ y: -4, duration: 140, easing: cubicOut }} onsubmit={(e) => (e.preventDefault(), make())}>
      <Icon name="folder" size={15} />
      <label class="visually-hidden" for="fb-new">New folder name</label>
      <input id="fb-new" bind:value={newName} placeholder="New folder name" autocomplete="off" spellcheck="false" onkeydown={(e) => e.key === 'Escape' && ((naming = false), input?.focus())} />
      <Button size="sm" type="submit" disabled={!newName.trim()}>Create</Button>
    </form>
  {/if}

  <ul class="list scroll" bind:this={list} aria-label="Folders">
    {#if isPath}
      <li class="item on"><button class="row" onclick={() => go(filter.trim())}><Icon name="folder" size={15} /> <span class="ellipsis">Go to <span class="mono">{filter.trim()}</span></span></button></li>
    {/if}
    {#if listing?.parent && !filter}
      <li><button class="row up" onclick={() => go(listing!.parent!)}><Icon name="arrow" size={14} /> <span class="faint">Up to {crumbs[crumbs.length - 2]?.label ?? 'parent'}</span></button></li>
    {/if}
    {#each shown as f, i (f.path)}
      <li class="item" class:on={i === index} onmouseenter={() => (index = i)}>
        <button class="row" onclick={() => go(f.path)}>
          <Icon name="folder" size={15} />
          <span class="name ellipsis">{f.name}</span>
          {#if f.workspace}<span class="tag ws">workspace</span>{:else if f.git}<span class="tag">git</span>{/if}
        </button>
        {#if f.workspace}<button class="open-it" title="Open {f.name} as the workspace" onclick={() => onopen(f.path)}>Open</button>{/if}
      </li>
    {:else}
      {#if listing && !isPath}<li class="empty faint">{filter ? 'No folder matches.' : 'No folders here.'}</li>{/if}
    {/each}
    {#if listing?.more}<li class="empty faint">Only the first 1000 folders: filter to find the others.</li>{/if}
  </ul>

  <div class="foot" data-act>
    <span class="mono faint ellipsis" title={isPath ? filter.trim() : listing?.dir}>{error || (isPath ? filter.trim() : listing?.dir) || 'Reading…'}</span>
    <Button variant="primary" icon="folder" kbd="Ctrl ⏎" disabled={!listing} onclick={choose}>{action}</Button>
  </div>
</div>

<style>
  .browser {
    display: flex;
    flex-direction: column;
    border-radius: var(--radius-lg);
    background: var(--raised);
    box-shadow: var(--shadow-card);
    overflow: hidden;
  }
  .head {
    display: flex;
    align-items: center;
    gap: 4px;
    padding: 8px 8px 4px 10px;
  }
  .crumbs {
    flex: 1;
    min-width: 0;
    display: flex;
    align-items: center;
    gap: 1px;
    overflow: hidden;
    white-space: nowrap;
  }
  .crumb.here {
    overflow: hidden;
    text-overflow: ellipsis;
    min-width: 0;
  }
  .crumb {
    height: 22px;
    padding: 0 5px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: 12px;
  }
  .crumb:hover {
    background: var(--hover);
    color: var(--text);
  }
  .crumb.here {
    color: var(--text);
    font-weight: 600;
  }
  .sep {
    color: var(--text-3);
    font-size: 12px;
  }
  .tool {
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .tool:hover,
  .tool.on {
    background: var(--hover);
    color: var(--text);
  }
  .filter {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 4px 8px 6px;
    padding: 0 10px;
    height: 32px;
    border-radius: var(--radius);
    background: var(--bg-1);
    color: var(--text-3);
  }
  .filter:focus-within {
    box-shadow: inset 0 0 0 1px var(--accent);
  }
  .filter input,
  .newrow input {
    flex: 1;
    min-width: 0;
    border: 0;
    outline: none;
    background: transparent;
    color: var(--text);
    font-family: var(--font-mono);
    font-size: 12.5px;
  }
  .filter input:focus-visible,
  .newrow input:focus-visible {
    box-shadow: none;
  }
  .go {
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .newrow {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 0 8px 6px;
    padding: 4px 4px 4px 10px;
    border-radius: var(--radius);
    background: var(--bg-1);
    color: var(--text-3);
  }
  .list {
    list-style: none;
    margin: 0;
    padding: 0 6px 6px;
    flex: 0 1 264px;
    min-height: 132px;
    overflow-y: auto;
  }
  .row {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 9px;
    height: 32px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
    text-align: left;
  }
  .row .name {
    flex: 1;
    color: var(--text);
  }
  .item {
    position: relative;
  }
  .item.on .row,
  .row:hover {
    background: var(--hover);
  }
  .item:has(.open-it) .row {
    padding-right: 64px;
  }
  .row.up :global(.icon) {
    transform: rotate(180deg);
  }
  .tag {
    padding: 0 6px;
    border-radius: var(--radius);
    background: var(--bg-3);
    color: var(--text-3);
    font-size: 10.5px;
    line-height: 16px;
  }
  .tag.ws {
    background: var(--accent-bg);
    color: var(--accent);
  }
  .open-it {
    position: absolute;
    right: 6px;
    top: 5px;
    border: 0;
    padding: 0 8px;
    border-radius: var(--radius);
    background: var(--accent);
    color: var(--text-inverse);
    font-size: 11.5px;
    font-weight: 600;
    line-height: 22px;
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .item.on .open-it,
  .item:hover .open-it,
  .open-it:focus-visible {
    opacity: 1;
  }
  .empty {
    padding: 18px 8px;
    font-size: var(--text-sm);
    text-align: center;
  }
  .foot {
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 8px 8px 8px 12px;
    border-top: 1px solid var(--line);
  }
  .foot .mono {
    flex: 1;
    min-width: 0;
    font-size: 12px;
  }
</style>
