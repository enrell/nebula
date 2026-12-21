<script lang="ts">
  // A line chart of one or more series ([x, y] points), with a crosshair that reads the values under the pointer
  let { series, unit = '', xUnit = '', height = 160 }: { series: { name: string; points: [number, number][] }[]; unit?: string; xUnit?: string; height?: number } = $props();
  // series told apart by ink and dash, never by an agent's color
  const INK = ['var(--chart-0)', 'var(--chart-1)', 'var(--chart-2)'];
  const DASH = ['', '5 4', '1.5 3.5'];
  const ink = (i: number) => INK[i % INK.length];
  const dash = (i: number) => DASH[Math.floor(i / INK.length) % DASH.length] || (i >= INK.length ? '5 4' : '');

  // drawn at the size it is shown, so the text keeps its size whatever the card's width
  let box = $state(600);
  const W = $derived(Math.max(240, box));
  const P = { l: 52, r: 14, t: 10, b: 22 };
  let hover = $state<number | null>(null);
  let svg: SVGSVGElement | undefined = $state();

  const all = $derived(series.flatMap((s) => s.points));
  const xs = $derived(all.map((p) => p[0]));
  const ys = $derived(all.map((p) => p[1]));
  const x0 = $derived(Math.min(...xs));
  const x1 = $derived(Math.max(...xs));
  const yMin = $derived(Math.min(0, ...ys));
  // the smallest "nice" number (1, 2, 2.5, 5 times a power of ten) above the highest value
  const yMax = $derived.by(() => {
    const m = Math.max(...ys);
    if (m <= 0) return 1;
    if (unit === '%' && m <= 100) return 100;
    const mag = 10 ** Math.floor(Math.log10(m));
    for (const step of [1, 1.2, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10]) if (step * mag >= m * 1.04) return step * mag;
    return 10 * mag;
  });
  const sx = (x: number) => P.l + ((x - x0) / Math.max(1e-9, x1 - x0)) * (W - P.l - P.r);
  const sy = (y: number) => P.t + (1 - (y - yMin) / Math.max(1e-9, yMax - yMin)) * (height - P.t - P.b);
  const ticks = $derived([0, 0.5, 1].map((f) => yMin + f * (yMax - yMin)));
  // x ticks on a round step: about five across
  const xTicks = $derived.by(() => {
    const span = x1 - x0;
    if (span <= 0) return [x0];
    const raw = span / 5;
    const mag = 10 ** Math.floor(Math.log10(raw));
    const step = [1, 2, 2.5, 5, 10].map((k) => k * mag).find((k) => k >= raw) ?? raw;
    const out: number[] = [];
    for (let v = Math.ceil(x0 / step) * step; v <= x1 + 1e-9; v += step) out.push(+v.toFixed(6));
    return out;
  });
  const fmt = (v: number) => (Math.abs(v) >= 1000 ? `${(v / 1000).toFixed(1)}k` : Number.isInteger(v) ? `${v}` : v.toFixed(1));
  const path = (pts: [number, number][]) => pts.map((p, i) => `${i ? 'L' : 'M'}${sx(p[0]).toFixed(1)},${sy(p[1]).toFixed(1)}`).join('');

  function move(e: PointerEvent) {
    if (!svg) return;
    const r = svg.getBoundingClientRect();
    const x = e.clientX - r.left;
    const v = x0 + ((x - P.l) / (W - P.l - P.r)) * (x1 - x0);
    hover = Math.min(x1, Math.max(x0, v));
  }
  function nearest(pts: [number, number][], x: number) {
    return pts.reduce((best, p) => (Math.abs(p[0] - x) < Math.abs(best[0] - x) ? p : best), pts[0]);
  }
</script>

{#if all.length >= 2}
  <div class="chart" bind:clientWidth={box}>
    <svg class="plot" bind:this={svg} width={W} height={height} viewBox="0 0 {W} {height}" role="img" aria-label="{series.map((s) => s.name).join(', ')} over time" onpointermove={move} onpointerleave={() => (hover = null)}>
      {#each ticks as t (t)}
        <line x1={P.l} x2={W - P.r} y1={sy(t)} y2={sy(t)} class="grid" />
        <text x={P.l - 8} y={sy(t) + 3.5} class="tick" text-anchor="end">{fmt(t)}{unit && t === ticks[2] ? ` ${unit}` : ''}</text>
      {/each}
      {#each xTicks as t, i (t)}
        <text x={sx(t)} y={height - 5} class="tick" text-anchor={i === 0 && sx(t) - P.l < 8 ? 'start' : 'middle'}>{fmt(t)}{xUnit && i === xTicks.length - 1 ? ` ${xUnit}` : ''}</text>
      {/each}
      {#each series as s, i (s.name)}
        <path d={path(s.points)} class="line" style="stroke: {ink(i)}; stroke-dasharray: {dash(i)}; stroke-width: {i === 0 ? 2 : 1.5}" vector-effect="non-scaling-stroke" />
      {/each}
      {#if hover !== null}
        <line x1={sx(hover)} x2={sx(hover)} y1={P.t} y2={height - P.b} class="cross" />
        {#each series as s, i (s.name)}
          {@const p = nearest(s.points, hover)}
          <circle cx={sx(p[0])} cy={sy(p[1])} r="3.5" style="fill: {ink(i)}" />
        {/each}
      {/if}
    </svg>
    <div class="legend">
      {#each series as s, i (s.name)}
        {@const p = hover !== null ? nearest(s.points, hover) : s.points[s.points.length - 1]}
        <span class="item"><svg class="key" width="16" height="4" aria-hidden="true"><line x1="0" y1="2" x2="16" y2="2" style="stroke: {ink(i)}; stroke-dasharray: {dash(i)}" stroke-width="2" /></svg>{s.name} <strong class="mono">{fmt(p[1])}{unit ? ` ${unit}` : ''}</strong>{#if hover !== null}<span class="faint mono"> at {fmt(p[0])}{xUnit ? ` ${xUnit}` : ''}</span>{/if}</span>
      {/each}
    </div>
  </div>
{:else}
  <p class="faint none">Not enough points to draw.</p>
{/if}

<style>
  .chart {
    display: flex;
    flex-direction: column;
    gap: 8px;
  }
  .plot {
    display: block;
    overflow: visible;
    touch-action: none;
  }
  .grid {
    stroke: var(--chart-grid);
    stroke-width: 1;
    vector-effect: non-scaling-stroke;
  }
  .tick {
    fill: var(--text-3);
    font-family: var(--font-ui);
    font-size: 11px;
    font-variant-numeric: tabular-nums;
  }
  .line {
    fill: none;
    stroke-width: 1.75;
    stroke-linejoin: round;
    stroke-linecap: round;
  }
  .cross {
    stroke: var(--line-3);
    stroke-dasharray: 3 3;
    vector-effect: non-scaling-stroke;
  }
  .legend {
    display: flex;
    flex-wrap: wrap;
    gap: 4px 16px;
    font-size: var(--text-sm);
    color: var(--text-2);
  }
  .item {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    white-space: nowrap;
  }
  .key {
    flex: none;
    width: 16px;
    height: 4px;
  }
  strong {
    color: var(--text);
    font-weight: 600;
    font-size: 11.5px;
  }
  .none {
    margin: 0;
    font-size: var(--text-sm);
  }
</style>
