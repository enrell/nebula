<script lang="ts">
  // An image of a message over the whole window. One still in the draft can be marked (an arrow, a box, a stroke, words,
  // a part hidden), cropped and commented; one already sent is looked at, or taken back into the draft to be marked.
  // What is done to it stays when it closes, and each step can be undone.
  import { untrack } from 'svelte';
  import { fade } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import { COLORS, draw, FONT, fontOf, load, moved, named, paint, rectOf, render, slip, within, type Edit, type Mark, type Point, type Rect, type Tool } from '../../lib/markup';
  import Button from '../Button.svelte';
  import Icon from '../Icon.svelte';

  const TOOLS: { id: Tool; name: string; icon: string; key: string }[] = [
    { id: 'arrow', name: 'Arrow', icon: 'arrow-up-right', key: 'a' },
    { id: 'box', name: 'Box', icon: 'square', key: 'b' },
    { id: 'pen', name: 'Draw', icon: 'pencil', key: 'd' },
    { id: 'text', name: 'Text', icon: 'text', key: 't' },
    { id: 'hide', name: 'Hide: painted over, and never sent', icon: 'eye-off', key: 'h' },
    { id: 'crop', name: 'Crop', icon: 'crop', key: 'c' },
  ];

  const v = $derived(app.picture);
  const draft = $derived(v?.draft ? app.composer(v.draft) : null);
  const list = $derived(draft ? draft.files.flatMap((f, at) => (f.data && f.mime?.startsWith('image/') ? [{ at, name: f.name, src: f.edit?.source ?? f.data, comment: f.comment ?? '' }] : [])) : (v?.sent ?? []).map((f, at) => ({ at, name: f.name, src: f.image!, comment: f.comment ?? '' })));
  const pic = $derived(list[Math.min(v?.index ?? 0, list.length - 1)]);
  const open = $derived(!!v && !!pic);
  // an animation would lose its movement, and a drawing in SVG its lines
  const markable = $derived(!!draft && !!pic && !/^data:image\/(gif|svg)/.test(pic.src));

  let box = $state<HTMLDivElement>();
  let canvas = $state<HTMLCanvasElement>();
  let img = $state.raw<HTMLImageElement>();
  let failed = $state(false);
  let real = $state(false);
  let tool = $state<Tool | null>(null);
  let color = $state(COLORS[0].id);
  // the marks and the crop as they are, and as they were before each step
  type Step = { marks: Mark[]; crop: Rect | null };
  let now = $state.raw<Step>({ marks: [], crop: null });
  let past = $state.raw<Step[]>([]);
  let future = $state.raw<Step[]>([]);
  let making = $state.raw<Mark | null>(null);
  let writing = $state<{ at: Point; text: string } | null>(null);
  let cropping = $state.raw<Rect | null>(null);
  let comment = $state('');
  let before: Element | null = null;

  $effect(() => {
    if (open) {
      before ??= document.activeElement;
      queueMicrotask(() => box?.focus());
    } else {
      if (before instanceof HTMLElement) before.focus();
      before = null;
    }
  });

  // the picture in view, with what was done to it
  const at = $derived(open ? `${v!.draft ?? ''}:${pic!.at}:${pic!.src.length}` : '');
  $effect(() => {
    if (!at) return;
    return untrack(() => {
      const e = draft?.files[pic!.at].edit;
      now = { marks: e?.marks ?? [], crop: e?.crop ?? null };
      [past, future, making, writing, cropping, img, failed, real, comment] = [[], [], null, null, null, undefined, false, false, pic!.comment];
      if (tool === 'crop') tool = null;
      // the button that led here may be gone, and the focus with it
      if (box && !box.contains(document.activeElement)) box.focus();
      let live = true;
      load(pic!.src).then(
        (i) => live && (img = i),
        () => live && (failed = true),
      );
      return () => (live = false);
    });
  });

  const W = $derived(img?.naturalWidth || 1);
  const H = $derived(img?.naturalHeight || 1);
  // while it is cropped all of it shows, for more of it to be taken back
  const shown = $derived<Rect>(tool !== 'crop' && now.crop ? now.crop : { x: 0, y: 0, w: W, h: H });
  $effect(() => {
    if (!canvas || !img) return;
    paint(canvas, img, now.marks, tool === 'crop' ? null : now.crop);
    if (making) draw(canvas.getContext('2d')!, making, W, H);
  });

  function step(next: Step) {
    past = [...past, now];
    future = [];
    now = next;
  }
  function undo() {
    if (!past.length) return;
    future = [now, ...future];
    now = past.at(-1)!;
    past = past.slice(0, -1);
    if (tool === 'crop') cropping = now.crop ?? { x: 0, y: 0, w: W, h: H };
  }
  function redo() {
    if (!future.length) return;
    past = [...past, now];
    now = future[0];
    future = future.slice(1);
    if (tool === 'crop') cropping = now.crop ?? { x: 0, y: 0, w: W, h: H };
  }

  function choose(t: Tool | null) {
    write();
    if (tool === 'crop') crop();
    tool = tool === t ? null : t;
    if (tool === 'crop') cropping = now.crop ?? { x: 0, y: 0, w: W, h: H };
  }
  function crop() {
    if (!cropping) return;
    const r = within(cropping, W, H);
    const all = r.w === W && r.h === H;
    cropping = null;
    if (JSON.stringify(all ? null : r) !== JSON.stringify(now.crop)) step({ ...now, crop: all ? null : r });
  }
  function write() {
    const w = writing;
    writing = null;
    if (w?.text.trim()) step({ ...now, marks: [...now.marks, { kind: 'text', at: w.at, text: w.text.trimEnd(), color }] });
  }

  const point = (e: PointerEvent): Point => {
    const r = canvas!.getBoundingClientRect();
    return [shown.x + ((e.clientX - r.left) / r.width) * shown.w, shown.y + ((e.clientY - r.top) / r.height) * shown.h];
  };
  let from: Point | null = null;
  let corner: string | null = null;
  let was: Rect | null = null;
  function down(e: PointerEvent) {
    if (e.button || !img || !markable || !tool) return;
    const p = point(e);
    if (tool === 'text') {
      // the click that ends a text does not start another
      if (writing) return write();
      e.preventDefault();
      writing = { at: p, text: '' };
      return;
    }
    (e.currentTarget as Element).setPointerCapture(e.pointerId);
    from = p;
    if (tool === 'crop') {
      corner = (e.target as HTMLElement).dataset.corner ?? null;
      was = cropping;
      // all of it has nowhere to be moved to: a new part is drawn
      if (corner === '' && was?.w === W && was.h === H) corner = null;
      return;
    }
    making = tool === 'pen' ? { kind: 'pen', points: [p], color } : tool === 'hide' ? { kind: 'hide', from: p, to: p } : { kind: tool, from: p, to: p, color };
  }
  function move(e: PointerEvent) {
    if (!from) return;
    const p = point(e);
    if (tool === 'crop') {
      // by a corner, by its middle, or a new one drawn from where the pointer went down
      cropping = corner !== null && was ? moved(was, corner, p[0] - from[0], p[1] - from[1], W, H) : within(rectOf(from, p), W, H);
    } else if (making?.kind === 'pen') making = { ...making, points: [...making.points, p] };
    else if (making && 'to' in making) making = { ...making, to: p };
  }
  function up() {
    if (!from) return;
    from = null;
    if (tool === 'crop') {
      if (cropping && (cropping.w < 8 || cropping.h < 8)) cropping = was;
      return;
    }
    const m = making;
    making = null;
    if (m && !slip(m, W, H)) step({ ...now, marks: [...now.marks, m] });
  }

  /** what was done to it goes to the draft */
  async function keep() {
    write();
    if (tool === 'crop') crop();
    if (!draft || !pic) return;
    const f = draft.files[pic.at];
    const said = comment.trim();
    if ((f.comment ?? '') !== said) f.comment = said || undefined;
    if (!past.length) return;
    const plain = !now.marks.length && !now.crop;
    const edit: Edit | undefined = plain ? undefined : { source: pic.src, marks: now.marks, crop: now.crop };
    const mime = /^data:([^;,]+)/.exec(pic.src)?.[1] ?? 'image/png';
    past = [];
    const made = edit ? await render(edit, mime) : { data: pic.src, mime };
    Object.assign(f, { ...made, edit, name: named(f.name, made.mime) });
  }
  let busy = false;
  async function leave(then: () => void) {
    if (busy) return;
    busy = true;
    try {
      await keep();
      then();
    } catch (e) {
      app.toast('error', `The marks could not be drawn: ${(e as Error).message}`);
    } finally {
      busy = false;
    }
  }
  const close = () => leave(() => ((app.picture = null), (tool = null)));
  const go = (d: number) => list.length > 1 && leave(() => (app.picture = { ...v!, index: (v!.index + d + list.length) % list.length }));

  /** one that was sent, in the draft again */
  function again() {
    const a = app.agent;
    if (!a || !pic) return;
    app.ensureComposer(a.session);
    const c = app.composer(a.session);
    c.files = [...c.files, { name: pic.name, data: pic.src, mime: /^data:([^;,]+)/.exec(pic.src)?.[1] ?? 'image/png' }];
    app.picture = { draft: a.session, index: c.files.filter((f) => f.data && f.mime?.startsWith('image/')).length - 1 };
  }

  const typing = (t: EventTarget | null) => t instanceof HTMLInputElement || t instanceof HTMLTextAreaElement;
  function key(e: KeyboardEvent) {
    const mod = e.ctrlKey || e.metaKey;
    if (e.key === 'Escape') {
      e.preventDefault();
      if (writing) writing = null;
      else if (tool) choose(null);
      else void close();
    } else if (e.key === 'Tab' && box) {
      const f = [...box.querySelectorAll<HTMLElement>('button:not(:disabled), input, textarea')];
      const i = f.indexOf(document.activeElement as HTMLElement);
      e.preventDefault();
      f[(i + (e.shiftKey ? -1 : 1) + f.length) % f.length]?.focus();
    } else if (!typing(e.target) && mod && e.key.toLowerCase() === 'z') (e.preventDefault(), e.shiftKey ? redo() : undo());
    else if (!typing(e.target) && mod && e.key.toLowerCase() === 'y') (e.preventDefault(), redo());
    else if (!typing(e.target) && !mod && !e.altKey) {
      const t = markable && TOOLS.find((x) => x.key === e.key.toLowerCase());
      if (t) (e.preventDefault(), choose(t.id));
      else if (e.key === 'ArrowLeft') void go(-1);
      else if (e.key === 'ArrowRight') void go(1);
      else if (e.key === 'Enter' && tool === 'crop' && !(e.target instanceof HTMLButtonElement)) choose(null);
    }
    e.stopPropagation();
  }
  const pct = (n: number, of: number) => `${(n / of) * 100}%`;
  // the words being written are as tall as they will be drawn
  let wide = $state(0);
  const grown = (el: HTMLTextAreaElement) => {
    const size = () => ((el.style.width = '0'), (el.style.height = '0'), (el.style.width = `${el.scrollWidth + 4}px`), (el.style.height = `${el.scrollHeight}px`));
    queueMicrotask(() => (el.focus(), size()));
    el.addEventListener('input', size);
  };
</script>

{#if v && pic}
  <div class="picture" bind:this={box} role="dialog" aria-modal="true" aria-label={pic.name} tabindex="-1" onkeydown={key} transition:fade={{ duration: 160 }}>
    <header>
      <span class="name ellipsis" title={pic.name}>{pic.name}</span>
      <span class="faint size">{#if img}{shown.w} × {shown.h}{/if}{list.length > 1 ? ` · ${v.index + 1} of ${list.length}` : ''}</span>
      {#if markable}
        <div class="tools" role="toolbar" aria-label="Mark the image">
          {#each TOOLS as t (t.id)}
            <button class="tool" aria-pressed={tool === t.id} aria-label={t.name} title="{t.name} ({t.key.toUpperCase()})" disabled={!img} onclick={() => choose(t.id)}><Icon name={t.icon} size={15} /></button>
          {/each}
          <span class="sep"></span>
          <span class="colors" role="radiogroup" aria-label="Color">
            {#each COLORS as c (c.id)}<button role="radio" aria-checked={color === c.id} aria-label={c.name} title={c.name} onclick={() => (color = c.id)}><span style:background={c.id}></span></button>{/each}
          </span>
          <span class="sep"></span>
          <button class="tool" aria-label="Undo" title="Undo (Ctrl+Z)" disabled={!past.length} onclick={undo}><Icon name="undo" size={15} /></button>
          <button class="tool" aria-label="Redo" title="Redo (Ctrl+Shift+Z)" disabled={!future.length} onclick={redo}><Icon name="redo" size={15} /></button>
          <button class="tool word" disabled={!now.marks.length && !now.crop} title="Take off every mark and the crop" onclick={() => (step({ marks: [], crop: null }), tool === 'crop' && (cropping = { x: 0, y: 0, w: W, h: H }))}>Original</button>
        </div>
      {/if}
      <span class="grow"></span>
      {#if draft}<Button size="sm" variant="primary" onclick={close}>Done</Button>
      {:else}
        {#if app.agent}<Button size="sm" variant="ghost" icon="pencil" onclick={again}>Mark and send again</Button>{/if}
        <Button size="sm" variant="ghost" icon="x" label="Close (Esc)" onclick={close} />
      {/if}
    </header>

    <!-- svelte-ignore a11y_click_events_have_key_events, a11y_no_static_element_interactions -->
    <div class="stage scroll" class:real onclick={(e) => e.target === e.currentTarget && !tool && close()}>
      {#if failed}<p class="error">This image cannot be shown here. It goes to the agent as it is.</p>
      {:else if img}
        <!-- svelte-ignore a11y_no_static_element_interactions -->
        <div class="paper t-{tool ?? 'none'}" style:--ratio={shown.w / shown.h} style:--w="{shown.w}px" bind:clientWidth={wide} onpointerdown={down} onpointermove={move} onpointerup={up} onpointercancel={up} onclick={() => !tool && (real = !real)}>
          <canvas bind:this={canvas} aria-label={pic.name}></canvas>
          {#if tool === 'crop' && cropping}
            <div class="crop" data-corner="" style:left={pct(cropping.x, W)} style:top={pct(cropping.y, H)} style:width={pct(cropping.w, W)} style:height={pct(cropping.h, H)}>
              {#each ['nw', 'ne', 'sw', 'se'] as c (c)}<span class="corner {c}" data-corner={c}></span>{/each}
            </div>
          {/if}
          {#if writing}
            <textarea class="words" aria-label="Text on the image" spellcheck="false" bind:value={writing.text} use:grown onblur={write} onpointerdown={(e) => e.stopPropagation()} onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && !e.isComposing && (e.preventDefault(), write())} style:color style:font={FONT.replace('{}', String((fontOf(W, H) * wide) / shown.w))} style:left={pct(writing.at[0] - shown.x, shown.w)} style:top={pct(writing.at[1] - shown.y, shown.h)}></textarea>
          {/if}
        </div>
      {/if}
    </div>

    {#if draft}
      <footer>
        <label class="visually-hidden" for="picture-comment">Comment on this image</label>
        <textarea id="picture-comment" rows="1" placeholder="Comment on this image: what should the agent look at?" bind:value={comment} onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && !e.isComposing && (e.preventDefault(), void close())}></textarea>
      </footer>
    {:else if pic.comment}<footer><p class="selectable">{pic.comment}</p></footer>{/if}

    {#if list.length > 1}
      <button class="go prev" onclick={() => go(-1)} aria-label="Previous"><Icon name="chevron-left" size={18} /></button>
      <button class="go next" onclick={() => go(1)} aria-label="Next"><Icon name="chevron-right" size={18} /></button>
    {/if}
  </div>
{/if}

<style>
  .picture {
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
    min-height: 48px;
    padding: 0 12px 0 16px;
    font-size: var(--text-sm);
  }
  .name {
    min-width: 0;
    max-width: 220px;
    font-weight: 500;
  }
  .size {
    flex: none;
    font-variant-numeric: tabular-nums;
  }
  .grow {
    flex: 1;
  }
  .tools {
    display: flex;
    align-items: center;
    gap: 2px;
    margin-left: auto;
  }
  .tool {
    display: grid;
    place-items: center;
    min-width: 30px;
    height: 30px;
    padding: 0;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .tool.word {
    padding: 0 8px;
    font-size: var(--text-sm);
  }
  .tool:hover:not(:disabled) {
    background: var(--hover);
    color: var(--text);
  }
  .tool[aria-pressed='true'] {
    background: var(--text);
    color: var(--bg);
  }
  .tool:disabled {
    color: var(--text-3);
    opacity: 0.55;
  }
  .sep {
    width: 1px;
    height: 16px;
    margin: 0 6px;
    background: var(--line-2);
  }
  .colors {
    display: flex;
  }
  .colors button {
    display: grid;
    place-items: center;
    width: 24px;
    height: 30px;
    padding: 0;
    border: 0;
    background: none;
  }
  .colors span {
    width: 14px;
    height: 14px;
    border-radius: 50%;
    box-shadow: inset 0 0 0 1px rgb(0 0 0 / 0.25);
  }
  .colors [aria-checked='true'] span {
    outline: 2px solid var(--text);
    outline-offset: 2px;
  }
  .stage {
    flex: 1;
    min-height: 0;
    display: grid;
    place-items: center;
    padding: 4px 64px 16px;
    overflow: hidden;
    container-type: size;
  }
  .stage.real {
    display: block;
    overflow: auto;
  }
  /* as large as fits, and never larger than it is */
  .paper {
    position: relative;
    width: min(100cqw, 100cqh * var(--ratio), var(--w));
    aspect-ratio: var(--ratio);
    cursor: zoom-in;
    touch-action: none;
  }
  .real .paper {
    width: var(--w);
    margin: 0 auto;
    cursor: zoom-out;
  }
  .paper.t-arrow,
  .paper.t-box,
  .paper.t-pen,
  .paper.t-hide,
  .paper.t-crop {
    cursor: crosshair;
  }
  .paper.t-text {
    cursor: text;
  }
  .paper.t-crop {
    overflow: hidden;
  }
  canvas {
    display: block;
    width: 100%;
    height: 100%;
    border-radius: 2px;
  }
  .crop {
    position: absolute;
    box-shadow: 0 0 0 9999px rgb(0 0 0 / 0.6);
    outline: 1.5px solid #fff;
    outline-offset: -1px;
    cursor: move;
  }
  .corner {
    position: absolute;
    width: 24px;
    height: 24px;
    border: 0 solid #fff;
  }
  .nw {
    left: 0;
    top: 0;
    border-width: 4px 0 0 4px;
    cursor: nwse-resize;
  }
  .ne {
    right: 0;
    top: 0;
    border-width: 4px 4px 0 0;
    cursor: nesw-resize;
  }
  .sw {
    left: 0;
    bottom: 0;
    border-width: 0 0 4px 4px;
    cursor: nesw-resize;
  }
  .se {
    right: 0;
    bottom: 0;
    border-width: 0 4px 4px 0;
    cursor: nwse-resize;
  }
  .words {
    position: absolute;
    min-width: 1ch;
    padding: 0;
    border: 0;
    outline: 1px dashed rgb(255 255 255 / 0.8);
    outline-offset: 3px;
    overflow: hidden;
    resize: none;
    white-space: pre;
    line-height: 1.25 !important;
    background: rgb(0 0 0 / 0.35);
  }
  footer {
    flex: none;
    width: min(768px, 100% - 32px);
    margin: 0 auto 16px;
  }
  footer textarea {
    display: block;
    width: 100%;
    max-height: 30vh;
    padding: 10px 12px;
    field-sizing: content;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    outline: none;
    resize: none;
    background: transparent;
    color: var(--text);
    font: inherit;
    line-height: 1.5;
  }
  footer textarea:focus {
    border-color: var(--line-3);
  }
  footer textarea::placeholder {
    color: var(--text-3);
  }
  footer p {
    max-height: 30vh;
    margin: 0;
    overflow: auto;
    text-align: center;
    white-space: pre-wrap;
    line-height: 1.5;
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
  @media (max-width: 860px) {
    .name,
    .size {
      display: none;
    }
    .tools {
      margin-left: 0;
    }
  }
</style>
