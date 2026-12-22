<script lang="ts" module>
  // The newest characters fade in: each by its own age, through the CSS Custom Highlight API, which colors ranges
  // without touching the elements. Where there is none, they just appear.
  const STEPS = 6;
  const FADE = 260;
  const can = typeof CSS !== 'undefined' && 'highlights' in CSS && typeof Highlight !== 'undefined';
  const marks = can ? Array.from({ length: STEPS }, () => new Highlight()) : [];
  marks.forEach((h, i) => CSS.highlights.set(`fresh-${i}`, h));
</script>

<script lang="ts">
  // An agent's words while it writes them: an even flow of Markdown instead of bursts of characters
  import { untrack } from 'svelte';
  import { still as calm } from '../lib/motion';
  import { copies, markdown } from '../lib/markdown';
  import { Blocks, mend, Pace } from '../lib/stream';
  let { text, streaming, plain = false, onend }: { text: string; streaming: boolean; plain?: boolean; onend?: () => void } = $props();

  // a conversation opened halfway shows what there is, and goes on from there
  const still = calm();
  const start = untrack(() => (still || text.length > 240 ? text.length : 0));
  const pace = new Pace(start);
  let count = $state(start);
  const shown = $derived(still ? text : text.slice(0, count));
  const blocks = new Blocks();
  const html = $derived.by(() => {
    if (plain) return null;
    blocks.read(shown);
    return { closed: blocks.closed.map((b) => markdown(b)), open: shown.length < text.length || streaming ? markdown(mend(blocks.open), false) : markdown(blocks.open) };
  });

  let el: HTMLDivElement | undefined = $state();
  /** when each of the newest characters came: [how many there were, when] */
  let born: [number, number][] = [];
  let mine: Range[][] = marks.map(() => []);
  function wipe() {
    mine.forEach((list, i) => list.forEach((r) => marks[i].delete(r)));
    mine = marks.map(() => []);
  }
  function paint(now: number) {
    if (!can || !el) return;
    wipe();
    while (born.length > 1 && now - born[1][1] > FADE) born.shift();
    if (!born.length) return;
    // from the end back, over the text nodes; an age for each stretch
    const walk = document.createTreeWalker(el, NodeFilter.SHOW_TEXT);
    let node = walk.lastChild() as Text | null;
    // lastChild goes one level: down to the last text
    while (node && walk.lastChild()) node = walk.currentNode as Text;
    let end = node?.length ?? 0;
    for (let i = born.length - 1; i > 0 && node; i--) {
      const age = now - born[i][1];
      if (age > FADE) break;
      let n = born[i][0] - born[i - 1][0];
      const step = Math.min(STEPS - 1, Math.floor((age / FADE) * STEPS));
      while (n > 0 && node) {
        if (end === 0) {
          node = walk.previousNode() as Text | null;
          end = node?.length ?? 0;
          continue;
        }
        const from = Math.max(0, end - n);
        const r = new Range();
        r.setStart(node, from);
        r.setEnd(node, end);
        marks[step].add(r);
        mine[step].push(r);
        n -= end - from;
        end = from;
      }
    }
  }

  let last = 0;
  let over = false;
  let turn = 0;
  $effect(() => {
    if (still) {
      if (!streaming) untrack(() => onend?.());
      return;
    }
    let frame = requestAnimationFrame(function tick(now) {
      // a long block is read whole each time: less often
      if (blocks.open.length > 4000 && ++turn % 4) return void (frame = requestAnimationFrame(tick));
      const before = count;
      count = pace.step(last ? now - last : 16, text.length, !streaming);
      last = now;
      if (count !== before) {
        if (!born.length) born.push([before, now]);
        born.push([count, now]);
      }
      frame = requestAnimationFrame(tick);
      // after the new characters are in the page
      queueMicrotask(() => {
        paint(now);
        if (!streaming && count >= text.length && !over && (!can || now - (born.at(-1)?.[1] ?? 0) > FADE)) {
          over = true;
          onend?.();
        }
      });
    });
    return () => {
      cancelAnimationFrame(frame);
      wipe();
    };
  });
</script>

<div class={plain ? 'plain' : 'md'} bind:this={el} use:copies aria-busy={streaming}>{#if html}{#each html.closed as b, i (i)}{@html b}{/each}{@html html.open}{:else}{shown}{/if}</div>

<style>
  .plain {
    white-space: pre-wrap;
    overflow-wrap: anywhere;
  }
</style>
