<script lang="ts">
  // The files among these paths that can be looked at, side by side; nothing when there are none
  import { app } from '../../lib/app.svelte';
  import type { Place } from '../../lib/media';
  import type { MediaFile } from '../../lib/types';
  import Tile from './Tile.svelte';
  let { paths, session, task, rev = 0, onfound }: { paths: string[]; session?: string; task?: number; rev?: number | string; onfound?: (n: number) => void } = $props();
  const place = $derived<Place>({ ...(session ? { session } : {}), ...(task ? { task } : {}) });
  let files = $state<MediaFile[]>([]);
  const wanted = $derived(paths.join('\n'));
  $effect(() => {
    void rev;
    if (!wanted) return void (files = []);
    let live = true;
    app.media<{ files: MediaFile[] }>('media.find', { ...place, paths: wanted.split('\n') }).then(
      (r) => live && ((files = r.files), onfound?.(files.length)),
      () => {},
    );
    return () => (live = false);
  });
</script>

{#if files.length}
  <div class="media">
    {#each files as f, i (f.path)}<Tile file={f} {place} onopen={() => (app.viewing = { files, index: i, place })} />{/each}
  </div>
{/if}

<style>
  .media {
    display: flex;
    flex-wrap: wrap;
    align-items: flex-start;
    gap: 8px;
    margin: 8px 0;
  }
</style>
