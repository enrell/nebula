<script lang="ts">
  // One field of a catalog entry, drawn for what it is: a JWT decoded, a secret masked, a state as a pill
  import { decodeJwt, fieldText, mask, until } from '../lib/format';
  import Icon from './Icon.svelte';

  let { name, value, secret = false, inline = false }: { name: string; value: unknown; secret?: boolean; inline?: boolean } = $props();
  const text = $derived(fieldText(value));
  const jwt = $derived(typeof value === 'string' ? decodeJwt(value) : null);
  let reveal = $state(false);
  let copied = $state(false);
  const stateTone: Record<string, string> = {
    confirmed: 'ok', reproduced: 'ok', understood: 'ok', ok: 'ok', done: 'ok', active: 'ok',
    open: 'warn', identified: 'warn', trying: 'warn', pending: 'warn',
    rejected: 'muted', expired: 'bad', failed: 'bad', blocked: 'bad',
  };
  const isState = $derived(name === 'state' || name === 'status');
  // an HTTP status: 2xx ok, 3xx info, 4xx warn, 5xx bad, the same tones as the Requests table
  const http = $derived(name === 'status' && /^[1-5]\d\d$/.test(text.trim()) ? Number(text) : null);
  const httpTone = $derived(http === null ? '' : http >= 500 ? 'bad' : http >= 400 ? 'warn' : http >= 300 ? 'info' : 'ok');

  async function copy() {
    await navigator.clipboard.writeText(text);
    copied = true;
    setTimeout(() => (copied = false), 1200);
  }
</script>

{#if jwt && inline}
  <span class="line">
    <span class="tag">JWT</span>
    <span class="mono val ellipsis">{mask(text)}</span>
    {#if jwt.payload.sub}<span class="claim faint">sub <span class="mono">{fieldText(jwt.payload.sub)}</span></span>{/if}
  </span>
{:else if jwt}
  <div class="jwt">
    <div class="line">
      <span class="mono val">{reveal ? text : mask(text)}</span>
      <button class="mini" onclick={() => (reveal = !reveal)} aria-label={reveal ? 'Hide' : 'Show'}><Icon name={reveal ? 'eye-off' : 'eye'} size={13} /></button>
      <button class="mini" onclick={copy} aria-label="Copy"><Icon name={copied ? 'check' : 'copy'} size={13} /></button>
    </div>
    <div class="claims">
      <span class="tag">JWT · {String(jwt.header.alg ?? '?')}</span>
      {#if jwt.expires}<span class="tag" class:bad={jwt.expires < Date.now()}>{jwt.expires < Date.now() ? 'expired' : 'expires'} {until(jwt.expires).replace(/^expired /, '')}</span>{/if}
      {#each Object.entries(jwt.payload).filter(([k]) => !['exp', 'iat', 'nbf'].includes(k)).slice(0, 8) as [k, v] (k)}
        <span class="claim"><span class="faint">{k}</span> <span class="mono">{fieldText(v)}</span></span>
      {/each}
    </div>
  </div>
{:else if secret && text && inline}
  <span class="mono val ellipsis">{mask(text)}</span>
{:else if secret && text}
  <span class="line">
    <span class="mono val">{reveal ? text : mask(text)}</span>
    <button class="mini" onclick={() => (reveal = !reveal)} aria-label={reveal ? 'Hide' : 'Show'}><Icon name={reveal ? 'eye-off' : 'eye'} size={13} /></button>
    <button class="mini" onclick={copy} aria-label="Copy"><Icon name={copied ? 'check' : 'copy'} size={13} /></button>
  </span>
{:else if http !== null}
  <span class="pill mono t-{httpTone}">{text}</span>
{:else if isState}
  <span class="pill t-{stateTone[text.toLowerCase()] ?? 'muted'}">{text}</span>
{:else if typeof value === 'object' && value !== null}
  <span class="mono val wrap">{text}</span>
{:else}
  <span class="val wrap">{text}</span>
{/if}

<style>
  .line {
    display: inline-flex;
    align-items: center;
    gap: 4px;
    max-width: 100%;
    min-width: 0;
  }
  .val {
    min-width: 0;
    overflow-wrap: anywhere;
  }
  .ellipsis {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    overflow-wrap: normal;
  }
  .wrap {
    white-space: pre-wrap;
  }
  .mini {
    display: grid;
    place-items: center;
    width: 22px;
    height: 22px;
    flex: none;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .mini:hover {
    background: var(--bg-4);
    color: var(--text);
  }
  .jwt {
    display: flex;
    flex-direction: column;
    gap: 6px;
    min-width: 0;
  }
  .claims {
    display: flex;
    flex-wrap: wrap;
    gap: 4px 10px;
    font-size: var(--text-sm);
  }
  .tag {
    font-size: 10.5px;
    font-weight: 600;
    padding: 1px 6px;
    border-radius: var(--radius);
    color: var(--accent);
    background: var(--accent-bg);
  }
  .tag.bad {
    color: var(--bad);
    background: var(--bad-bg);
  }
  .claim .mono {
    font-size: 11.5px;
  }
  .pill {
    display: inline-block;
    padding: 0 7px;
    border-radius: var(--radius);
    font-size: 11px;
    font-weight: 600;
    line-height: 18px;
  }
  .t-ok {
    color: var(--ok);
    background: var(--ok-bg);
  }
  .t-warn {
    color: var(--warn);
    background: var(--warn-bg);
  }
  .t-bad {
    color: var(--bad);
    background: var(--bad-bg);
  }
  .t-info {
    color: var(--accent);
    background: color-mix(in srgb, var(--accent) 14%, transparent);
  }
  .t-muted {
    color: var(--text-2);
    background: var(--bg-4);
  }
</style>
