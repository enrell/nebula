<script lang="ts">
  // What was made in this workspace: its images, videos, sounds and 3D models, the newest first
  import { app } from '../lib/app.svelte';
  import type { MediaFile } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import Tile from '../components/media/Tile.svelte';

  let files = $state<MediaFile[] | null>(null);
  let total = $state(0);
  async function load() {
    const r = await app.run<{ files: MediaFile[]; total: number }>('media.list');
    files = r?.files ?? [];
    total = r?.total ?? 0;
  }
  // read again whenever an agent begins or ends its turn
  const turns = $derived(app.agents.map((a) => a.session + a.activity.state).join());
  $effect(() => {
    void turns;
    void load();
  });
  const KINDS = [['image', 'Images'], ['video', 'Videos'], ['audio', 'Sounds'], ['model', '3D']] as const;
  let only = $state<MediaFile['kind'] | ''>('');
  const there = $derived(KINDS.filter(([k]) => files?.some((f) => f.kind === k)));
  const kind = $derived(there.some(([k]) => k === only) ? only : '');
  const shown = $derived((files ?? []).filter((f) => !kind || f.kind === kind));
</script>

<div class="gallery">
  <div class="bar">
    {#if there.length > 1}
      <div class="kinds" role="radiogroup" aria-label="What to show">
        {#each [['', 'All'], ...there] as [k, label] (k)}<button role="radio" aria-checked={kind === k} class:on={kind === k} onclick={() => (only = k as typeof only)}>{label}</button>{/each}
      </div>
    {:else if files?.length}<span class="faint">{total} file{total === 1 ? '' : 's'}</span>{/if}
    <span class="grow"></span>
    <button class="again" aria-label="Look again" title="Look again" onclick={load}><Icon name="refresh" size={13} /></button>
  </div>
  {#if files && !files.length}
    <div class="none">
      <Icon name="image" size={22} />
      <p>Images, videos, sounds and 3D models saved in this folder show up here.</p>
    </div>
  {:else}
    <div class="grid scroll">
      {#each shown as f, i (f.path + f.time)}<Tile file={f} square onopen={() => (app.viewing = { files: shown, index: i, place: {} })} />{/each}
      {#if files && total > files.length}<p class="faint rest">The {files.length} newest of {total}.</p>{/if}
    </div>
  {/if}
</div>

<style>
  .gallery {
    display: flex;
    flex-direction: column;
    height: 100%;
  }
  .bar {
    display: flex;
    align-items: center;
    flex: none;
    height: 40px;
    padding: 0 8px 0 12px;
    font-size: var(--text-sm);
  }
  .grow {
    flex: 1;
  }
  .kinds {
    display: flex;
    gap: 2px;
  }
  .kinds button {
    height: 24px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .kinds button:hover {
    background: var(--hover);
  }
  .kinds button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .again {
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .again:hover {
    background: var(--hover);
    color: var(--text);
  }
  .grid {
    flex: 1;
    min-height: 0;
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(132px, 1fr));
    align-content: start;
    gap: 6px;
    padding: 2px 12px 16px;
  }
  .rest {
    grid-column: 1 / -1;
    font-size: var(--text-xs);
  }
  .none {
    display: grid;
    justify-items: center;
    align-content: center;
    gap: 10px;
    flex: 1;
    padding: 24px;
    color: var(--text-3);
    text-align: center;
  }
  .none p {
    max-width: 240px;
    margin: 0;
    font-size: var(--text-sm);
  }
</style>
