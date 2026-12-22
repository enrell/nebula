<script lang="ts">
  // An agent needs a key: its name, why, and a box to paste it. It stands over the page without taking the focus, so
  // what is being typed elsewhere does not end up in it. The value goes to the person's environment, never to the agent.
  import { called } from '../lib/format';
  import { fly } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { openOutside } from '../lib/open';
  import Icon from './Icon.svelte';
  import Button from './Button.svelte';

  const all = $derived(app.snap?.envRequests ?? []);
  const r = $derived(all[0]);
  let value = $state('');
  let seen = $state(false);
  let busy = $state(false);
  const id = $derived(r?.id);
  $effect(() => {
    void id;
    value = '';
    seen = false;
  });
  async function answer(v?: string) {
    if (!r || busy) return;
    busy = true;
    const { name, letter } = r;
    const ok = await app.done('env.answer', { id: r.id, ...(v ? { value: v } : {}) });
    busy = false;
    if (ok && v) app.toast('ok', `${name} is saved, and ${letter} knows it can use it`);
  }
</script>

{#if r}
  {#key r.id}
    <form
      class="ask"
      aria-label="{r.agent} asks for {r.name}"
      in:fly={{ y: -14, duration: 220, easing: cubicOut }}
      out:fly={{ y: -10, duration: 140 }}
      onsubmit={(e) => (e.preventDefault(), value.trim() && answer(value))}
    >
      <header>
        <span class="ic"><Icon name="key" size={15} /></span>
        <span class="who"><b>{called({ letter: r.letter, name: r.agent })}</b> needs a key{#if all.length > 1}<span class="faint"> · 1 of {all.length}</span>{/if}</span>
        <button type="button" class="x" aria-label="Close without giving it" title="Close: the agent goes on without it" onclick={() => answer()}><Icon name="x" size={14} /></button>
      </header>
      <div class="name mono selectable">{r.name}</div>
      <p class="reason selectable">{r.reason}</p>
      {#if r.link}<button type="button" class="link" onclick={() => openOutside(r.link)} title={r.link}><Icon name="link" size={12} /> {r.link.replace('https://', '')}</button>{/if}
      <div class="box">
        <input type={seen ? 'text' : 'password'} class="mono" bind:value placeholder="Paste the value" aria-label="Value of {r.name}" autocomplete="off" spellcheck="false" onkeydown={(e) => e.key === 'Escape' && (e.stopPropagation(), answer())} />
        <button type="button" class="x" aria-label={seen ? 'Hide the value' : 'Show the value'} onclick={() => (seen = !seen)}><Icon name={seen ? 'eye-off' : 'eye'} size={14} /></button>
      </div>
      <footer data-act>
        <span class="faint">Saved in your environment{app.remote ? ` on ${app.remote}` : ''}. The agent is told it is there, not what it is.</span>
        <Button variant="primary" type="submit" disabled={!value.trim() || busy}>Save</Button>
      </footer>
    </form>
  {/key}
{/if}

<style>
  .ask {
    position: fixed;
    top: 18px;
    left: 50%;
    z-index: 70;
    width: min(460px, calc(100vw - 32px));
    margin-left: calc(min(460px, 100vw - 32px) / -2);
    padding: 14px 16px 14px;
    border-radius: var(--radius-xl);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
  }
  header {
    display: flex;
    align-items: center;
    gap: 9px;
  }
  .ic {
    display: grid;
    color: var(--warn);
  }
  .who {
    flex: 1;
    min-width: 0;
  }
  .who b {
    font-weight: 600;
  }
  .x {
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .x:hover {
    background: var(--hover);
    color: var(--text);
  }
  .name {
    margin-top: 10px;
    font-size: 14px;
    font-weight: 600;
    overflow-wrap: anywhere;
  }
  .reason {
    margin: 4px 0 0;
    color: var(--text-2);
    line-height: 1.5;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
  }
  .link {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    max-width: 100%;
    margin-top: 8px;
    padding: 0;
    border: 0;
    background: none;
    color: var(--accent);
    font-size: var(--text-sm);
  }
  .link:hover {
    text-decoration: underline;
  }
  .box {
    display: flex;
    align-items: center;
    height: 34px;
    margin-top: 12px;
    padding-right: 4px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
  }
  .box:focus-within {
    border-color: var(--line-3);
  }
  .box input {
    flex: 1;
    min-width: 0;
    height: 100%;
    padding: 0 10px;
    border: 0;
    outline: none;
    background: transparent;
  }
  .box input:focus-visible {
    box-shadow: none;
  }
  footer {
    display: flex;
    align-items: center;
    gap: 16px;
    margin-top: 12px;
    font-size: var(--text-sm);
    line-height: 1.45;
  }
  footer span {
    flex: 1;
  }
</style>
