<script lang="ts">
  import { fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import type { Agent, Permission } from '../../lib/types';
  import Button from '../../components/Button.svelte';
  import Icon from '../../components/Icon.svelte';

  let { agent, permission }: { agent: Agent; permission: Permission } = $props();
  let busy = $state(false);
  // commands that change something outside this machine are never allowed for good from here
  const risky = $derived(/\b(push|deploy|publish|release|rm\s+-rf|delete|drop|kubectl|terraform|helm|ssh|scp)\b/i.test((permission.resources ?? []).join(' ')));
  const verb = $derived(['bash', 'shell', 'exec'].includes(permission.action) ? 'wants to run' : `wants to use ${permission.action}`);
  function key(e: KeyboardEvent) {
    const t = e.target as HTMLElement;
    if (busy || t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || e.ctrlKey || e.metaKey || e.altKey) return;
    if (e.key === 'y') (e.preventDefault(), reply('once'));
    else if (e.key === 'n') (e.preventDefault(), reply('reject'));
  }
  async function reply(decision: 'once' | 'always' | 'reject') {
    busy = true;
    await app.run('agent.permission', { session: agent.session, request: permission.id, decision });
    busy = false;
  }
</script>

<svelte:window onkeydown={key} />

<div class="perm" role="alert" transition:fly={{ y: 10, duration: 200, easing: cubicOut }}>
  <div class="text">
    <span class="title"><Icon name="lock" size={14} /> <strong>{agent.letter}</strong> {verb}</span>
    {#if permission.resources?.length}
      <code class="mono selectable">{permission.resources.join('\n')}</code>
    {/if}
    {#if permission.message}<span class="msg selectable">{permission.message}</span>{/if}
  </div>
  <div class="actions">
    <Button size="sm" variant="ghost" kbd="N" disabled={busy} onclick={() => reply('reject')}>Deny</Button>
    {#if !risky && permission.always !== false}<Button size="sm" disabled={busy} onclick={() => reply('always')}>Always allow</Button>{/if}
    <Button size="sm" variant="primary" kbd="Y" disabled={busy} onclick={() => reply('once')}>Allow once</Button>
  </div>
</div>

<style>
  .perm {
    display: flex;
    align-items: flex-end;
    gap: 16px;
    max-width: 800px;
    width: calc(100% - 40px);
    margin: 0 auto 10px;
    padding: 12px 14px;
    border-radius: var(--radius-lg);
    background: var(--needs-bg);
    box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--needs) 32%, transparent);
  }
  .text {
    flex: 1;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .title {
    display: flex;
    align-items: center;
    gap: 7px;
    color: var(--needs);
  }
  .title strong {
    color: var(--text);
    font-weight: 600;
  }
  code {
    display: block;
    padding: 6px 9px;
    border-radius: var(--radius);
    background: var(--bg);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    max-height: 120px;
    overflow: auto;
  }
  .msg {
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .actions {
    display: flex;
    gap: 6px;
  }
</style>
