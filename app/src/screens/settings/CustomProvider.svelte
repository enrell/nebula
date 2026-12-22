<script lang="ts">
  // A provider opencode does not know: described here, seen as the change it makes in opencode's configuration, then
  // written there. Removing one goes the same way.
  import { app } from '../../lib/app.svelte';
  import Dialog from '../../components/Dialog.svelte';
  import Button from '../../components/Button.svelte';
  import Icon from '../../components/Icon.svelte';

  // remove: the id of a provider to take out instead of adding one
  let { open = $bindable(false), remove = $bindable(''), file, onsaved }: { open?: boolean; remove?: string; file: string; onsaved?: () => void } = $props();
  type Row = { id: string; context: string; output: string; image: boolean };
  let name = $state('');
  let id = $state('');
  let baseURL = $state('');
  let protocol = $state('openai');
  let discover = $state(false);
  let models = $state<Row[]>([{ id: '', context: '', output: '', image: false }]);
  let seen = $state<{ file: string; before: string; after: string } | null>(null);
  let busy = $state(false);
  let error = $state('');
  let show = $state(false);

  $effect(() => {
    if (remove && !show) {
      show = true;
      void preview();
    } else if (open && !show) show = true;
  });
  function closed() {
    open = false;
    remove = '';
    seen = null;
    error = '';
  }
  const slug = (s: string) => s.toLowerCase().trim().replace(/[^a-z0-9]+/g, '-').replace(/^-|-$/g, '');
  // "128k", "1M", "32000"
  const num = (s: string) => {
    const m = s.trim().match(/^([\d.]+)\s*([km]?)$/i);
    return m ? Math.round(Number(m[1]) * ({ k: 1000, m: 1_000_000 }[m[2].toLowerCase()] ?? 1)) : undefined;
  };
  const change = () =>
    remove
      ? { remove }
      : { provider: { id: id.trim() || slug(name), name, baseURL: baseURL.trim(), api: protocol, discover, models: models.filter((m) => m.id.trim()).map((m) => ({ id: m.id.trim(), context: num(m.context), output: num(m.output), image: m.image })) } };

  async function preview() {
    busy = true;
    error = '';
    try {
      seen = await app.call('providers.custom', change());
    } catch (e) {
      error = (e as Error).message;
    }
    busy = false;
  }
  async function save() {
    busy = true;
    error = '';
    try {
      const r = await app.call<{ backup: string | null }>('providers.custom', { ...change(), save: true, before: seen!.before });
      app.toast('ok', r.backup ? `Saved. The file as it was: ${r.backup.split(/[\\/]/).pop()}` : 'Saved');
      show = false;
      onsaved?.();
    } catch (e) {
      error = (e as Error).message;
      seen = null;
      if (remove) void preview();
    }
    busy = false;
  }

  // the lines that change, with two around them
  const lines = $derived.by(() => {
    if (!seen) return [];
    const a = seen.before ? seen.before.split('\n') : [];
    const b = seen.after.split('\n');
    let start = 0;
    while (start < a.length && start < b.length && a[start] === b[start]) start++;
    let end = 0;
    while (end < a.length - start && end < b.length - start && a[a.length - 1 - end] === b[b.length - 1 - end]) end++;
    const from = Math.max(0, start - 2);
    return [
      ...a.slice(from, start).map((t) => ({ k: ' ', t })),
      ...a.slice(start, a.length - end).map((t) => ({ k: '−', t })),
      ...b.slice(start, b.length - end).map((t) => ({ k: '+', t })),
      ...b.slice(b.length - end, b.length - end + 2).map((t) => ({ k: ' ', t })),
    ];
  });
  const ready = $derived(!!(name.trim() || id.trim()) && !!baseURL.trim() && (discover || models.some((m) => m.id.trim())));
</script>

<Dialog bind:open={show} title={remove ? `Remove ${remove}` : seen ? 'What changes' : 'Your own provider'} width={600} onclose={closed}>
  {#if seen}
    <p class="p">In <span class="mono selectable">{seen.file}</span>, which every program that uses opencode reads.{#if seen.before} A copy of the file as it is now stays beside it.{/if}</p>
    <div class="diff mono scroll selectable">
      {#each lines as l, i (i)}<div class:add={l.k === '+'} class:del={l.k === '−'}><span aria-hidden="true">{l.k}</span>{l.t || ' '}</div>{/each}
    </div>
  {:else if !remove}
    <form id="custom" onsubmit={(e) => (e.preventDefault(), preview())}>
      <div class="two">
        <div><label for="p-name">Name</label><input id="p-name" bind:value={name} placeholder="LM Studio" autocomplete="off" /></div>
        <div><label for="p-id">Id</label><input id="p-id" class="mono" bind:value={id} placeholder={slug(name) || 'lm-studio'} autocomplete="off" spellcheck="false" /></div>
      </div>
      <div class="two wide">
        <div><label for="p-url">Address</label><input id="p-url" class="mono" bind:value={baseURL} placeholder="http://127.0.0.1:1234/v1" autocomplete="off" spellcheck="false" /></div>
        <div><label for="p-api">API</label>
          <select id="p-api" bind:value={protocol}><option value="openai">OpenAI, chat</option><option value="responses">OpenAI, responses</option><option value="anthropic">Anthropic</option></select>
        </div>
      </div>
      <label class="ck"><input type="checkbox" bind:checked={discover} /> <span>Ask the server for its models <span class="faint">It has to answer <span class="mono">/models</span>.</span></span></label>
      <div class="ml">
        <div class="mh faint"><span>Model id</span><span>Context</span><span>Output</span><span>Images</span><span></span></div>
        {#each models as m, i (i)}
          <div class="mr">
            <input class="mono" bind:value={m.id} placeholder="qwen3.8-27b" aria-label="Model {i + 1}: id" spellcheck="false" autocomplete="off" />
            <input class="mono" bind:value={m.context} placeholder="128k" aria-label="Model {i + 1}: context" />
            <input class="mono" bind:value={m.output} placeholder="8k" aria-label="Model {i + 1}: output" />
            <input type="checkbox" bind:checked={m.image} aria-label="Model {i + 1}: reads images" />
            <button type="button" class="x" aria-label="Remove model {i + 1}" onclick={() => models.splice(i, 1)} disabled={models.length === 1 && !discover}><Icon name="x" size={12} /></button>
          </div>
        {/each}
        <button type="button" class="add" onclick={() => models.push({ id: '', context: '', output: '', image: false })}><Icon name="plus" size={12} /> Another model</button>
      </div>
      <p class="p faint">If it needs a key, add it from the list once the provider is there.</p>
    </form>
  {:else if !error}<p class="p">Reading {file}…</p>{/if}
  {#if error}<p class="err selectable" role="alert"><Icon name="alert" size={13} /> {error}</p>{/if}
  {#snippet footer()}
    {#if seen}
      {#if !remove}<Button variant="ghost" onclick={() => (seen = null)}>Back</Button>{/if}
      <Button variant={remove ? 'danger' : 'primary'} onclick={save} disabled={busy}>{remove ? 'Remove' : 'Save'}</Button>
    {:else}
      <Button variant="primary" onclick={preview} disabled={busy || (!remove && !ready)}>See the change</Button>
    {/if}
  {/snippet}
</Dialog>

<style>
  .p {
    margin: 0 0 12px;
    color: var(--text-2);
    line-height: 1.5;
    overflow-wrap: anywhere;
  }
  .p.faint {
    margin: 14px 0 0;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .two {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 12px;
    margin-bottom: 12px;
  }
  .two.wide {
    grid-template-columns: 1fr 180px;
  }
  label {
    display: block;
    margin-bottom: 6px;
    font-weight: 500;
  }
  select {
    width: 100%;
    height: 32px;
  }
  input:not([type='checkbox']) {
    width: 100%;
    height: 32px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
  }
  input[type='checkbox'] {
    accent-color: var(--cta);
  }
  .ck {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 4px 0 14px;
    font-weight: 400;
  }
  .mh,
  .mr {
    display: grid;
    grid-template-columns: 1fr 84px 84px 50px 24px;
    gap: 8px;
    align-items: center;
    margin-bottom: 6px;
  }
  .mh {
    font-size: var(--text-sm);
  }
  .mr input[type='checkbox'] {
    justify-self: center;
  }
  .x {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    background: none;
    color: var(--text-3);
  }
  .x:hover:not(:disabled) {
    color: var(--text);
  }
  .x:disabled {
    visibility: hidden;
  }
  .add {
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 4px 0;
    border: 0;
    background: none;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .add:hover {
    color: var(--text);
  }
  .diff {
    max-height: 42vh;
    padding: 8px 0;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    line-height: 1.6;
  }
  .diff div {
    padding: 0 12px 0 6px;
    white-space: pre;
    width: max-content;
    min-width: 100%;
  }
  .diff span {
    display: inline-block;
    width: 18px;
    color: var(--text-3);
    text-align: center;
  }
  .diff .add {
    display: block;
    font-size: inherit;
    background: var(--diff-add);
    color: var(--diff-add-text);
  }
  .diff .del {
    background: var(--diff-del);
    color: var(--diff-del-text);
  }
  .err {
    display: flex;
    gap: 7px;
    margin: 12px 0 0;
    color: var(--bad);
    line-height: 1.45;
    overflow-wrap: anywhere;
  }
  .err :global(.icon) {
    flex: none;
    margin-top: 2px;
  }
</style>
