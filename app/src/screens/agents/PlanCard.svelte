<script lang="ts">
  // The plan an agent made before it changes anything: read it, then let it start, or say what to change
  import { fly } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { markdown } from '../../lib/markdown';
  import type { Agent, Permission } from '../../lib/types';
  import Button from '../../components/Button.svelte';
  import Icon from '../../components/Icon.svelte';

  let { agent, permission }: { agent: Agent; permission: Permission } = $props();
  const changes = $derived(app.drafts[permission.id] ?? '');
  let busy = $state(false);

  async function reply(ok: boolean) {
    busy = true;
    await app.run('agent.permission', { session: agent.session, request: permission.id, decision: ok ? 'once' : 'reject', message: changes.trim() ? `The user wants the plan changed: ${changes.trim()}` : 'The user did not approve the plan. Ask what to change.' });
    busy = false;
  }
</script>

<div class="plan" data-act role="group" aria-label="{agent.name}'s plan" transition:fly={{ y: 10, duration: 200, easing: cubicOut }}>
  <div class="head"><Icon name="note" size={14} /> <span><strong>{agent.name}</strong> has a plan</span></div>
  <div class="text scroll selectable">{@html markdown(permission.plan || 'The plan is in its last message.')}</div>
  <form class="foot" onsubmit={(e) => (e.preventDefault(), reply(!changes.trim()))}>
    <input bind:value={() => changes, (v) => (app.drafts[permission.id] = v)} placeholder="What to change, if anything" aria-label="What to change in the plan" disabled={busy} />
    {#if changes.trim()}<Button size="sm" variant="primary" type="submit" disabled={busy}>Ask for changes</Button>
    {:else}
      <Button size="sm" variant="ghost" disabled={busy} onclick={() => reply(false)}>Not this</Button>
      <Button size="sm" variant="primary" type="submit" disabled={busy}>Start the work</Button>
    {/if}
  </form>
</div>

<style>
  .plan {
    max-width: 768px;
    width: calc(100% - 24px);
    margin: 0 auto 8px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: inset 0 0 0 1px var(--line-3);
    overflow: hidden;
  }
  .head {
    display: flex;
    align-items: center;
    gap: 7px;
    padding: 12px 14px 0;
    color: var(--needs);
    font-size: var(--text-sm);
  }
  .head strong {
    font-weight: 500;
  }
  .text {
    max-height: 44vh;
    padding: 4px 14px;
    line-height: 1.55;
  }
  .text :global(:is(h1, h2, h3)) {
    margin: 12px 0 4px;
    font-size: var(--text-md);
    font-weight: 600;
  }
  .text :global(:is(ul, ol)) {
    margin: 4px 0;
    padding-left: 20px;
  }
  .foot {
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 10px 14px 12px;
    border-top: 1px solid var(--line);
  }
  input {
    flex: 1;
    min-width: 0;
    height: 28px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    outline: none;
  }
  input:focus {
    border-color: var(--line-3);
  }
</style>
