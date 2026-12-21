<script lang="ts">
  import { fade, fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { fieldLabel, fieldText, routeKey } from '../lib/format';
  import type { Entry } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import AgentBadge from '../components/AgentBadge.svelte';
  import FieldValue from '../components/FieldValue.svelte';
  import Button from '../components/Button.svelte';

  const f = (e: Entry, ...names: string[]) => {
    for (const n of names) if (e.fields[n] !== undefined && e.fields[n] !== null) return e.fields[n];
    return undefined;
  };
  const num = (v: unknown) => (typeof v === 'number' ? v : typeof v === 'string' && v.trim() && !isNaN(Number(v)) ? Number(v) : undefined);

  const routes = $derived(
    (app.ws?.catalog ?? [])
      .filter((e) => e.kind === 'route')
      .sort((a, b) => (num(f(a, 'order')) ?? 1e9) - (num(f(b, 'order')) ?? 1e9) || a.created - b.created),
  );
  // each route's place in the flow, by its path; a captured request off the flow, or a step never captured, stands out
  const flowStep = $derived(new Map(routes.map((r, i) => [routeKey(fieldText(f(r, 'path') ?? r.key)), i + 1])));
  const captured = $derived(new Set((app.ws?.catalog ?? []).filter((e) => e.kind === 'request').map((e) => routeKey(fieldText(f(e, 'path', 'url') ?? e.key)))));
  const stepOf = (e: Entry) => flowStep.get(routeKey(fieldText(f(e, 'path', 'url') ?? e.key)));
  let q = $state('');
  let only = $state<'all' | 'unanalyzed' | 'errors'>('all');
  const requests = $derived(
    (app.ws?.catalog ?? [])
      .filter((e) => e.kind === 'request')
      .filter((e) => {
        const status = num(f(e, 'status')) ?? 0;
        if (only === 'unanalyzed' && analyzed(e)) return false;
        if (only === 'errors' && status < 400) return false;
        return !q || `${e.key} ${JSON.stringify(e.fields)}`.toLowerCase().includes(q.toLowerCase());
      })
      .sort((a, b) => a.created - b.created),
  );
  let selected = $state<string | null>(null);
  let tab = $state<'overview' | 'headers' | 'body' | 'compare'>('overview');
  const headersOf = (e: Entry | null) => (e && e.fields.headers && typeof e.fields.headers === 'object' ? (e.fields.headers as Record<string, unknown>) : null);
  // the same route seen from another source (the app and the scraper side by side)
  const twin = $derived.by(() => {
    if (!sel) return null;
    const path = routeKey(fieldText(f(sel, 'path', 'url') ?? ''));
    const src = fieldText(f(sel, 'source') ?? '');
    return (app.ws?.catalog ?? []).find((e) => e.kind === 'request' && e.key !== sel.key && routeKey(fieldText(f(e, 'path', 'url') ?? '')) === path && fieldText(f(e, 'source') ?? '') !== src) ?? null;
  });
  const compare = $derived.by(() => {
    if (!sel || !twin) return [];
    const a = headersOf(sel) ?? {}, b = headersOf(twin) ?? {};
    const names = [...new Set([...Object.keys(a), ...Object.keys(b)])].sort();
    return names.map((n) => ({ n, a: a[n] === undefined ? null : fieldText(a[n]), b: b[n] === undefined ? null : fieldText(b[n]) }));
  });
  $effect(() => {
    void selected;
    if ((tab === 'compare' && !twin) || (tab === 'headers' && !headersOf(sel)) || (tab === 'body' && !(sel && f(sel, 'body')))) tab = 'overview';
  });
  // the header above already says these
  const OVERVIEW_SKIP = new Set(['headers', 'body', 'method', 'path', 'url', 'status', 'latency_ms', 'latency', 'source', 'time']);
  const clock = (e: Entry) => (f(e, 'time') ? fieldText(f(e, 'time')) : new Date(e.created).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: false }));
  const sel = $derived(requests.find((r) => r.key === selected) ?? null);
  const pending = $derived((app.ws?.catalog ?? []).filter((e) => e.kind === 'request' && !analyzed(e)).length);

  function analyzed(e: Entry) {
    const a = f(e, 'analyzed', 'analyzed_by');
    return a === true || (typeof a === 'string' && a.length > 0 && a !== 'false');
  }
  function analyzer(e: Entry): string | null {
    const by = f(e, 'analyzed_by');
    if (typeof by === 'string' && by) return by;
    return analyzed(e) ? e.by : null;
  }
  function statusTone(s: number | undefined) {
    if (s === undefined) return '';
    return s >= 500 ? 'bad' : s >= 400 ? 'warn' : s >= 300 ? 'info' : 'ok';
  }
  function line(e: Entry) {
    const m = fieldText(f(e, 'method') ?? '');
    const p = fieldText(f(e, 'path', 'url') ?? e.key);
    return `${m} ${p}`.trim();
  }
  function ask(session: string, e: Entry) {
    const s = num(f(e, 'status'));
    const lat = num(f(e, 'latency_ms', 'latency'));
    const text = `Look at this request, it has not been analyzed yet: ${line(e)}${s ? ` (status ${s}` : ''}${lat !== undefined ? `${s ? ', ' : ' ('}${lat} ms` : ''}${s || lat !== undefined ? ')' : ''}, source ${fieldText(f(e, 'source') ?? 'unknown')}. Catalog key: request/${e.key}. Say what it does and what it needs, and update its catalog entry (analyzed: true).`;
    void app.ask(session, text);
  }
  async function markAnalyzed(e: Entry) {
    await app.run('catalog.put', { kind: 'request', key: e.key, fields: { analyzed: true, analyzed_by: 'examiner' } });
  }
  function rowKey(ev: KeyboardEvent) {
    if (!requests.length || (ev.key !== 'ArrowDown' && ev.key !== 'ArrowUp' && ev.key !== 'j' && ev.key !== 'k')) return;
    ev.preventDefault();
    const i = requests.findIndex((r) => r.key === selected);
    const next = ev.key === 'ArrowDown' || ev.key === 'j' ? Math.min(i + 1, requests.length - 1) : Math.max(i - 1, 0);
    selected = requests[next].key;
    queueMicrotask(() => (document.querySelector(`[data-req="${CSS.escape(selected!)}"]`) as HTMLElement | null)?.focus());
  }
</script>

<div class="screen">
  <header class="top">
    <div>
      <h1>Requests</h1>
      <p class="muted">The app's flow in order, and the requests the agents keep. Anything no agent analyzed stands out, so you can send it to one.</p>
    </div>
  </header>

  {#if routes.length}
    <div class="flow scroll" aria-label="The app's flow, in order">
      {#each routes as r, i (r.key)}
        {@const s = num(f(r, 'status'))}
        {#if i > 0}<span class="arrow" aria-hidden="true"><Icon name="chevron-right" size={14} /></span>{/if}
        {@const missing = !captured.has(routeKey(fieldText(f(r, 'path') ?? r.key)))}
        <div class="step t-{statusTone(s)}" class:missing title={missing ? 'No request of this step was captured yet' : fieldText(f(r, 'requires') ?? '')} in:fly={{ y: 4, duration: 200, delay: i * 25, easing: cubicOut }}>
          <span class="n mono">{i + 1}</span>
          <span class="m mono">{fieldText(f(r, 'method') ?? '')}</span>
          <span class="p mono ellipsis">{fieldText(f(r, 'path') ?? r.key)}</span>
          {#if s !== undefined}<span class="s mono">{s}</span>{/if}
          {#if missing}<span class="req ellipsis miss">not captured yet</span>{:else if f(r, 'requires')}<span class="req ellipsis">needs {fieldText(f(r, 'requires'))}</span>{/if}
        </div>
      {/each}
    </div>
  {/if}

  <div class="bar">
    <div class="seg">
      <button class:on={only === 'all'} onclick={() => (only = 'all')}>All</button>
      <button class:on={only === 'unanalyzed'} onclick={() => (only = 'unanalyzed')}>Not analyzed {#if pending}<span class="pend">{pending}</span>{/if}</button>
      <button class:on={only === 'errors'} onclick={() => (only = 'errors')}>Errors</button>
    </div>
    <label class="search">
      <Icon name="search" size={14} />
      <span class="visually-hidden">Filter requests</span>
      <input bind:value={q} placeholder="Filter: path, status, header" />
    </label>
  </div>

  <div class="split">
    <div class="table scroll" role="grid" aria-label="Requests" tabindex="-1" onkeydown={rowKey}>
      <div class="tr th mono" role="row">
        <span>#</span><span>method</span><span>path</span><span>status</span><span>latency</span><span>source</span><span>flow</span><span>analyzed by</span><span>time</span>
      </div>
      {#each requests as r (r.key)}
        {@const s = num(f(r, 'status'))}
        {@const by = analyzer(r)}
        {@const step = stepOf(r)}
        <button class="tr mono" role="row" class:on={selected === r.key} data-req={r.key} onclick={() => (selected = r.key)}>
          <span class="faint">{r.key}</span>
          <span>{fieldText(f(r, 'method') ?? '')}</span>
          <span class="ellipsis path">{fieldText(f(r, 'path', 'url') ?? r.key)}</span>
          <span class="st t-{statusTone(s)}">{s ?? '—'}</span>
          <span class="faint">{num(f(r, 'latency_ms', 'latency')) !== undefined ? `${num(f(r, 'latency_ms', 'latency'))} ms` : '—'}</span>
          <span class="ellipsis">{fieldText(f(r, 'source') ?? '—')}</span>
          <span class="ui">{#if step}<span class="faint">step {step}</span>{:else if routes.length}<span class="off" title="This route is not in the app's flow: the agents have not placed it">not in flow</span>{:else}<span class="faint">—</span>{/if}</span>
          <span class="by">
            {#if by && app.agentByLetter(by)}<AgentBadge letter={by} color={app.agentByLetter(by)!.color} size={18} /> <span class="ui">agent {by}</span>
            {:else if by}<span class="ui">{by === 'examiner' ? 'you' : by}</span>
            {:else}<span class="ui nobody">nobody yet</span>{/if}
          </span>
          <span class="faint">{clock(r)}</span>
        </button>
      {:else}
        <div class="empty faint">{q || only !== 'all' ? 'No request matches.' : 'No requests yet. Agents record them in the catalog (kind request) with method, path, status, latency and source.'}</div>
      {/each}
    </div>

    {#if sel}
      <aside class="detail" transition:fly={{ x: 12, duration: 200, easing: cubicOut }}>
        <header>
          <div class="dline">
            <span class="mono line selectable"><span class="faint">{fieldText(f(sel, 'method') ?? '')}</span> {fieldText(f(sel, 'path', 'url') ?? sel.key)}</span>
            <span class="dmeta">
              <span class="st t-{statusTone(num(f(sel, 'status')))} mono">{num(f(sel, 'status')) ?? '—'}</span>
              {#if num(f(sel, 'latency_ms', 'latency')) !== undefined}<span class="faint mono">{num(f(sel, 'latency_ms', 'latency'))} ms</span>{/if}
              <span class="faint">{fieldText(f(sel, 'source') ?? '')}</span>
              <span class="faint">{clock(sel)}</span>
              {#if stepOf(sel)}<span class="faint">step {stepOf(sel)} of the flow</span>{/if}
            </span>
          </div>
          <button class="x" aria-label="Close" onclick={() => (selected = null)}><Icon name="x" size={14} /></button>
        </header>
        <div class="tabs" role="tablist">
          <button role="tab" aria-selected={tab === 'overview'} class:on={tab === 'overview'} onclick={() => (tab = 'overview')}>Overview</button>
          {#if headersOf(sel)}<button role="tab" aria-selected={tab === 'headers'} class:on={tab === 'headers'} onclick={() => (tab = 'headers')}>Headers</button>{/if}
          {#if f(sel, 'body')}<button role="tab" aria-selected={tab === 'body'} class:on={tab === 'body'} onclick={() => (tab = 'body')}>Body</button>{/if}
          {#if twin}<button role="tab" aria-selected={tab === 'compare'} class:on={tab === 'compare'} onclick={() => (tab = 'compare')} title="With #{twin.key} ({fieldText(f(twin, 'source') ?? '')})">Compare<span class="faint"> · {fieldText(f(twin, 'source') ?? '')}</span></button>{/if}
        </div>
        <div class="pane selectable">
          {#if tab === 'overview'}
            <dl>
              {#each Object.entries(sel.fields).filter(([n]) => !OVERVIEW_SKIP.has(n)) as [n, v] (n)}
                <dt>{fieldLabel(n)}</dt>
                <dd><FieldValue name={n} value={v} /></dd>
              {/each}
            </dl>
          {:else if tab === 'headers'}
            <dl class="mono hdrs">
              {#each Object.entries(headersOf(sel) ?? {}) as [n, v] (n)}
                <dt>{n}</dt><dd><FieldValue name={n} value={v} secret={/cookie|authorization|token|secret|password/i.test(n)} /></dd>
              {/each}
            </dl>
          {:else if tab === 'body'}
            <pre class="mono body">{fieldText(f(sel, 'body'))}</pre>
          {:else if twin}
            <div class="cmp mono">
              <span class="ch faint">header</span><span class="ch faint">{fieldText(f(sel, 'source') ?? 'this')} #{sel.key}</span><span class="ch faint">{fieldText(f(twin, 'source') ?? 'other')} #{twin.key}</span>
              {#each compare as r (r.n)}
                {@const diff = r.a !== r.b}
                <span class="cn" class:diff>{r.n}</span>
                <span class="cv ellipsis" class:missing={r.a === null} class:diff title={r.a ?? 'absent'}>{r.a ?? 'absent'}</span>
                <span class="cv ellipsis" class:missing={r.b === null} class:diff title={r.b ?? 'absent'}>{r.b ?? 'absent'}</span>
              {/each}
            </div>
            {#if compare.some((r) => r.a === null || r.b === null)}<p class="cmp-note">Only one side sends {compare.filter((r) => r.a === null || r.b === null).map((r) => r.n).join(', ')}.</p>{/if}
          {/if}
        </div>
        <div class="send">
          <div class="ask-label">{analyzer(sel) ? 'Ask an agent about it' : 'No agent analyzed it. Send it to one'}</div>
          <div class="agents">
            {#each app.agents as a (a.session)}
              <button class="to" style="--c: var(--agent-{a.color % 8})" onclick={() => ask(a.session, sel)}>
                <AgentBadge letter={a.letter} color={a.color} size={18} /> <span class="ellipsis">{a.name}</span> <Icon name="arrow" size={13} />
              </button>
            {/each}
          </div>
          {#if !analyzer(sel)}<Button size="sm" variant="ghost" icon="check" onclick={() => markAnalyzed(sel)}>I analyzed it myself</Button>{/if}
        </div>
      </aside>
    {:else if requests.length}
      <div class="hint faint" in:fade>Select a request to see it and send it to an agent. <kbd>↑</kbd> <kbd>↓</kbd> move.</div>
    {/if}
  </div>
</div>

<style>
  .screen {
    height: 100%;
    display: flex;
    flex-direction: column;
  }
  .top {
    padding: 20px 28px 12px;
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
  .flow {
    display: flex;
    align-items: stretch;
    gap: 4px;
    padding: 2px 28px 14px;
  }
  .arrow {
    display: grid;
    place-items: center;
    color: var(--text-3);
  }
  .step {
    display: grid;
    grid-template-columns: auto auto 1fr auto;
    align-items: center;
    column-gap: 7px;
    row-gap: 2px;
    min-width: 170px;
    max-width: 280px;
    padding: 8px 10px;
    border-radius: var(--radius-lg);
    background: var(--raised);
    flex: none;
  }
  .step.t-bad,
  .step.t-warn {
    background: color-mix(in srgb, var(--warn) 9%, var(--raised));
    box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--warn) 30%, transparent);
  }
  .step .n {
    color: var(--text-3);
    font-size: 11px;
  }
  .step .m {
    color: var(--text-2);
    font-size: 11px;
  }
  .step .p {
    font-size: 12px;
    color: var(--text);
  }
  .step.missing {
    background: transparent;
    box-shadow: inset 0 0 0 1px var(--line-2);
    border: 1px dashed transparent;
  }
  .step.missing .p {
    color: var(--text-2);
  }
  .off {
    color: var(--warn);
  }
  .step .s {
    font-size: 11.5px;
    font-weight: 600;
  }
  .req {
    grid-column: 2 / 5;
    font-size: var(--text-xs);
    color: var(--text-3);
  }
  .step.t-warn .req,
  .step.t-bad .req,
  .req.miss {
    color: var(--warn);
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 0 28px 10px;
    border-bottom: 1px solid var(--line);
  }
  .seg {
    display: flex;
    gap: 2px;
    padding: 2px;
    border-radius: var(--radius);
    background: var(--raised);
  }
  .seg button {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 24px;
    padding: 0 10px;
    border: 0;
    border-radius: 5px;
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .seg button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .pend {
    min-width: 16px;
    padding: 0 4px;
    border-radius: 8px;
    font-size: 10.5px;
    font-weight: 600;
    line-height: 16px;
    color: var(--warn);
    background: var(--warn-bg);
  }
  .search {
    margin-left: auto;
    display: flex;
    align-items: center;
    gap: 6px;
    height: 28px;
    padding: 0 9px;
    border-radius: var(--radius);
    background: var(--raised);
    color: var(--text-3);
  }
  .search:focus-within {
    box-shadow: 0 0 0 1px var(--accent);
  }
  .search input {
    width: 220px;
    border: 0;
    outline: none;
    background: transparent;
  }
  .split {
    flex: 1;
    min-height: 0;
    display: grid;
    grid-template-columns: minmax(0, 1fr) 380px;
  }
  .table {
    min-height: 0;
    outline: none;
  }
  .tr {
    width: 100%;
    display: grid;
    grid-template-columns: 40px 56px minmax(140px, 1fr) 52px 72px minmax(64px, 96px) 84px 120px 72px;
    align-items: center;
    gap: 10px;
    padding: 6px 28px;
    border: 0;
    border-bottom: 1px solid var(--line);
    background: transparent;
    text-align: left;
    font-size: 12px;
    color: var(--text);
  }
  .th {
    position: sticky;
    top: 0;
    z-index: 1;
    padding-top: 8px;
    padding-bottom: 8px;
    background: var(--bg-1);
    color: var(--text-3);
    font-family: var(--font-ui);
    font-size: 10.5px;
    font-weight: 600;
    letter-spacing: 0.06em;
    text-transform: uppercase;
  }
  button.tr:hover {
    background: var(--bg-2);
  }
  button.tr.on {
    background: var(--bg-3);
    box-shadow: inset 2px 0 0 var(--accent);
  }
  .path {
    color: var(--text);
  }
  .st {
    font-weight: 600;
  }
  .t-ok {
    color: var(--ok);
  }
  .t-warn {
    color: var(--warn);
  }
  .t-bad {
    color: var(--bad);
  }
  .t-info {
    color: var(--accent);
  }
  .by {
    display: flex;
    align-items: center;
    gap: 6px;
  }
  .ui {
    font-family: var(--font-ui);
    font-size: 12px;
    color: var(--text-2);
  }
  .nobody {
    color: var(--warn);
  }
  .empty {
    padding: 24px 28px;
    max-width: 640px;
    line-height: 1.55;
  }
  .detail {
    border-left: 1px solid var(--line);
    background: var(--bg);
    padding: 14px 16px;
    overflow: auto;
    display: flex;
    flex-direction: column;
    gap: 14px;
  }
  .detail header {
    display: flex;
    align-items: flex-start;
    gap: 8px;
  }
  .dline {
    flex: 1;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: 4px;
  }
  .dmeta {
    display: flex;
    align-items: center;
    gap: 10px;
    font-size: var(--text-sm);
  }
  .tabs {
    display: flex;
    gap: 2px;
    padding: 2px;
    border-radius: var(--radius);
    background: var(--raised);
  }
  .tabs button {
    flex: 1;
    height: 24px;
    border: 0;
    border-radius: 5px;
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
    white-space: nowrap;
  }
  .tabs button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .tabs button:disabled {
    opacity: 0.4;
  }
  .pane {
    min-height: 0;
  }
  .hdrs {
    font-size: 11.5px;
  }
  .body {
    margin: 0;
    padding: 10px;
    border-radius: var(--radius);
    background: var(--raised);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
  }
  .cmp {
    display: grid;
    grid-template-columns: minmax(80px, auto) 1fr 1fr;
    gap: 3px 10px;
    font-size: 11.5px;
  }
  .ch {
    font-family: var(--font-ui);
    font-size: 10.5px;
    padding-bottom: 4px;
  }
  .cn {
    color: var(--text-3);
  }
  .cv.missing {
    color: var(--bad);
    font-style: italic;
  }
  .cn.diff {
    color: var(--needs);
    font-weight: 600;
  }
  .cmp-note {
    margin: 10px 0 0;
    padding: 8px 10px;
    border-radius: var(--radius);
    background: var(--needs-bg);
    color: var(--needs);
    font-size: var(--text-sm);
  }
  .line {
    flex: 1;
    font-size: 12.5px;
    font-weight: 600;
    overflow-wrap: anywhere;
  }
  .x {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    border-radius: 5px;
    background: transparent;
    color: var(--text-3);
  }
  .x:hover {
    background: var(--bg-3);
    color: var(--text);
  }
  dl {
    display: grid;
    grid-template-columns: minmax(70px, max-content) 1fr;
    gap: 5px 12px;
    margin: 0;
    font-size: 12.5px;
  }
  dt {
    color: var(--text-3);
  }
  dd {
    margin: 0;
    min-width: 0;
  }
  .send {
    display: flex;
    flex-direction: column;
    gap: 8px;
    padding-top: 12px;
    border-top: 1px solid var(--line);
  }
  .ask-label {
    font-size: var(--text-sm);
    font-weight: 600;
    color: var(--text-2);
  }
  .agents {
    display: flex;
    flex-direction: column;
    gap: 4px;
  }
  .to {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 6px 8px;
    border: 0;
    border-radius: var(--radius);
    background: var(--raised);
    text-align: left;
    transition: background var(--dur-1) var(--ease);
  }
  .to .ellipsis {
    flex: 1;
  }
  .to:hover {
    background: color-mix(in srgb, var(--c) 12%, var(--raised-2));
  }
  .to :global(.icon:last-child) {
    color: var(--c);
  }
  .hint {
    border-left: 1px solid var(--line);
    padding: 20px;
    font-size: var(--text-sm);
    line-height: 1.6;
  }
  @media (max-width: 1250px) {
    .split {
      grid-template-columns: minmax(0, 1fr) 320px;
    }
  }
</style>
