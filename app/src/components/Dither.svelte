<script lang="ts">
  // The home screen's background: slow clouds of fine dots, one pixel each on a 3 px grid, lit where noise passes an
  // ordered dither. Still when the system asks for less motion, and paused when the window is hidden.
  import { onMount } from 'svelte';

  // still: drawn once, without moving (less motion, asked by the system or by Appearance)
  let { still = false }: { still?: boolean } = $props();
  let canvas: HTMLCanvasElement | undefined = $state();

  // 4x4 Bayer matrix, as thresholds in 0..1
  const BAYER = [0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5].map((v) => (v + 0.5) / 16);

  // smooth value noise from a hashed lattice
  function hash(x: number, y: number) {
    let h = (x * 374761393 + y * 668265263) | 0;
    h = (h ^ (h >>> 13)) * 1274126177;
    return ((h ^ (h >>> 16)) >>> 0) / 4294967295;
  }
  function noise(x: number, y: number) {
    const xi = Math.floor(x), yi = Math.floor(y);
    const xf = x - xi, yf = y - yi;
    const u = xf * xf * (3 - 2 * xf), v = yf * yf * (3 - 2 * yf);
    const a = hash(xi, yi), b = hash(xi + 1, yi), c = hash(xi, yi + 1), d = hash(xi + 1, yi + 1);
    return a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v;
  }
  function field(x: number, y: number, t: number) {
    return noise(x * 0.018 + t * 0.6, y * 0.018) * 0.6 + noise(x * 0.045 - t * 0.4, y * 0.045 + t * 0.3) * 0.3 + noise(x * 0.11, y * 0.11 - t) * 0.1;
  }

  onMount(() => {
    const c = canvas!;
    const ctx = c.getContext('2d')!;
    // svelte-ignore state_referenced_locally
    const stopped = still || matchMedia('(prefers-reduced-motion: reduce)').matches;
    let raf = 0;
    let last = 0;
    let img: ImageData | null = null;
    const STEP = 3;
    function size() {
      const r = c.getBoundingClientRect();
      c.width = Math.max(1, Math.ceil(r.width));
      c.height = Math.max(1, Math.ceil(r.height));
      img = ctx.createImageData(c.width, c.height);
    }
    function draw(ms: number) {
      if (!img) return;
      const t = ms / 24000;
      const { width: w, height: h } = c;
      const data = img.data;
      data.fill(0);
      const ink = getComputedStyle(c).color.match(/\d+/g)?.map(Number) ?? [70, 70, 70];
      const cw = Math.ceil(w / STEP), ch = Math.ceil(h / STEP);
      for (let cy = 0; cy < ch; cy++) {
        for (let cx = 0; cx < cw; cx++) {
          // clouds, thinner toward the middle where the text is
          const dx = (cx - cw / 2) / cw, dy = (cy - ch / 2) / ch;
          const hole = Math.min(1, Math.sqrt(dx * dx * 2.2 + dy * dy * 3) * 1.6);
          const v = Math.max(0, field(cx, cy, t) - 0.45) * 1.6 * hole;
          if (v <= BAYER[(cy & 3) * 4 + (cx & 3)]) continue;
          const i = (cy * STEP * w + cx * STEP) * 4;
          data[i] = ink[0];
          data[i + 1] = ink[1];
          data[i + 2] = ink[2];
          data[i + 3] = 255;
        }
      }
      ctx.putImageData(img, 0, 0);
    }
    function frame(ms: number) {
      raf = requestAnimationFrame(frame);
      if (document.hidden || ms - last < 66) return;
      last = ms;
      draw(ms);
    }
    size();
    draw(0);
    const ro = new ResizeObserver(() => (size(), draw(performance.now())));
    ro.observe(c);
    if (!stopped) raf = requestAnimationFrame(frame);
    // still ones are drawn again when the colors change
    const theme = new MutationObserver(() => draw(last));
    theme.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme', 'style'] });
    return () => (cancelAnimationFrame(raf), ro.disconnect(), theme.disconnect());
  });
</script>

<canvas bind:this={canvas} class="dither" aria-hidden="true"></canvas>

<style>
  .dither {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    color: var(--line-3);
    /* they thin out behind what is read */
    mask-image: radial-gradient(ellipse 460px 340px at 50% 47%, rgb(0 0 0 / 0.12) 55%, #000 100%);
    pointer-events: none;
  }
</style>
