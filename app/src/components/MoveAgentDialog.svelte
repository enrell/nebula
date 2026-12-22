<script lang="ts">
  // An agent taken to another folder: its session goes there, and that folder becomes the workspace. What it does from
  // then on happens there; other folders it reaches through the shell.
  import { called } from '../lib/format';
  import { app } from '../lib/app.svelte';
  import Dialog from './Dialog.svelte';
  import FolderBrowser from './FolderBrowser.svelte';

  const agent = $derived(app.agents.find((a) => a.session === app.moving) ?? null);
  let open = $state(false);
  $effect(() => {
    open = !!app.moving;
  });
  let busy = $state(false);

  async function to(dir: string) {
    if (!agent || busy) return;
    busy = true;
    const ok = await app.moveAgent(agent.session, dir);
    busy = false;
    if (ok) app.moving = null;
  }
</script>

<Dialog bind:open title="Move {agent ? `${called(agent)}` : 'the agent'} to another folder" width={600} onclose={() => (app.moving = null)}>
  <p class="lead">It carries on there with its whole conversation, and that folder becomes the workspace: its files, its tools and its <span class="mono">AGENTS.md</span>. Other folders it reaches through the shell. {#if app.ws}It leaves <span class="mono">{app.ws.name}</span>.{/if}</p>
  {#if agent?.activity.state === 'working'}
    <p class="warn">It is working: move it when it stops, or stop it first.</p>
  {:else if busy}
    <p class="faint">Moving it and opening the folder…</p>
  {:else}
    <div class="browse"><FolderBrowser onopen={to} action="Move it here" /></div>
  {/if}
</Dialog>

<style>
  .lead {
    margin: 0 0 12px;
    color: var(--text-2);
    font-size: var(--text-sm);
    line-height: 1.5;
  }
  .warn {
    color: var(--needs);
  }
  .browse {
    height: 380px;
    display: flex;
    flex-direction: column;
  }
</style>
