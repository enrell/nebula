<script lang="ts">
  // The edge between two parts of the window: dragged, or moved with the arrows, it gives one of them more room. Drawn
  // well under its least width, that part closes; a double click puts its own width back.
  import { app, SIDES, type Side } from '../../lib/app.svelte';

  let { side, label }: { side: Side; label: string } = $props();
  let el: HTMLElement | undefined = $state();
  const limits = $derived(SIDES[side]);
  const width = $derived(app.sides[side] ?? 0);

  /** the part's width in its own pixels: a window zoomed by its page counts in others */
  function measure() {
    const part = el!.parentElement!;
    const box = part.getBoundingClientRect();
    return { box, scale: box.width / part.offsetWidth || 1 };
  }
  function drag(e: PointerEvent) {
    if (e.button) return;
    e.preventDefault();
    const { box, scale } = measure();
    const fixed = side === 'nav' ? box.left : box.right;
    const off = e.clientX - (side === 'nav' ? box.right : box.left);
    app.resizing = true;
    el!.setPointerCapture(e.pointerId);
    let at = 0;
    const move = (m: PointerEvent) => {
      const x = m.clientX - off;
      at = (side === 'nav' ? x - fixed : fixed - x) / scale;
      app.widen(side, at);
    };
    const end = () => {
      app.resizing = false;
      el?.removeEventListener('pointermove', move);
      if (at && at < limits.min * 0.6) side === 'nav' ? (app.navOpen = false) : (app.panelOpen = false);
      app.keepSides();
    };
    el!.addEventListener('pointermove', move);
    el!.addEventListener('lostpointercapture', end, { once: true });
  }
  function keys(e: KeyboardEvent) {
    const step = { ArrowLeft: -16, ArrowRight: 16 }[e.key];
    if (!step || e.ctrlKey || e.metaKey || e.altKey) return;
    e.preventDefault();
    app.widen(side, el!.parentElement!.offsetWidth + (side === 'nav' ? step : -step));
    app.keepSides();
  }
</script>

<!-- a separator one can move is a control: role and value as the pattern for it says -->
<!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
<div
  bind:this={el}
  class="edge of-{side}"
  role="separator"
  aria-orientation="vertical"
  aria-label={label}
  aria-valuenow={width || el?.parentElement?.offsetWidth}
  aria-valuemin={limits.min}
  aria-valuemax={limits.max}
  tabindex="0"
  title="Drag to resize; double-click for its own width"
  onpointerdown={drag}
  onkeydown={keys}
  ondblclick={() => (app.widen(side, null), app.keepSides())}
></div>

<style>
  .edge {
    position: absolute;
    top: 0;
    bottom: 0;
    z-index: 6;
    width: 9px;
    cursor: col-resize;
    touch-action: none;
    outline: none;
  }
  .of-nav {
    right: -5px;
  }
  .of-panel {
    left: -5px;
  }
  .edge::after {
    content: '';
    position: absolute;
    top: 0;
    bottom: 0;
    left: 3px;
    width: 2px;
    background: var(--accent);
    opacity: 0;
    transition: opacity var(--dur-2) var(--ease);
  }
  /* not at a pointer passing by */
  .edge:hover::after {
    opacity: 0.7;
    transition-delay: 120ms;
  }
  .edge:active::after,
  .edge:focus-visible::after {
    opacity: 1;
    transition-delay: 0ms;
  }
</style>
