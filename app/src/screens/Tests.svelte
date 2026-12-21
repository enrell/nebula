<script lang="ts">
  import { flip } from 'svelte/animate';
  import { fade } from 'svelte/transition';
  import { app } from '../lib/app.svelte';
  import { ago, fieldText } from '../lib/format';
  import type { Entry } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import AgentBadge from '../components/AgentBadge.svelte';
  import Chart from '../components/Chart.svelte';

  const STATES = ['open', 'confirmed', 'rejected'] as const;
  const HIDE = new Set(['name', 'summary', 'points', 'series', 'unit', 'x_unit', 'where']);
  const hypotheses = $derived((app.ws?.catalog ?? []).filter((e) => e.kind === 'hypothesis').sort((a, b) => rank(a) - rank(b) || b.updated - a.updated));
  const measurements = $derived((app.ws?.catalog ?? []).filter((e) => e.kind === 'measurement').sort((a, b) => b.updated - a.updated));

  function state(e: Entry): string {
    return fieldText(e.fields.state ?? 'open').toLowerCase();
  }
  function rank(e: Entry) {
    const i = STATES.indexOf(state(e) as (typeof STATES)[number]);
    return i < 0 ? 0 : i;
  }
  function setState(e: Entry, s: string) {
    void app.run('catalog.put', { kind: 'hypothesis', key: e.key, fields: { state: s } });
  }

  type Pt = [number, number];
  function toPoints(v: unknown): Pt[] {
    if (!Array.isArray(v)) return [];
    return v
      .map((p, i): Pt | null => (Array.isArray(p) && p.length >= 2 ? [Number(p[0]), Number(p[1])] : typeof p === 'number' ? [i, p] : null))
      .filter((p): p is Pt => !!p && isFinite(p[0]) && isFinite(p[1]));
  }
  function seriesOf(e: Entry) {
    const out: { name: string; points: Pt[] }[] = [];
    const s = e.fields.series;
    if (s && typeof s === 'object' && !Array.isArray(s)) {
      for (const [name, pts] of Object.entries(s as Record<string, unknown>)) {
        const p = toPoints(pts);
        if (p.length) out.push({ name, points: p });
      }
    }
    const p = toPoints(e.fields.points);
    if (p.length) out.push({ name: fieldText(e.fields.name ?? e.key), points: p });
    return out;
  }
  const by = (e: Entry) => app.agentByLetter(e.by);
</script>

<div class="screen scroll">
  <header class="top">
    <h1>Tests</h1>
    <p class="muted">What is under test, and what the measurements say. Agents record both in the catalog; change a hypothesis' state here when you decide.</p>
  </header>

  <div class="cols">
    <section class="hyp">
      <h2><Icon name="beaker" size={14} /> Hypotheses <span class="faint">{hypotheses.length}</span></h2>
      {#if !hypotheses.length}
        <p class="empty faint" in:fade>No hypotheses yet. Agents add them as <span class="mono">hypothesis</span> entries: a statement and its state.</p>
      {/if}
      <ul>
        {#each hypotheses as h (h.key)}
          {@const s = state(h)}
          <li class="h s-{s}" animate:flip={{ duration: 220 }}>
            <div class="htext">
              <span class="selectable">{fieldText(h.fields.text ?? h.key)}</span>
              {#if h.fields.evidence}<span class="ev faint selectable">{fieldText(h.fields.evidence)}</span>{/if}
              <span class="meta faint">
                {#if by(h)}<AgentBadge letter={h.by} color={by(h)!.color} size={18} />{:else}{h.by === 'examiner' ? 'you' : h.by}{/if}
                {ago(h.updated)}
              </span>
            </div>
            <div class="seg" role="radiogroup" aria-label="State of: {fieldText(h.fields.text ?? h.key)}">
              {#each STATES as st (st)}
                <button role="radio" aria-checked={s === st} class:on={s === st} class="st-{st}" onclick={() => setState(h, st)}>{st}</button>
              {/each}
            </div>
          </li>
        {/each}
      </ul>
    </section>

    <section class="meas">
      <h2><Icon name="chart" size={14} /> Measurements <span class="faint">{measurements.length}</span></h2>
      {#if !measurements.length}
        <p class="empty faint" in:fade>No measurements yet. A load test or a metric goes in the catalog as a <span class="mono">measurement</span>: a summary and its points or series, which draw here.</p>
      {/if}
      {#each measurements as m (m.key)}
        {@const ser = seriesOf(m)}
        <article class="card" animate:flip={{ duration: 220 }}>
          <header>
            <strong>{fieldText(m.fields.name ?? m.key)}</strong>
            {#if m.fields.where}<span class="where">{fieldText(m.fields.where)}</span>{/if}
            <span class="faint meta">
              {#if by(m)}<AgentBadge letter={m.by} color={by(m)!.color} size={18} />{/if}
              {ago(m.updated)}
            </span>
          </header>
          {#if m.fields.summary}<p class="sum selectable">{fieldText(m.fields.summary)}</p>{/if}
          {#if ser.length}<Chart series={ser} unit={fieldText(m.fields.unit ?? '')} xUnit={fieldText(m.fields.x_unit ?? '')} />{/if}
          {#if Object.keys(m.fields).some((k) => !HIDE.has(k))}
            <dl class="selectable">
              {#each Object.entries(m.fields).filter(([k]) => !HIDE.has(k)) as [k, v] (k)}
                <dt>{k}</dt><dd class="mono">{fieldText(v)}</dd>
              {/each}
            </dl>
          {/if}
        </article>
      {/each}
    </section>
  </div>
</div>

<style>
  .screen {
    height: 100%;
    padding-bottom: 32px;
  }
  .top {
    padding: 20px 28px 14px;
  }
  h1 {
    margin: 0;
    font-size: var(--text-xl);
    font-weight: 600;
    letter-spacing: -0.015em;
  }
  .top p {
    margin: 4px 0 0;
  }
  .cols {
    display: grid;
    grid-template-columns: minmax(360px, 1fr) minmax(420px, 1.4fr);
    gap: 18px;
    padding: 0 28px;
    align-items: start;
  }
  h2 {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 0 0 10px;
    font-size: var(--text-sm);
    font-weight: 600;
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .h {
    display: flex;
    gap: 12px;
    align-items: flex-start;
    padding: 11px 12px 11px 14px;
    border-radius: var(--radius-lg);
    background: var(--raised);
    box-shadow: var(--shadow-card);
  }
  .h.s-rejected .htext > span:first-child {
    color: var(--text-3);
    text-decoration: line-through;
    text-decoration-color: var(--line-3);
  }
  .htext {
    flex: 1;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: 4px;
    line-height: 1.45;
  }
  .ev {
    font-size: var(--text-sm);
  }
  .meta {
    display: flex;
    align-items: center;
    gap: 6px;
    font-size: var(--text-xs);
  }
  .seg {
    display: flex;
    flex: none;
    padding: 2px;
    border-radius: var(--radius);
    background: var(--bg-1);
  }
  .seg button {
    height: 22px;
    padding: 0 8px;
    border: 0;
    border-radius: 5px;
    background: transparent;
    color: var(--text-3);
    font-size: 11.5px;
  }
  .seg button:hover {
    color: var(--text);
  }
  .seg button.on.st-open {
    background: var(--needs-bg);
    color: var(--needs);
  }
  .seg button.on.st-confirmed {
    background: var(--ok-bg);
    color: var(--ok);
  }
  .seg button.on.st-rejected {
    background: var(--bg-4);
    color: var(--text-2);
  }
  .meas {
    display: flex;
    flex-direction: column;
    gap: 10px;
  }
  .where {
    font-size: 10.5px;
    font-weight: 600;
    padding: 0 6px;
    border-radius: 5px;
    line-height: 17px;
    color: var(--text-2);
    background: var(--bg-4);
  }
  .card {
    padding: 12px 14px 14px;
    border-radius: var(--radius-lg);
    background: var(--raised);
    display: flex;
    flex-direction: column;
    gap: 10px;
  }
  .card header {
    display: flex;
    align-items: center;
    gap: 8px;
  }
  .card .meta {
    margin-left: auto;
  }
  .sum {
    margin: -4px 0 0;
    color: var(--text-2);
    line-height: 1.5;
  }
  dl {
    display: grid;
    grid-template-columns: max-content 1fr;
    gap: 3px 12px;
    margin: 0;
    font-size: 12px;
  }
  dt {
    color: var(--text-3);
  }
  dd {
    margin: 0;
  }
  .empty {
    margin: 0 0 8px;
    line-height: 1.55;
    font-size: var(--text-sm);
  }
  @media (max-width: 1100px) {
    .cols {
      grid-template-columns: 1fr;
    }
  }
</style>
