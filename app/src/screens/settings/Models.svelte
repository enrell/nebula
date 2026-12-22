<script lang="ts">
  // Every model of every engine: what it takes and gives, what it costs, the ones to list first, the one new agents get
  import { app } from '../../lib/app.svelte';
  import { MODE_INFO } from '../../lib/modes';
  import type { EngineId, Model, Settings, WorkMode } from '../../lib/types';
  import { engineName, engineOf, fromText, modelGroups, programName } from '../../lib/engine';
  import { price } from '../../lib/connect';
  import { tokens } from '../../lib/format';
  import Icon from '../../components/Icon.svelte';

  const s = $derived(app.settings);
  const save = (patch: Partial<Settings>) => app.saveSettings({ ...$state.snapshot(s!), ...patch } as Settings);
  const ref = (m: Model) => `${m.providerID}/${m.id}`;
  const all = $derived(app.ws?.models ?? []);

  // the effort, among the variants of the default model (or opencode's default when none is set)
  const defaultModel = $derived.by(() => {
    const d = app.ws?.defaultModel;
    const want = s?.defaultModel || (d ? `${d.providerID}/${d.id}` : '');
    return all.find((m) => ref(m) === want) ?? null;
  });

  // a mode's own model and effort ('' = the ones above)
  const own = (m: WorkMode) => s?.modes?.[m]?.model ?? '';
  const variantsOf = (m: WorkMode) => all.find((x) => ref(x) === own(m))?.variants ?? [];
  const setMode = (m: WorkMode, model: string, variant = '') => save({ modes: { ...$state.snapshot(s!).modes, [m]: { model, variant } } });

  let q = $state('');
  let only = $state<'all' | 'favorites' | EngineId>('all');
  // the ones that have models here
  const engines = $derived(modelGroups(all).map((g) => g.id));
  let sort = $state<'name' | 'context' | 'cost'>('name');
  const fav = $derived(new Set(s?.favorites ?? []));
  const shown = $derived.by(() => {
    const words = q.toLowerCase().split(/\s+/).filter(Boolean);
    const list = modelGroups(all)
      .flatMap((g) => g.models)
      .filter((m) => (only === 'favorites' ? fav.has(ref(m)) : only === 'all' || engineOf(m.providerID) === only))
      .filter((m) => words.every((w) => `${m.name} ${ref(m)}`.toLowerCase().includes(w)));
    if (sort === 'context') return list.sort((a, b) => (b.context ?? 0) - (a.context ?? 0));
    // what nobody says the price of goes last
    if (sort === 'cost') return list.sort((a, b) => (a.cost?.output ?? Infinity) - (b.cost?.output ?? Infinity));
    return list.sort((a, b) => Number(fav.has(ref(b))) - Number(fav.has(ref(a))));
  });
  // opencode with every provider has hundreds: the first ones, then the rest on request
  let more = $state(1);
  $effect(() => {
    void [q, only, sort];
    more = 1;
  });
  const page = $derived(shown.slice(0, more * 80));

  // the ends of the scale say it; the whole list is in the title
  const efforts = (v?: string[]) => (!v?.length ? '—' : v.length < 3 ? v.join(', ') : `${v[0]} to ${v[v.length - 1]}`);

  // Claude Code and Antigravity say a model's limits with its answers, not in their lists
  const unsaid = (m: Model, n?: number | null) => (n ? undefined : engineOf(m.providerID) !== 'opencode' ? `${programName(m.providerID)} says it once an agent has used this model` : 'Its provider does not say');

  function star(m: Model) {
    const r = ref(m);
    void save({ favorites: fav.has(r) ? s!.favorites.filter((x) => x !== r) : [...(s!.favorites ?? []), r] });
  }
</script>

<h1>Models</h1>
<p class="lead">What each model takes, writes and costs, as its engine reports it. The star puts one first in every list.</p>
<div class="rows">
  <div class="row">
    <div class="rl"><div class="rn">Default model</div><div class="rd">{app.ws ? 'What a new agent starts with. Its provider also says which engine it runs on: Claude, or opencode for the rest.' : 'Open a workspace to choose among the models.'}</div></div>
    <select aria-label="Default model" value={s?.defaultModel ?? ''} onchange={(e) => save({ defaultModel: e.currentTarget.value, defaultVariant: '' })} disabled={!app.ws}>
      <option value="">opencode's default{app.ws?.defaultModel?.name ? ` (${app.ws.defaultModel.name})` : ''}</option>
      {#each modelGroups(all) as g (g.id)}
        <optgroup label={g.name}>{#each g.models as m (ref(m))}<option value={ref(m)}>{m.name}{m.free ? ' · free' : ''}{fromText(m)}</option>{/each}</optgroup>
      {/each}
    </select>
  </div>
  <div class="row">
    <div class="rl"><div class="rn">Default effort</div><div class="rd">How hard it thinks: its reasoning level, among that model's own.</div></div>
    <select aria-label="Default effort" value={s?.defaultVariant ?? ''} onchange={(e) => save({ defaultVariant: e.currentTarget.value })} disabled={!defaultModel?.variants?.length}>
      <option value="">The model's default</option>
      {#each defaultModel?.variants ?? [] as v (v)}<option value={v}>{v}</option>{/each}
    </select>
  </div>
</div>

<h2>By kind of work</h2>
<div class="rows">
  {#each MODE_INFO as m (m.id)}
    <div class="row">
      <div class="rl"><div class="rn mname"><Icon name={m.icon} size={13} /> {m.label}</div></div>
      <select aria-label="Model for {m.label}" value={own(m.id)} onchange={(e) => setMode(m.id, e.currentTarget.value)} disabled={!app.ws}>
        <option value="">The default model</option>
        {#if own(m.id) && !all.some((x) => ref(x) === own(m.id))}<option value={own(m.id)}>{own(m.id)}</option>{/if}
        {#each modelGroups(all) as g (g.id)}
          <optgroup label={g.name}>{#each g.models as x (ref(x))}<option value={ref(x)}>{x.name}{fromText(x)}</option>{/each}</optgroup>
        {/each}
      </select>
      {#if variantsOf(m.id).length}
        <select class="effort" aria-label="Effort for {m.label}" value={s?.modes?.[m.id]?.variant ?? ''} onchange={(e) => setMode(m.id, own(m.id), e.currentTarget.value)}>
          <option value="">Its own effort</option>
          {#each variantsOf(m.id) as v (v)}<option value={v}>{v}</option>{/each}
        </select>
      {/if}
    </div>
  {/each}
</div>

{#if app.ws}
  <div class="mbar">
    <label class="finder"><Icon name="search" size={13} /><span class="visually-hidden">Search models</span><input bind:value={q} placeholder="Search {all.length} models" spellcheck="false" /></label>
    <div class="seg" role="radiogroup" aria-label="Which models">
      {#each [['all', 'All'], ['favorites', 'Starred'], ...engines.map((id) => [id, engineName(id)])] as [id, label] (id)}
        <button role="radio" aria-checked={only === id} class:on={only === id} onclick={() => (only = id as typeof only)}>{label}</button>
      {/each}
    </div>
    <select aria-label="Sort by" bind:value={sort}><option value="name">Starred first</option><option value="context">Most context</option><option value="cost">Cheapest</option></select>
  </div>
  <div class="table models">
    <div class="th mono"><span class="star"></span><span class="grow">Model</span><span class="n">Context</span><span class="n">Output</span><span class="eff">Efforts</span><span class="r">Reads</span><span class="c" title="Dollars per million tokens, in and out">$ in / out</span></div>
    {#each page as m (ref(m))}
      <div class="tr" class:older={m.older}>
        <button class="star" class:on={fav.has(ref(m))} onclick={() => star(m)} aria-pressed={fav.has(ref(m))} aria-label="Star {m.name}" title={fav.has(ref(m)) ? 'Starred' : 'Star it'}>
          <svg width="14" height="14" viewBox="0 0 24 24" fill={fav.has(ref(m)) ? 'currentColor' : 'none'} stroke="currentColor" stroke-width="1.6" stroke-linejoin="round" aria-hidden="true"><path d="M12 3.8l2.5 5.2 5.7.8-4.1 4 1 5.7-5.1-2.7-5.1 2.7 1-5.7-4.1-4 5.7-.8z" /></svg>
        </button>
        <span class="grow">
          <span class="tname">{m.name}{#if m.free}<span class="tag ok">free</span>{/if}{#if m === defaultModel}<span class="tag">default</span>{/if}{#if m.tools === false}<span class="tag warn" title="It cannot call tools, so an agent on it can only talk">no tools</span>{/if}</span>
          <span class="mono id faint selectable" title={ref(m)}>{ref(m)}</span>
        </span>
        <span class="n mono" title={unsaid(m, m.context)}>{m.context ? tokens(m.context) : '—'}</span>
        <span class="n mono" title={unsaid(m, m.output)}>{m.output ? tokens(m.output) : '—'}</span>
        <span class="eff faint" title={m.variants?.join(', ')}>{efforts(m.variants)}</span>
        <span class="r faint">{m.image ? 'text, images' : 'text'}</span>
        <span class="c mono">{#if engineOf(m.providerID) !== 'opencode'}<span class="faint">your plan</span>{:else if m.cost && (m.cost.input || m.cost.output)}{price(m.cost.input)} / {price(m.cost.output)}{:else if m.free}0{:else}—{/if}</span>
      </div>
    {:else}
      <div class="tr faint small">{only === 'favorites' && !q ? 'No starred models yet.' : 'No model matches.'}</div>
    {/each}
  </div>
  {#if shown.length > page.length}<button class="mini wide moreb" onclick={() => more++}>Show more ({shown.length - page.length})</button>{/if}
  <p class="faint small foot">A model you miss may need its provider connected. <button class="inline" onclick={() => (app.settingsSection = 'providers')}>Providers</button></p>
{/if}

<style>
  .mname {
    display: flex;
    align-items: center;
    gap: 8px;
  }
  .row .effort {
    width: 130px;
  }
  .mbar {
    display: flex;
    align-items: center;
    gap: 10px;
    margin: 26px 0 10px;
  }
  .mbar .finder {
    flex: 1;
    height: 30px;
  }
  @media (max-width: 900px) {
    .mbar {
      flex-wrap: wrap;
    }
    .mbar .finder {
      flex-basis: 100%;
    }
    .mbar select {
      margin-left: auto;
    }
  }
  .models .tr {
    gap: 14px;
    transition: background var(--dur-1) var(--ease);
  }
  .models .tr:hover {
    background: var(--raised);
  }
  .models .th {
    gap: 14px;
  }
  .models .older .tname {
    color: var(--text-2);
  }
  .star {
    width: 22px;
    flex: none;
  }
  button.star {
    display: grid;
    place-items: center;
    height: 22px;
    padding: 0;
    border: 0;
    background: none;
    color: var(--text-3);
    transition: transform var(--dur-2) var(--spring), color var(--dur-1) var(--ease);
  }
  button.star:hover {
    color: var(--text);
    transform: scale(1.12);
  }
  button.star.on {
    color: var(--warn);
  }
  .id {
    display: block;
    font-size: 11px;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .n {
    width: 62px;
    text-align: right;
  }
  .eff {
    width: 120px;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    font-size: var(--text-sm);
  }
  .r {
    width: 84px;
    font-size: var(--text-sm);
  }
  .c {
    width: 96px;
    text-align: right;
  }
  .th .eff,
  .th .r {
    font-size: 11px;
  }
  .tr .n,
  .tr .c {
    font-size: var(--text-sm);
  }
  .tag {
    padding: 0 5px;
    border-radius: var(--radius);
    background: var(--bg-4);
    color: var(--text-2);
    font-size: 10.5px;
    font-weight: 500;
  }
  .tag.ok {
    background: var(--ok-bg);
    color: var(--ok);
  }
  .tag.warn {
    background: var(--warn-bg);
    color: var(--warn);
  }
  .moreb {
    margin-top: 10px;
  }
  .foot {
    margin-top: 16px;
  }
  .inline {
    padding: 0;
    border: 0;
    background: none;
    color: var(--accent);
  }
  .inline:hover {
    text-decoration: underline;
  }
  @media (max-width: 1100px) {
    .eff,
    .r {
      display: none;
    }
  }
  /* what it is goes under its name before it squeezes it */
  .models .tr .tname {
    flex-wrap: wrap;
    gap: 2px 9px;
  }
</style>
