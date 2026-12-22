<script lang="ts">
  // opencode's providers: the connected ones, every other it knows, and the person's own, written into opencode's
  // configuration after they see the change
  import { app } from '../../lib/app.svelte';
  import type { Provider } from '../../lib/types';
  import { methodLabel } from '../../lib/connect';
  import Icon from '../../components/Icon.svelte';
  import Button from '../../components/Button.svelte';
  import ConnectDialog from '../../components/ConnectDialog.svelte';
  import CustomProvider from './CustomProvider.svelte';

  let list = $state<Provider[] | null>(null);
  let file = $state('');
  let error = $state('');
  let q = $state('');
  let target = $state<Provider | null>(null);
  let custom = $state(false);
  let remove = $state('');
  let seq = 0;

  async function load(retries = 3) {
    if (!app.ws) return;
    const n = ++seq;
    try {
      const r = await app.call<{ providers: Provider[]; file: string }>('providers.list');
      if (n !== seq) return;
      [list, file, error] = [r.providers, r.file ?? '', ''];
      // an opencode that just started is still reading them
      if (r.providers.length < 3 && retries) setTimeout(() => n === seq && load(retries - 1), 1500);
    } catch (e) {
      if (n === seq) error = (e as Error).message;
    }
  }
  $effect(() => {
    // the models change when a provider does, here or in another program
    void app.ws?.dir;
    void app.ws?.models.length;
    void load();
  });

  const POPULAR = ['deepseek', 'openai', 'anthropic', 'google', 'xai', 'openrouter', 'moonshotai', 'zai', 'mistral', 'groq', 'github-copilot', 'lmstudio', 'ollama'];
  const on = $derived((list ?? []).filter((p) => p.active || p.connections.length || p.custom).sort((a, b) => a.name.localeCompare(b.name)));
  const off = $derived.by(() => {
    const words = q.toLowerCase().split(/\s+/).filter(Boolean);
    const rest = (list ?? []).filter((p) => !on.includes(p) && p.methods.length);
    if (words.length) return rest.filter((p) => words.every((w) => `${p.name} ${p.id}`.toLowerCase().includes(w))).slice(0, 60);
    const at = (p: Provider) => (POPULAR.indexOf(p.id) + 1 || 99);
    return rest.sort((a, b) => at(a) - at(b) || a.name.localeCompare(b.name)).slice(0, 12);
  });
  const total = $derived((list ?? []).length - on.length);
  const count = (p: Provider) => app.ws?.models.filter((m) => m.providerID === p.id).length ?? 0;

  async function disconnect(p: Provider, credential: string) {
    if (await app.done('providers.disconnect', { credential })) app.toast('ok', `${p.name} is disconnected`);
    void load();
  }
</script>

<h1>Providers</h1>
<p class="lead">Who serves opencode's models. A key you give here is kept by opencode on {app.remote ?? 'this machine'}, and works in every program that uses it. Claude's models come from Claude Code, not from here.</p>

{#if !app.ws}
  <p class="faint">Open a workspace: its opencode lists the providers.</p>
{:else if error}
  <p class="faint">{error} <button class="mini wide again" onclick={() => load()}>Try again</button></p>
{:else if !list}
  <div class="table" aria-hidden="true">{#each [1, 2, 3] as i (i)}<div class="tr"><span class="skel" style="width: {90 + i * 40}px"></span></div>{/each}</div>
{:else}
  <h2>Connected</h2>
  <div class="table">
    {#each on as p (p.id)}
      <div class="tr">
        <span class="grow">
          <span class="tname">{p.name}{#if p.custom}<span class="cat">yours</span>{/if}</span>
          <span class="faint small">{count(p)} {count(p) === 1 ? 'model' : 'models'}{#each p.connections as c, i (i)} · {c.type === 'env' ? `from ${c.name ?? 'the environment'}` : 'connected'}{/each}</span>
        </span>
        <span class="acts">
          {#if p.custom}<button class="mini wide" onclick={() => (remove = p.id)}>Remove</button>{/if}
          {#each p.connections.filter((c) => c.type === 'credential' && c.id) as c (c.id)}<button class="mini wide" onclick={() => disconnect(p, c.id!)}>Disconnect</button>{/each}
          {#if p.methods.some((m) => m.type !== 'env') && !p.connections.some((c) => c.type === 'credential')}<button class="mini wide" onclick={() => (target = p)}>Add a key</button>{/if}
        </span>
      </div>
    {:else}
      <div class="tr faint small">None yet.</div>
    {/each}
  </div>

  <h2>Add one</h2>
  <label class="find"><Icon name="search" size={13} /><span class="visually-hidden">Search providers</span><input bind:value={q} placeholder="Search {total} providers" spellcheck="false" /></label>
  <div class="grid">
    {#each off as p (p.id)}
      <button class="card" onclick={() => (target = p)}>
        <span class="tname">{p.name}</span>
        <span class="faint small ellipsis">{[...new Set(p.methods.filter((m) => m.type !== 'env' && m.type !== 'command').map(methodLabel))].join(', ') || 'From the environment'}</span>
      </button>
    {/each}
    <button class="card own" onclick={() => (custom = true)}>
      <span class="tname"><Icon name="plus" size={13} /> Your own</span>
      <span class="faint small ellipsis">A server with an OpenAI or Anthropic API</span>
    </button>
  </div>
  {#if !q && total > off.length}<p class="faint small">Search to see the other {total - off.length}.</p>{/if}
{/if}

<ConnectDialog bind:target onconnected={() => load()} />
<CustomProvider bind:open={custom} bind:remove {file} onsaved={() => load()} />

<style>
  .again {
    display: inline-block;
    margin-left: 8px;
  }
  .acts {
    display: flex;
    gap: 6px;
  }
  .find {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 34px;
    margin-bottom: 10px;
    padding: 0 10px;
    border-radius: var(--radius);
    background: var(--raised);
    color: var(--text-3);
  }
  .find input {
    flex: 1;
    min-width: 0;
    border: 0;
    outline: none;
    background: transparent;
    color: var(--text);
  }
  .find input:focus-visible {
    box-shadow: none;
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(210px, 1fr));
    gap: 8px;
  }
  .card {
    display: flex;
    flex-direction: column;
    gap: 3px;
    padding: 11px 13px;
    border: 1px solid var(--line);
    border-radius: var(--radius);
    background: var(--bg-2);
    text-align: left;
    transition: border-color var(--dur-1) var(--ease), background var(--dur-1) var(--ease);
  }
  .card:hover {
    border-color: var(--line-3);
    background: var(--raised-2);
  }
  .card.own {
    border-style: dashed;
    background: transparent;
  }
  .skel {
    height: 12px;
    border-radius: 3px;
    background: var(--bg-4);
    animation: pulse 1.2s ease-in-out infinite alternate;
  }
  @keyframes pulse {
    to {
      opacity: 0.45;
    }
  }
</style>
