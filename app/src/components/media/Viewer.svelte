<script lang="ts">
  // One file over the whole window: arrows go through the others, Escape closes it
  import { fade, scale } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { copy } from '../../lib/export';
  import { canPlay, NO_PLAYER, hold, sizeText } from '../../lib/media';
  import { reducedMotion } from '../../lib/look';
  import Button from '../Button.svelte';
  import Icon from '../Icon.svelte';
  import Sound from './Sound.svelte';

  const v = $derived(app.viewing);
  const file = $derived(v?.files[v.index]);
  let box: HTMLDivElement | undefined = $state();
  let before: Element | null = null;
  const open = $derived(!!v);
  $effect(() => {
    if (open) {
      before = document.activeElement;
      queueMicrotask(() => box?.focus());
    } else if (before instanceof HTMLElement) before.focus();
  });

  let url = $state('');
  let part = $state(0);
  let error = $state('');
  let real = $state(false);
  $effect(() => {
    url = '';
    error = '';
    part = 0;
    real = false;
    if (!v || !file) return;
    if ((file.kind === 'audio' || file.kind === 'video') && !canPlay()) return void (error = `${NO_PLAYER} Copy its path to open it with another program.`);
    let live = true;
    const h = hold(app.scope, app.media, file, v.place, (p) => live && (part = p));
    h.url.then((u) => live && (url = u), (e: Error) => live && (error = e.message));
    return () => ((live = false), h.release());
  });

  let canvas: HTMLCanvasElement | undefined = $state();
  let triangles = $state(0);
  $effect(() => {
    if (!canvas || !url || !file) return;
    const [c, u, p] = [canvas, url, file.path];
    let stop: (() => void) | undefined;
    let live = true;
    void import('../../lib/model3d')
      .then((m) => m.show(c, u, p, !reducedMotion(app.look)))
      .then((s) => (live ? ((stop = s.stop), (triangles = s.triangles)) : s.stop()))
      .catch((e: Error) => live && (error = `This model could not be opened: ${e.message}`));
    return () => ((live = false), stop?.());
  });

  function go(d: number) {
    if (!v || v.files.length < 2) return;
    app.viewing = { ...v, index: (v.index + d + v.files.length) % v.files.length };
  }
  // the arrows move inside a player that has the focus
  const seeks = (t: EventTarget | null) => t instanceof HTMLMediaElement || t instanceof HTMLInputElement;
  function key(e: KeyboardEvent) {
    if (e.key === 'Escape') (e.preventDefault(), (app.viewing = null));
    else if (e.key === 'ArrowLeft' && !seeks(e.target)) go(-1);
    else if (e.key === 'ArrowRight' && !seeks(e.target)) go(1);
    else if (e.key === 'Tab' && box) {
      const f = [...box.querySelectorAll<HTMLElement>('button, video, input')];
      const at = f.indexOf(document.activeElement as HTMLElement);
      e.preventDefault();
      f[(at + (e.shiftKey ? -1 : 1) + f.length) % f.length]?.focus();
    } else return;
    e.stopPropagation();
  }
  function attach() {
    const a = app.agent;
    if (!a || !file) return;
    app.ensureComposer(a.session);
    const c = app.composer(a.session);
    if (!c.files.some((f) => f.path === file.path)) c.files = [...c.files, { name: file.rel, path: file.path }];
    app.viewing = null;
    app.toast('ok', `Added to ${a.name}'s message`);
  }
  async function copyPath() {
    if (file) (await copy(file.path)) ? app.toast('ok', 'Path copied') : app.toast('error', 'Could not copy the path');
  }
</script>

{#if v && file}
  <div class="viewer" bind:this={box} role="dialog" aria-modal="true" aria-label={file.rel} tabindex="-1" onkeydown={key} transition:fade={{ duration: 160 }}>
    <header>
      <span class="name ellipsis" title={file.path}>{file.rel}</span>
      <span class="faint">{sizeText(file.size)}{file.kind === 'model' && triangles ? ` · ${triangles.toLocaleString()} triangles` : ''}{v.files.length > 1 ? ` · ${v.index + 1} of ${v.files.length}` : ''}</span>
      <span class="grow"></span>
      {#if app.agent && !v.place.task}<Button size="sm" variant="ghost" icon="plus" onclick={attach}>Add to message</Button>{/if}
      <Button size="sm" variant="ghost" icon="copy" onclick={copyPath}>Copy path</Button>
      <Button size="sm" variant="ghost" icon="x" label="Close (Esc)" onclick={() => (app.viewing = null)} />
    </header>
    <!-- svelte-ignore a11y_click_events_have_key_events, a11y_no_static_element_interactions -->
    <div class="stage scroll" class:real onclick={(e) => e.target === e.currentTarget && (app.viewing = null)}>
      {#if error}<p class="error">{error}</p>
      {:else if !url}<div class="bar" role="progressbar" aria-label="Reading it" aria-valuenow={Math.round(part * 100)}><span style="transform: scaleX({part})"></span></div>
      {:else}
        {#key url}
          {#if file.kind === 'image'}
            <button class="pic" onclick={() => (real = !real)} aria-label={real ? 'Fit it to the window' : 'See it at its real size'} in:scale={{ start: 0.98, duration: 200, easing: cubicOut }}><img src={url} alt={file.rel} /></button>
          {:else if file.kind === 'video'}
            <!-- svelte-ignore a11y_media_has_caption -->
            <video src={url} controls autoplay loop onerror={() => (error = 'This video cannot be played here. Copy its path to open it with another program.')}></video>
          {:else if file.kind === 'audio'}
            <div class="sound"><Sound src={url} name={file.rel} autoplay /></div>
          {:else}
            <canvas bind:this={canvas} aria-label="3D model: drag to turn it, scroll to come closer"></canvas>
          {/if}
        {/key}
      {/if}
    </div>
    {#if v.files.length > 1}
      <button class="go prev" onclick={() => go(-1)} aria-label="Previous"><Icon name="chevron-left" size={18} /></button>
      <button class="go next" onclick={() => go(1)} aria-label="Next"><Icon name="chevron-right" size={18} /></button>
    {/if}
  </div>
{/if}

<style>
  .viewer {
    position: fixed;
    inset: 0;
    z-index: 80;
    display: flex;
    flex-direction: column;
    background: var(--bg);
    outline: none;
  }
  header {
    display: flex;
    align-items: center;
    gap: 10px;
    flex: none;
    height: var(--titlebar);
    padding: 0 10px 0 16px;
    font-size: var(--text-sm);
  }
  .name {
    font-weight: 500;
  }
  .grow {
    flex: 1;
  }
  .stage {
    flex: 1;
    min-height: 0;
    display: grid;
    place-items: center;
    padding: 0 64px 32px;
    overflow: hidden;
  }
  .stage.real {
    overflow: auto;
  }
  .pic {
    display: grid;
    place-items: center;
    padding: 0;
    border: 0;
    background: none;
    cursor: zoom-in;
    min-width: 0;
    min-height: 0;
    max-width: 100%;
    height: 100%;
  }
  .pic img {
    max-width: 100%;
    max-height: calc(100vh - var(--titlebar) - 32px);
    border-radius: var(--radius);
  }
  .real .pic {
    max-width: none;
    height: auto;
    cursor: zoom-out;
  }
  .real .pic img {
    max-width: none;
    max-height: none;
  }
  video {
    max-width: 100%;
    max-height: calc(100vh - var(--titlebar) - 32px);
    border-radius: var(--radius);
  }
  canvas {
    width: 100%;
    height: 100%;
    cursor: grab;
    outline: none;
  }
  canvas:active {
    cursor: grabbing;
  }
  .sound {
    display: flex;
    width: min(520px, 100%);
  }
  .bar {
    width: 180px;
    height: 3px;
    overflow: hidden;
    border-radius: 2px;
    background: var(--bg-4);
  }
  .bar span {
    display: block;
    height: 100%;
    background: var(--text-2);
    transform-origin: left;
    transition: transform 160ms linear;
  }
  .error {
    max-width: 440px;
    color: var(--text-2);
  }
  .go {
    position: absolute;
    top: 50%;
    display: grid;
    place-items: center;
    width: 36px;
    height: 36px;
    border: 0;
    border-radius: 50%;
    background: var(--raised);
    color: var(--text-2);
    transition: background var(--dur-1) var(--ease), color var(--dur-1) var(--ease);
  }
  .go:hover {
    background: var(--bg-4);
    color: var(--text);
  }
  .prev {
    left: 14px;
  }
  .next {
    right: 14px;
  }
</style>
