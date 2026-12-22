<script lang="ts">
  // The person's own environment variables, the ones nebula set: for every program they start, agents included
  import { app } from '../../lib/app.svelte';
  import Icon from '../../components/Icon.svelte';
  import Button from '../../components/Button.svelte';
  import { copy } from '../../lib/export';
  import { watch } from '../../lib/watch.svelte';

  type Var = { name: string; hint: string };
  let list = $state<Var[] | null>(null);
  let shown = $state<Record<string, string>>({});
  let name = $state('');
  let value = $state('');
  let busy = $state(false);
  let asked = $state('');
  let box: HTMLInputElement | undefined = $state();

  async function load() {
    list = (await app.run<Var[]>('env.list')) ?? list ?? [];
  }
  // an agent's request may have added one
  watch(() => [app.snap?.envRequests.length], () => void load());
  const there = $derived(list?.some((v) => v.name === name.trim()));
  async function set() {
    busy = true;
    if (await app.done('env.set', { name: name.trim(), value })) {
      app.toast('ok', `${name.trim()} is set: programs you start from now on have it`);
      delete shown[name.trim()];
      name = value = '';
      await load();
    }
    busy = false;
  }
  async function reveal(v: Var) {
    if (v.name in shown) return void delete shown[v.name];
    const r = await app.run<string>('env.reveal', { name: v.name });
    if (r !== null) shown[v.name] = r;
  }
  async function remove(v: Var) {
    if (asked !== v.name) return void (asked = v.name);
    asked = '';
    if (await app.done('env.remove', { name: v.name })) app.toast('ok', `${v.name} is removed`);
    delete shown[v.name];
    void load();
  }
</script>

<h1>Variables</h1>
<p class="lead">Keys and other values kept in your environment on {app.remote ?? 'this machine'}. An agent that needs one asks for it: you paste it in the box nebula shows, and the agent is told only that it is there.</p>

<div class="table">
  <div class="th mono"><span class="var">Name</span><span class="val">Value</span><span class="act"></span></div>
  {#each list ?? [] as v (v.name)}
    <div class="tr">
      <span class="var mono selectable">{v.name}</span>
      <span class="val mono {v.name in shown ? 'selectable' : 'faint'}">{v.name in shown ? shown[v.name] : `••••••••${v.hint}`}</span>
      <span class="act">
        {#if v.name in shown}<button class="mini" aria-label="Copy the value of {v.name}" title="Copy" onclick={async () => app.toast((await copy(shown[v.name])) ? 'ok' : 'error', 'Copied')}><Icon name="copy" size={12} /></button>{/if}
        <button class="mini" aria-label="{v.name in shown ? 'Hide' : 'Show'} the value of {v.name}" title={v.name in shown ? 'Hide' : 'Show'} onclick={() => reveal(v)}><Icon name={v.name in shown ? 'eye-off' : 'eye'} size={12} /></button>
        <button class="mini" aria-label="Change {v.name}" title="Change" onclick={() => ((name = v.name), (value = ''), box?.focus())}><Icon name="pencil" size={12} /></button>
        <button class="mini" class:sure={asked === v.name} aria-label={asked === v.name ? `Remove ${v.name} for good` : `Remove ${v.name}`} title="Remove" onclick={() => remove(v)} onblur={() => (asked = '')}>{#if asked === v.name}Remove?{:else}<Icon name="trash" size={12} />{/if}</button>
      </span>
    </div>
  {:else}
    <div class="tr faint small">{list ? 'None set from nebula.' : 'Reading…'}</div>
  {/each}
</div>

<h2>{there ? 'Change it' : 'Add one'}</h2>
<form onsubmit={(e) => (e.preventDefault(), name.trim() && value && set())}>
  <input class="mono" bind:value={name} placeholder="HIGGSFIELD_API_KEY" aria-label="Variable name" autocomplete="off" spellcheck="false" />
  <input class="mono" type="password" bind:value bind:this={box} placeholder="Value" aria-label="Variable value" autocomplete="off" />
  <Button variant="primary" type="submit" disabled={!name.trim() || !value || busy}>{there ? 'Replace' : 'Add'}</Button>
</form>
<p class="faint small">New terminals and programs see it, and so do agents that start from now on. Any program you run can read these, an agent with a shell included: they stay out of conversations, not out of reach.</p>

<style>
  .var {
    flex: 1 1 150px;
    min-width: 90px;
    overflow-wrap: anywhere;
  }
  .val {
    flex: 0 1 300px;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .val.selectable {
    white-space: normal;
    overflow-wrap: anywhere;
  }
  .act {
    display: flex;
    justify-content: flex-end;
    gap: 6px;
    flex: none;
    width: 126px;
  }
  .sure {
    border-color: var(--bad);
    color: var(--bad);
  }
  form {
    display: flex;
    align-items: center;
    gap: 8px;
    margin-bottom: 12px;
  }
  form input {
    flex: 1;
    min-width: 0;
    height: 32px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
  }
</style>
