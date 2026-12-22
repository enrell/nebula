<script lang="ts">
  import { fade, slide } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { ago, decodeJwt, fieldLabel, fieldText, until } from '../lib/format';
  import type { Entry } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import Button from '../components/Button.svelte';
  import AgentBadge from '../components/AgentBadge.svelte';
  import FieldValue from '../components/FieldValue.svelte';
  import EntryEditor from '../components/EntryEditor.svelte';

  const KIND: Record<string, { label: string; icon: string; primary: string[]; secondary: string[] }> = {
    credential: { label: 'Credentials and sessions', icon: 'key', primary: ['value'], secondary: ['where', 'expires', 'role'] },
    token: { label: 'Tokens', icon: 'lock', primary: ['value'], secondary: ['where', 'expires'] },
    protection: { label: 'Protections', icon: 'shield', primary: ['what'], secondary: ['state', 'where', 'how'] },
    crypto: { label: 'Cryptography', icon: 'hash', primary: ['algorithm', 'what'], secondary: ['state', 'key', 'where'] },
    route: { label: 'Routes', icon: 'route', primary: ['path'], secondary: ['method', 'requires', 'status'] },
    hypothesis: { label: 'Hypotheses', icon: 'beaker', primary: ['text'], secondary: ['state'] },
    measurement: { label: 'Measurements', icon: 'chart', primary: ['name', 'summary'], secondary: ['where'] },
    note: { label: 'Notes', icon: 'note', primary: ['text'], secondary: [] },
  };
  const label = fieldLabel;
  const SECRET = new Set(['value', 'password', 'secret', 'cookie', 'token', 'api_key', 'apikey', 'key', 'session']);
  const secretKind = (k: string) => k === 'credential' || k === 'token';

  let filter = $state<string>('all');
  let q = $state('');
  let open = $state<string | null>(null);
  let editing = $state(false);
  let current = $state<Entry | null>(null);
  let newKind = $state('note');
  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 15_000);
    return () => clearInterval(t);
  });

  const all = $derived(app.ws?.catalog ?? []);
  const requests = $derived(all.filter((e) => e.kind === 'request').length);
  const entries = $derived(all.filter((e) => e.kind !== 'request' && (filter === 'all' || e.kind === filter) && (!q || `${e.key} ${JSON.stringify(e.fields)}`.toLowerCase().includes(q.toLowerCase()))));
  const groups = $derived(
    Object.keys(KIND)
      .map((kind) => ({ kind, entries: entries.filter((e) => e.kind === kind).sort((a, b) => order(a) - order(b) || b.updated - a.updated) }))
      .filter((g) => g.entries.length),
  );
  // what changed since the examiner looked, on this screen (requests have their own); when everything is new (a case
  // opened for the first time) the dots would say nothing, so none are drawn
  const unseen = $derived(all.filter((e) => e.kind !== 'request' && app.isUnseen(e)).length);
  const allNew = $derived(unseen > 0 && unseen === all.length - requests);
  const target = $derived(app.agent ?? app.agents[0] ?? null);
  const counts = $derived(Object.fromEntries(Object.keys(KIND).map((k) => [k, all.filter((e) => e.kind === k).length])));

  function order(e: Entry) {
    const o = e.fields.order;
    return typeof o === 'number' ? o : 1e9;
  }
  function primary(e: Entry): [string, unknown] | null {
    for (const k of KIND[e.kind]?.primary ?? []) if (e.fields[k] !== undefined) return [k, e.fields[k]];
    const first = Object.entries(e.fields)[0];
    return first ?? null;
  }
  function secondary(e: Entry): [string, unknown][] {
    const p = primary(e)?.[0];
    return (KIND[e.kind]?.secondary ?? []).filter((k) => k !== p && e.fields[k] !== undefined).map((k) => [k, e.fields[k]]);
  }
  function expiry(e: Entry): { text: string; bad: boolean } | null {
    const v = e.fields.value;
    const jwt = typeof v === 'string' ? decodeJwt(v) : null;
    if (jwt?.expires) return { text: until(jwt.expires, now), bad: jwt.expires < now };
    return null;
  }
  function edit(e: Entry | null, kind = 'note') {
    current = e;
    newKind = kind;
    editing = true;
  }
  function attach(e: Entry) {
    if (target) app.ask(target.session, `From the case catalog, ${e.kind}/${e.key}: ${JSON.stringify(e.fields)}`);
  }
</script>

<div class="screen">
  <header class="top">
    <div>
      <h1>Case</h1>
      <p class="muted">What the investigation knows and keeps using: the agents record it as they work, and you can correct it.</p>
    </div>
    <div class="tools">
      {#if unseen}<Button size="sm" variant="ghost" icon="check" onclick={() => app.run('catalog.seen')} title="Clear the marks on entries that changed since you looked">{allNew ? `${unseen} new · mark seen` : `${unseen} changed · mark seen`}</Button>{/if}
      <Button size="sm" variant="primary" icon="plus" onclick={() => edit(null, filter === 'all' ? 'note' : filter)}>Add entry</Button>
    </div>
  </header>
  <div class="filters">
    <div class="seg" role="tablist" aria-label="Kinds">
      <button role="tab" aria-selected={filter === 'all'} class:on={filter === 'all'} onclick={() => (filter = 'all')}>All <span class="n">{all.length - requests}</span></button>
      {#each Object.entries(KIND) as [k, meta] (k)}
        {#if counts[k]}<button role="tab" aria-selected={filter === k} class:on={filter === k} onclick={() => (filter = k)}>{meta.label} <span class="n">{counts[k]}</span></button>{/if}
      {/each}
    </div>
    {#if requests}<button class="to-req" onclick={() => app.openTool('requests')}><Icon name="request" size={13} /> {requests} requests <Icon name="arrow" size={12} /></button>{/if}
    <label class="search">
      <Icon name="search" size={14} />
      <span class="visually-hidden">Filter entries</span>
      <input bind:value={q} placeholder="Filter" />
    </label>
  </div>

  <div class="body scroll">
    {#if !groups.length}
      <div class="empty" in:fade>
        <Icon name="database" size={28} stroke={1.4} />
        <h2>{q || filter !== 'all' ? 'Nothing matches' : 'Nothing recorded yet'}</h2>
        <p class="muted">The agents add to it with <span class="mono">nebula_catalog_put</span> as they work: the credentials and cookies the tests use, tokens, protections, cryptography, routes in the app's order, hypotheses and measurements.</p>
      </div>
    {:else}
      {#each groups as g (g.kind)}
        <section class="group">
          <h2 class="gh"><Icon name={KIND[g.kind].icon} size={14} /> {KIND[g.kind].label} <span class="faint">{g.entries.length}</span></h2>
          <div class="rows" role="list">
            {#each g.entries as e (e.kind + '/' + e.key)}
              {@const id = `${e.kind}/${e.key}`}
              {@const p = primary(e)}
              {@const exp = expiry(e)}
              {@const by = app.agentByLetter(e.by)}
              <div class="row" class:open={open === id} role="listitem">
                <button class="line" onclick={() => (open = open === id ? null : id)} aria-expanded={open === id}>
                  <span class="mark" title={app.isUnseen(e) ? 'Changed since you looked' : ''}>{#if !allNew && app.isUnseen(e)}<span class="new"></span>{/if}</span>
                  <span class="key mono ellipsis">{e.key}</span>
                  <span class="val ellipsis">{#if p}<FieldValue name={p[0]} value={p[1]} secret={secretKind(e.kind) && SECRET.has(p[0].toLowerCase())} inline />{/if}</span>
                  <span class="sec">
                    {#if exp}<span class="pill" class:bad={exp.bad}>{exp.text}</span>{/if}
                    {#each secondary(e) as [k, v] (k)}
                      {#if k === 'state' || k === 'status'}<FieldValue name={k} value={v} />{:else}<span class="chip ellipsis" title="{label(k)}: {fieldText(v)}">{fieldText(v)}</span>{/if}
                    {/each}
                  </span>
                  <span class="by">{#if by}<AgentBadge letter={e.by} color={by.color} size={18} />{:else}<span class="faint you">{e.by === 'examiner' ? 'you' : e.by}</span>{/if}</span>
                  <span class="when faint">{ago(e.updated, now)}</span>
                </button>
                {#if open === id}
                  <div class="detail" transition:slide={{ duration: 180, easing: cubicOut }}>
                    <dl class="selectable">
                      {#each Object.entries(e.fields) as [n, v] (n)}
                        <dt>{label(n)}</dt>
                        <dd><FieldValue name={n} value={v} secret={secretKind(e.kind) && SECRET.has(n.toLowerCase())} /></dd>
                      {/each}
                    </dl>
                    <div class="acts">
                      <span class="faint meta">by {e.by === 'examiner' ? 'you' : by ? `${by.letter} · ${by.name}` : e.by} · revision {e.revision} · {new Date(e.updated).toLocaleString()}</span>
                      {#if target}<Button size="sm" variant="ghost" icon="link" onclick={() => attach(e)} title="Adds this entry to {target.letter} · {target.name}'s draft">Add to {target.letter}'s message</Button>{/if}
                      <Button size="sm" variant="ghost" icon="pencil" onclick={() => edit(e)}>Edit</Button>
                    </div>
                  </div>
                {/if}
              </div>
            {/each}
          </div>
        </section>
      {/each}
    {/if}
  </div>
</div>

<EntryEditor bind:open={editing} entry={current} kind={newKind} />

<style>
  .screen {
    height: 100%;
    display: flex;
    flex-direction: column;
  }
  .top {
    display: flex;
    align-items: flex-end;
    justify-content: space-between;
    gap: 16px;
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
    max-width: 72ch;
  }
  .tools {
    display: flex;
    gap: 6px;
  }
  .filters {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 0 28px 12px;
    border-bottom: 1px solid var(--line);
  }
  .seg {
    display: flex;
    flex-wrap: wrap;
    gap: 2px;
    padding: 2px;
    border-radius: var(--radius);
    background: var(--raised);
    box-shadow: var(--shadow-card);
  }
  .seg button {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 24px;
    padding: 0 9px;
    border: 0;
    border-radius: 5px;
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .seg button:hover {
    color: var(--text);
  }
  .seg button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .n {
    color: var(--text-3);
    font-size: 11px;
  }
  .to-req {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 26px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .to-req:hover {
    background: var(--hover);
    color: var(--text);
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
  .search input {
    width: 170px;
    border: 0;
    outline: none;
    background: transparent;
  }
  .search:focus-within {
    box-shadow: 0 0 0 1px var(--accent);
  }
  .body {
    flex: 1;
    min-height: 0;
    padding: 8px 28px 32px;
  }
  .group {
    margin-top: 14px;
  }
  .gh {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 0 0 4px;
    padding: 0 8px;
    font-size: var(--text-sm);
    font-weight: 600;
    color: var(--text-2);
  }
  .row {
    border-radius: var(--radius-lg);
    transition: background var(--dur-1) var(--ease);
  }
  .row.open {
    background: var(--raised);
  }
  .line {
    width: 100%;
    display: grid;
    grid-template-columns: 10px minmax(120px, 200px) minmax(0, 0.8fr) minmax(0, 1.5fr) 22px 64px;
    align-items: center;
    gap: 12px;
    min-height: 34px;
    padding: 5px 8px;
    border: 0;
    border-radius: var(--radius-lg);
    background: transparent;
    text-align: left;
  }
  .line:hover {
    background: var(--hover);
  }
  .row.open .line:hover {
    background: transparent;
  }
  .new {
    display: block;
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--accent);
  }
  .key {
    font-weight: 600;
    font-size: 12.5px;
  }
  .val {
    min-width: 0;
    color: var(--text);
  }
  .sec {
    display: flex;
    align-items: center;
    gap: 6px;
    min-width: 0;
    overflow: hidden;
  }
  .chip {
    max-width: 320px;
    font-size: var(--text-sm);
    color: var(--text-2);
  }
  .chip + .chip::before {
    content: '·';
    margin-right: 6px;
    color: var(--text-3);
  }
  .pill {
    flex: none;
    font-size: 11px;
    font-weight: 600;
    padding: 0 7px;
    border-radius: 9px;
    line-height: 18px;
    color: var(--ok);
    background: var(--ok-bg);
  }
  .pill.bad {
    color: var(--bad);
    background: var(--bad-bg);
  }
  .by {
    display: grid;
    place-items: center;
  }
  .you {
    font-size: var(--text-xs);
  }
  .when {
    font-size: var(--text-xs);
    text-align: right;
    font-variant-numeric: tabular-nums;
  }
  .detail {
    padding: 4px 16px 12px 30px;
  }
  dl {
    display: grid;
    grid-template-columns: minmax(90px, max-content) 1fr;
    gap: 5px 16px;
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
  .acts {
    display: flex;
    align-items: center;
    gap: 4px;
    margin-top: 10px;
  }
  .acts .meta {
    flex: 1;
    font-size: var(--text-xs);
  }
  .empty {
    max-width: 520px;
    margin: 12vh auto 0;
    text-align: center;
    color: var(--text-3);
  }
  .empty h2 {
    margin: 10px 0 6px;
    font-size: var(--text-lg);
    font-weight: 600;
    color: var(--text);
  }
  .empty p {
    margin: 0;
    line-height: 1.55;
  }
</style>
