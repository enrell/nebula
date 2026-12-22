<script lang="ts">
  // One image, video, sound or 3D model, small: a click opens it large. It is read only once it is about to be seen.
  import { fade } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import { canPlay, NO_PLAYER, hold, sizeText, thumb, type Place } from '../../lib/media';
  import type { MediaFile } from '../../lib/types';
  import Icon from '../Icon.svelte';
  import Sound from './Sound.svelte';
  import { watch } from '../../lib/watch.svelte';
  let { file, place = {}, square = false, onopen }: { file: MediaFile; place?: Place; square?: boolean; onopen: () => void } = $props();

  const ICON = { image: 'image', video: 'play', audio: 'sound', model: 'cube' } as const;
  const name = $derived(file.rel.split('/').pop() ?? file.rel);
  let el: HTMLElement | undefined = $state();
  let seen = $state(false);
  $effect(() => {
    if (!el || seen) return;
    const o = new IntersectionObserver((e) => e.some((x) => x.isIntersecting) && (seen = true), { rootMargin: '300px' });
    o.observe(el);
    return () => o.disconnect();
  });
  // undefined: on its way; null: it has no picture
  let src = $state<string | null | undefined>(undefined);
  let failed = $state('');
  // the same file listed again is the same picture, and a sound that is playing goes on
  watch(() => [seen, app.scope, file.path, file.time, file.size], () => {
    if (!seen) return;
    const f = file;
    let live = true;
    src = undefined;
    failed = '';
    // a sound plays where it is; the rest shows small
    if (f.kind === 'audio' && !square) {
      if (!canPlay()) return void ((src = null), (failed = 'cannot play here'));
      const h = hold(app.scope, app.media, f, place);
      h.url.then((u) => live && (src = u), (e: Error) => live && ((src = null), (failed = e.message)));
      return () => ((live = false), h.release());
    }
    void thumb(app.scope, app.media, f, place, square ? 360 : 720).then((u) => live && (src = u));
    return () => (live = false);
  });
</script>

{#if file.kind === 'audio' && !square}
  <div class="sound" bind:this={el} title={failed && !canPlay() ? NO_PLAYER : undefined}>
    <Icon name="sound" size={14} />
    <span class="name ellipsis" title={file.rel}>{name}</span>
    {#if src}<Sound {src} {name} />{:else}<span class="faint">{failed || sizeText(file.size)}</span>{/if}
  </div>
{:else}
  <button class="tile" class:square bind:this={el} onclick={onopen} title="{file.rel} · {sizeText(file.size)}" aria-label="Open {name}">
    {#if src}
      <img {src} alt={name} in:fade={{ duration: 220 }} />
      {#if file.kind !== 'image'}<span class="kind"><Icon name={ICON[file.kind]} size={12} /></span>{/if}
    {:else}
      <span class="blank" class:wait={src === undefined && file.kind !== 'audio'}><Icon name={ICON[file.kind]} size={20} /></span>
    {/if}
    {#if square || src === null}<span class="name ellipsis">{name}</span>{/if}
  </button>
{/if}

<style>
  .tile {
    position: relative;
    display: grid;
    max-width: min(420px, 100%);
    padding: 0;
    overflow: hidden;
    border: 0;
    border-radius: var(--radius-lg);
    background: var(--raised);
    box-shadow: inset 0 0 0 1px var(--line);
    color: var(--text-3);
    cursor: zoom-in;
    transition: transform var(--dur-2) var(--ease);
  }
  .tile:active {
    transform: scale(0.985);
  }
  .tile img {
    display: block;
    max-width: 100%;
    max-height: 300px;
    transition: opacity var(--dur-1) var(--ease);
  }
  .tile:hover img {
    opacity: 0.9;
  }
  .square {
    width: 100%;
    max-width: none;
    aspect-ratio: 1;
  }
  .square img {
    width: 100%;
    height: 100%;
    max-width: none;
    max-height: none;
    object-fit: cover;
  }
  .blank {
    display: grid;
    place-items: center;
    width: 200px;
    height: 140px;
  }
  .square .blank {
    width: 100%;
    height: 100%;
  }
  .wait {
    animation: wait 1.4s ease-in-out infinite;
  }
  @keyframes wait {
    50% {
      opacity: 0.35;
    }
  }
  .kind {
    position: absolute;
    top: 8px;
    right: 8px;
    display: grid;
    place-items: center;
    width: 22px;
    height: 22px;
    border-radius: 50%;
    background: rgb(0 0 0 / 0.55);
    color: #fff;
  }
  .tile .name {
    position: absolute;
    inset: auto 0 0;
    padding: 18px 10px 8px;
    background: linear-gradient(transparent, rgb(0 0 0 / 0.65));
    color: #fff;
    font-size: var(--text-xs);
    text-align: left;
  }
  .square .name {
    opacity: 0;
    transition: opacity var(--dur-2) var(--ease);
  }
  /* no picture behind it: the name is on the tile itself */
  .tile:has(.blank) .name {
    background: none;
    color: var(--text-2);
  }
  .square:hover .name,
  .square:focus-visible .name,
  .square:has(.blank) .name {
    opacity: 1;
  }
  .sound {
    display: flex;
    align-items: center;
    gap: 10px;
    width: min(520px, 100%);
    min-height: 44px;
    padding: 4px 12px;
    border-radius: var(--radius-lg);
    background: var(--raised);
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .sound .name {
    flex: 0 1 auto;
    min-width: 60px;
    max-width: 45%;
  }
</style>
