<script lang="ts">
  // Connects one of opencode's providers, or signs in to a connector: a key with the fields that provider asks for, or
  // the provider's own sign-in in the browser. opencode keeps what comes of it; nebula does not.
  import { onDestroy } from 'svelte';
  import { app } from '../lib/app.svelte';
  import type { ConnectMethod } from '../lib/types';
  import { methodLabel } from '../lib/connect';
  import { copy } from '../lib/export';
  import { openOutside } from '../lib/open';
  import Dialog from './Dialog.svelte';
  import Button from './Button.svelte';
  import Icon from './Icon.svelte';

  // target: what is being connected, by the id of its integration; null when closed
  let { target = $bindable(null), onconnected }: { target: { id: string; name: string; methods: ConnectMethod[] } | null; onconnected?: () => void } = $props();
  let open = $state(false);
  let at = $state(0);
  let key = $state('');
  let answer = $state<Record<string, string>>({});
  let busy = $state(false);
  let error = $state('');
  type Attempt = { attemptID: string; url: string; instructions?: string; mode: 'auto' | 'code' };
  let attempt = $state<Attempt | null>(null);
  let code = $state('');
  let timer: ReturnType<typeof setTimeout> | undefined;

  const usable = $derived((target?.methods ?? []).filter((m) => m.type !== 'env' && m.type !== 'command'));
  const env = $derived((target?.methods ?? []).find((m) => m.type === 'env')?.names ?? []);
  const m = $derived(usable[at]);
  const fields = $derived((m?.form ?? []).filter((f) => !f.hidden));
  $effect(() => {
    if (target && !open) {
      at = 0;
      reset();
      open = true;
    }
  });
  function reset() {
    key = code = error = '';
    answer = {};
    for (const f of fields) if (f.default) answer[f.key] = String(f.default);
  }
  function stop() {
    clearTimeout(timer);
    if (attempt && target) void app.run('providers.signin.cancel', { id: target.id, attempt: attempt.attemptID });
    attempt = null;
  }
  function closed() {
    stop();
    target = null;
  }
  onDestroy(stop);

  function done() {
    app.toast('ok', `${target?.name} is connected`);
    clearTimeout(timer);
    attempt = null;
    open = false;
    onconnected?.();
  }
  /** errors stay in the dialog, beside what was typed */
  async function call<T>(method: string, p: Record<string, unknown>): Promise<T | undefined> {
    busy = true;
    error = '';
    try {
      return await app.call<T>(method, { id: target!.id, ...p });
    } catch (e) {
      error = (e as Error).message || String(e);
      return undefined;
    } finally {
      busy = false;
    }
  }
  const given = () => {
    const a = Object.fromEntries(Object.entries(answer).filter(([, v]) => v.trim()));
    return Object.keys(a).length ? { answer: a } : {};
  };
  async function submit() {
    if (!target || !m || busy) return;
    if (m.type === 'key' && (await call('providers.key', { key, ...given() })) !== undefined) done();
    if (m.type === 'external' && (await call('providers.external', { method: m.id, ...given() })) !== undefined) done();
    if (m.type === 'oauth') {
      const r = await call<Attempt>('providers.signin', { method: m.id, ...given() });
      if (!r) return;
      attempt = r;
      void openOutside(r.url);
      poll();
    }
  }
  async function sendCode() {
    if (attempt && (await call('providers.signin.code', { attempt: attempt.attemptID, code })) !== undefined) poll(0);
  }
  function poll(ms = 1500) {
    clearTimeout(timer);
    timer = setTimeout(async () => {
      const now = attempt;
      if (!now || !target) return;
      try {
        const r = await app.call<{ status: string; message?: string }>('providers.signin.status', { id: target.id, attempt: now.attemptID });
        if (attempt !== now) return;
        if (r.status === 'complete') return done();
        if (r.status === 'failed' || r.status === 'expired') {
          error = r.message || (r.status === 'expired' ? 'The sign-in took too long: start it again' : 'The sign-in failed');
          attempt = null;
          return;
        }
      } catch {
        // asked again below
      }
      poll();
    }, ms);
  }
  const ready = $derived((m?.type !== 'key' || !!key.trim()) && fields.every((f) => !f.required || !!answer[f.key]?.trim()));
</script>

<Dialog bind:open title="Connect {target?.name ?? ''}" width={460} onclose={closed}>
  {#if attempt}
    <p class="lead">Finish the sign-in in your browser. This window notices when you are done.</p>
    {#if attempt.instructions}<p class="how selectable">{attempt.instructions}</p>{/if}
    <div class="url"><span class="mono ellipsis selectable">{attempt.url}</span>
      <button onclick={() => openOutside(attempt!.url)}>Open</button>
      <button onclick={async () => app.toast((await copy(attempt!.url)) ? 'ok' : 'error', 'Address copied')}>Copy</button>
    </div>
    {#if attempt.mode === 'code'}
      <form onsubmit={(e) => (e.preventDefault(), sendCode())}>
        <label for="c-code">Code <span class="faint">or the address the browser ended at</span></label>
        <input id="c-code" class="mono" bind:value={code} autocomplete="off" spellcheck="false" />
        <div class="end"><Button variant="primary" type="submit" disabled={!code.trim() || busy}>Continue</Button></div>
      </form>
    {:else}
      <p class="wait faint"><span class="spin" aria-hidden="true"></span> Waiting for the sign-in…</p>
    {/if}
  {:else if m}
    {#if usable.length > 1}
      <div class="methods" role="radiogroup" aria-label="How to connect">
        {#each usable as x, i (i)}<button type="button" role="radio" aria-checked={i === at} class:on={i === at} onclick={() => ((at = i), reset())}>{methodLabel(x)}</button>{/each}
      </div>
    {/if}
    <form onsubmit={(e) => (e.preventDefault(), submit())}>
      {#if m.type === 'key'}
        <label for="c-key">{m.label || 'API key'}</label>
        <!-- svelte-ignore a11y_autofocus -->
        <input id="c-key" type="password" class="mono" bind:value={key} autocomplete="off" spellcheck="false" autofocus />
      {/if}
      {#each fields as f (f.key)}
        <label for="c-{f.key}">{f.title || f.key}{#if !f.required} <span class="faint">optional</span>{/if}</label>
        {#if f.options?.length}
          <select id="c-{f.key}" bind:value={answer[f.key]}>{#each f.options as o (o.value)}<option value={o.value}>{o.label || o.value}</option>{/each}</select>
        {:else}
          <input id="c-{f.key}" bind:value={answer[f.key]} placeholder={f.placeholder ?? ''} autocomplete="off" spellcheck="false" />
        {/if}
        {#if f.description}<span class="help faint">{f.description}</span>{/if}
      {/each}
      <p class="faint kept">
        {#if m.type === 'oauth'}It opens the provider's page in your browser. opencode keeps the sign-in.
        {:else}opencode keeps it, for every program that uses this opencode.{/if}
        {#if env.length && m.type === 'key'} It also reads <span class="mono">{env[0]}</span> from the environment.{/if}
      </p>
      <div class="end"><Button variant="primary" type="submit" disabled={!ready || busy}>{m.type === 'oauth' ? 'Sign in' : 'Connect'}</Button></div>
    </form>
  {:else if env.length}
    <p class="lead">It takes its key from the environment: set <span class="mono">{env.join(' or ')}</span> in Settings, Variables, and open the workspace again.</p>
  {:else}
    <p class="lead">opencode has no way to connect it from here.</p>
  {/if}
  {#if error}<p class="err selectable" role="alert"><Icon name="alert" size={13} /> {error}</p>{/if}
</Dialog>

<style>
  form {
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  label {
    margin-top: 8px;
    font-weight: 500;
  }
  select {
    height: 32px;
  }
  input {
    height: 32px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
  }
  .lead,
  .how {
    margin: 0 0 12px;
    color: var(--text-2);
    line-height: 1.5;
  }
  .how {
    padding: 10px 12px;
    border-radius: var(--radius);
    background: var(--raised-2);
    color: var(--text);
    font-weight: 500;
    white-space: pre-wrap;
  }
  .help,
  .kept {
    font-size: var(--text-sm);
    line-height: 1.5;
  }
  .kept {
    margin: 8px 0 4px;
  }
  .methods {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
    margin-bottom: 6px;
  }
  .methods button,
  .url button {
    height: 26px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .methods button.on {
    border-color: var(--line-3);
    background: var(--bg-4);
    color: var(--text);
  }
  .url {
    display: flex;
    align-items: center;
    gap: 6px;
  }
  .url .mono {
    flex: 1;
    min-width: 0;
    color: var(--text-3);
  }
  .end {
    display: flex;
    justify-content: flex-end;
    margin-top: 12px;
  }
  .wait {
    display: flex;
    align-items: center;
    gap: 9px;
    margin: 16px 0 4px;
  }
  .spin {
    width: 12px;
    height: 12px;
    border-radius: 50%;
    border: 1.5px solid var(--line-3);
    border-top-color: var(--text-2);
    animation: spin 0.8s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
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
