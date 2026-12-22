<script lang="ts">
  // The examiner adds or corrects a catalog entry: kind, key, and its fields as name = value lines
  import { app } from '../lib/app.svelte';
  import type { Entry } from '../lib/types';
  import Dialog from './Dialog.svelte';
  import Button from './Button.svelte';

  let { open = $bindable(false), entry = null, kind = 'note' }: { open?: boolean; entry?: Entry | null; kind?: string } = $props();
  let k = $state('note');
  let key = $state('');
  let fields = $state('');
  let error = $state('');

  $effect(() => {
    if (!open) return;
    k = entry?.kind ?? kind;
    key = entry?.key ?? '';
    fields = entry ? Object.entries(entry.fields).map(([n, v]) => `${n} = ${typeof v === 'string' ? v : JSON.stringify(v)}`).join('\n') : '';
    error = '';
  });

  function parse(): Record<string, unknown> | null {
    const out: Record<string, unknown> = {};
    for (const line of fields.split('\n')) {
      if (!line.trim()) continue;
      const i = line.indexOf('=');
      if (i < 1) {
        error = `“${line.trim()}” is not name = value`;
        return null;
      }
      const name = line.slice(0, i).trim();
      const raw = line.slice(i + 1).trim();
      let v: unknown = raw;
      if (/^(\{|\[|true$|false$|null$|-?\d+(\.\d+)?$)/.test(raw)) {
        try {
          v = JSON.parse(raw);
        } catch {
          v = raw;
        }
      }
      out[name] = v;
    }
    if (entry) for (const n of Object.keys(entry.fields)) if (!(n in out)) out[n] = null;
    return out;
  }

  async function save() {
    const f = parse();
    if (!f || !key.trim()) {
      if (!key.trim()) error = 'An entry needs a key';
      return;
    }
    const r = await app.run('catalog.put', { kind: k, key: key.trim(), fields: f });
    if (r) open = false;
  }

  async function remove() {
    if (!entry) return;
    await app.run('catalog.remove', { kind: entry.kind, key: entry.key });
    open = false;
  }
</script>

<Dialog bind:open title={entry ? `${entry.kind} · ${entry.key}` : 'New catalog entry'} width={560}>
  <form id="ee-form" class="form" onsubmit={(e) => (e.preventDefault(), save())}>
    <div class="row">
      <div class="field">
        <label for="ee-kind">Kind</label>
        <select id="ee-kind" bind:value={k} disabled={!!entry}>
          {#each app.ws?.kinds ?? [] as x (x.kind)}<option value={x.kind}>{x.kind}</option>{/each}
        </select>
      </div>
      <div class="field grow">
        <label for="ee-key">Key</label>
        <input id="ee-key" class="mono" bind:value={key} disabled={!!entry} placeholder="refresh" />
      </div>
    </div>
    <p class="help faint">{app.ws?.kinds.find((x) => x.kind === k)?.help}</p>
    <div class="field">
      <label for="ee-fields">Fields <span class="faint">one per line: name = value</span></label>
      <textarea id="ee-fields" class="mono" rows="8" bind:value={fields} placeholder="method = POST&#10;path = /auth/refresh&#10;requires = x-device-sig"></textarea>
    </div>
    {#if error}<p class="err">{error}</p>{/if}
  </form>
  {#snippet footer()}
    {#if entry}<Button variant="danger" icon="trash" onclick={remove}>Delete</Button>{/if}
    <span class="grow"></span>
    <Button variant="ghost" onclick={() => (open = false)}>Cancel</Button>
    <Button variant="primary" type="submit" form="ee-form">Save</Button>
  {/snippet}
</Dialog>

<style>
  .form {
    display: flex;
    flex-direction: column;
    gap: 12px;
  }
  .row {
    display: flex;
    gap: 10px;
    align-items: flex-end;
  }
  .grow {
    flex: 1;
  }
  .field {
    display: flex;
    flex-direction: column;
    gap: 5px;
  }
  label {
    font-size: var(--text-sm);
    color: var(--text-2);
  }
  select {
    height: 34px;
  }
  input,
  textarea {
    padding: 7px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    outline: none;
    resize: vertical;
  }
  input:focus,
  textarea:focus {
    border-color: var(--accent);
  }
  .help {
    margin: -4px 0 0;
    font-size: var(--text-sm);
    line-height: 1.5;
  }
  .err {
    margin: 0;
    color: var(--bad);
    font-size: var(--text-sm);
  }
</style>
