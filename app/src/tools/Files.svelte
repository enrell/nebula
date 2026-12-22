<script lang="ts">
  // The workspace's files: a tree on the left, the file on the right with its line numbers, and a quick open (Ctrl+P)
  // that finds a file by the letters of its path. "Add to message" quotes the file, or what you selected in it, in the
  // agent's draft.
  import { app } from '../lib/app.svelte';
  import { kindOf } from '../lib/media';
  import Icon from '../components/Icon.svelte';
  import Media from '../components/media/Media.svelte';

  interface Entry {
    name: string;
    path: string;
    rel: string;
    dir: boolean;
    size: number | null;
  }
  interface File {
    path: string;
    rel: string;
    size: number;
    truncated: boolean;
    binary: boolean;
    text: string;
  }

  let tree = $state<Record<string, Entry[]>>({});
  let openDirs = $state<Record<string, boolean>>({});
  let file = $state<File | null>(null);
  let q = $state('');
  let found = $state<string[]>([]);
  let index = $state(0);
  let finder: HTMLInputElement | undefined = $state();
  let viewer: HTMLDivElement | undefined = $state();
  const lines = $derived(file && !file.binary ? file.text.replace(/\n$/, '').split('\n') : []);

  async function load(dir: string) {
    const r = await app.run<{ entries: Entry[] }>('files.entries', { dir });
    if (r) tree[dir] = r.entries;
  }
  async function open(path: string) {
    const r = await app.run<File>('files.read', { path });
    if (r) {
      file = r;
      viewer?.scrollTo({ top: 0 });
    }
  }
  function toggle(e: Entry) {
    openDirs[e.rel] = !openDirs[e.rel];
    if (openDirs[e.rel] && !tree[e.rel]) void load(e.rel);
  }

  $effect(() => {
    if (app.ws && !tree['']) void load('');
  });
  // a file asked for elsewhere (the panel's Recent)
  $effect(() => {
    const p = app.fileToOpen;
    if (!p) return;
    app.fileToOpen = null;
    void open(p);
  });
  // quick open: what the letters typed find
  let timer: ReturnType<typeof setTimeout> | undefined;
  $effect(() => {
    const query = q.trim();
    clearTimeout(timer);
    if (!query) {
      found = [];
      return;
    }
    timer = setTimeout(async () => {
      const r = await app.run<{ files: string[] }>('files.find', { query });
      found = r?.files ?? [];
      index = 0;
    }, 120);
  });
  function findKey(e: KeyboardEvent) {
    if (e.key === 'ArrowDown') (e.preventDefault(), (index = Math.min(index + 1, found.length - 1)));
    else if (e.key === 'ArrowUp') (e.preventDefault(), (index = Math.max(index - 1, 0)));
    else if (e.key === 'Enter' && found[index]) (e.preventDefault(), void open(found[index]), (q = ''));
    else if (e.key === 'Escape') (q = '');
  }
  function quote() {
    const a = app.agent;
    if (!a || !file) return;
    const sel = window.getSelection();
    const picked = sel && viewer && !sel.isCollapsed && viewer.contains(sel.anchorNode) ? sel.toString() : '';
    app.ask(a.session, picked ? `In ${file.rel}:\n\`\`\`\n${picked.trim()}\n\`\`\`\n` : `Look at ${file.rel}.`);
  }
  // Ctrl+P (the window's shortcut) puts the focus in the finder
  $effect(() => {
    if (app.focusFinder && finder) {
      finder.focus();
      finder.select();
      app.focusFinder = false;
    }
  });
  const size = (n: number) => (n < 1024 ? `${n} B` : n < 1 << 20 ? `${(n / 1024).toFixed(1)} KB` : `${(n / (1 << 20)).toFixed(1)} MB`);
</script>

{#snippet branch(dir: string, depth: number)}
  {#each tree[dir] ?? [] as e (e.path)}
    <li>
      <button class="node" class:on={file?.path === e.path} style="padding-left: {8 + depth * 14}px" onclick={() => (e.dir ? toggle(e) : open(e.path))} title={e.rel}>
        {#if e.dir}<Icon name={openDirs[e.rel] ? 'chevron-down' : 'chevron-right'} size={11} />{:else}<span class="spacer"></span>{/if}
        <Icon name={e.dir ? 'folder' : 'file'} size={13} />
        <span class="ellipsis">{e.name}</span>
      </button>
      {#if e.dir && openDirs[e.rel]}<ul>{@render branch(e.rel, depth + 1)}</ul>{/if}
    </li>
  {/each}
{/snippet}

<div class="files">
  <div class="find">
    <Icon name="search" size={13} />
    <input bind:this={finder} bind:value={q} onkeydown={findKey} placeholder="Go to file" aria-label="Go to file" autocomplete="off" spellcheck="false" />
    <kbd>Ctrl P</kbd>
    {#if q.trim()}
      <ul class="found" role="listbox" aria-label="Files found">
        {#each found as f, i (f)}
          <li><button role="option" aria-selected={i === index} class:on={i === index} onclick={() => (open(f), (q = ''))} onmouseenter={() => (index = i)}><Icon name="file" size={13} /><span class="mono ellipsis">{f}</span></button></li>
        {:else}
          <li class="none faint">No file matches.</li>
        {/each}
      </ul>
    {/if}
  </div>
  <div class="split">
    <nav class="tree scroll" aria-label="Workspace files">
      <ul>{@render branch('', 0)}</ul>
    </nav>
    <section class="view" aria-label="File">
      {#if file}
        <header class="fhead">
          <span class="mono ellipsis path" title={file.path}>{file.rel}</span>
          <span class="faint">{size(file.size)}{file.truncated ? ' · first 1 MB' : ''}</span>
          {#if app.agent}<button class="add" onclick={quote} title="Quote this file, or what you selected in it, in {app.agent.name}'s draft"><Icon name="plus" size={12} /> Add to message</button>{/if}
        </header>
        <div class="code scroll selectable" bind:this={viewer}>
          {#if kindOf(file.rel)}<div class="look"><Media paths={[file.path]} rev={file.size} /></div>{/if}
          {#if file.binary && kindOf(file.rel)}
            <!-- seen above -->
          {:else if file.binary}
            <p class="faint pad">A binary file: nothing to show as text.</p>
          {:else}
            <table class="mono">
              <tbody>
                {#each lines as l, i (i)}<tr><td class="n">{i + 1}</td><td class="l">{l || ' '}</td></tr>{/each}
              </tbody>
            </table>
          {/if}
        </div>
      {:else}
        <p class="faint pad">Choose a file, or press Ctrl+P and type part of its name.</p>
      {/if}
    </section>
  </div>
</div>

<style>
  .files {
    display: flex;
    flex-direction: column;
    height: 100%;
  }
  .find {
    position: relative;
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 8px;
    padding: 0 8px;
    height: 30px;
    border-radius: var(--radius);
    background: var(--raised);
    color: var(--text-3);
  }
  .find input {
    flex: 1;
    min-width: 0;
    border: 0;
    outline: none;
    background: transparent;
    color: var(--text);
  }
  .find input:focus-visible {
    box-shadow: none;
  }
  .found {
    position: absolute;
    top: 34px;
    left: 0;
    right: 0;
    z-index: 20;
    max-height: 320px;
    overflow-y: auto;
    list-style: none;
    margin: 0;
    padding: 4px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
  }
  .found button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 8px;
    height: 28px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text);
    text-align: left;
  }
  .found button.on {
    background: var(--hover);
  }
  .none {
    padding: 8px;
    font-size: var(--text-sm);
  }
  .split {
    flex: 1;
    min-height: 0;
    display: grid;
    grid-template-columns: minmax(160px, 34%) minmax(0, 1fr);
    border-top: 1px solid var(--line);
  }
  .tree {
    overflow: auto;
    border-right: 1px solid var(--line);
    padding: 4px 0;
  }
  .tree ul {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .node {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 6px;
    height: 26px;
    padding-right: 8px;
    border: 0;
    background: transparent;
    color: var(--text-2);
    text-align: left;
    font-size: var(--text-sm);
  }
  .node:hover {
    background: var(--hover);
    color: var(--text);
  }
  .node.on {
    background: var(--raised-2);
    color: var(--text);
  }
  .spacer {
    width: 11px;
    flex: none;
  }
  .view {
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
  }
  .fhead {
    display: flex;
    align-items: center;
    gap: 10px;
    height: 34px;
    padding: 0 10px;
    border-bottom: 1px solid var(--line);
    font-size: var(--text-sm);
  }
  .path {
    flex: 1;
    min-width: 0;
  }
  .add {
    display: flex;
    align-items: center;
    gap: 5px;
    height: 24px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    font-size: var(--text-sm);
    white-space: nowrap;
  }
  .add:hover {
    border-color: var(--line-3);
  }
  .code {
    flex: 1;
    overflow: auto;
  }
  table {
    border-collapse: collapse;
    font-size: 12px;
    line-height: 1.55;
  }
  .n {
    position: sticky;
    left: 0;
    min-width: 44px;
    padding: 0 10px 0 8px;
    text-align: right;
    color: var(--text-3);
    background: var(--bg-1);
    user-select: none;
    vertical-align: top;
  }
  .l {
    padding: 0 16px 0 4px;
    white-space: pre;
    color: var(--text);
  }
  .look {
    padding: 6px 12px;
  }
  .pad {
    padding: 20px;
    font-size: var(--text-sm);
  }
</style>
