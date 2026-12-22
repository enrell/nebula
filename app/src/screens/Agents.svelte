<script lang="ts">
  // The middle of the window: the agent in view, one of its subagents, or the start screen
  import { app } from '../lib/app.svelte';
  import Session from './agents/Session.svelte';
  import SubSession from './agents/SubSession.svelte';
  import Home from './Home.svelte';
</script>

<div class="agents">
  {#if app.agent}
    {@const open = app.sub ? app.agent.subagents?.find((s) => s.session === app.sub) : null}
    {#if open}
      {#key open.session}
        <SubSession agent={app.agent} sub={open} />
      {/key}
    {:else}
      {#key app.agent.session}
        <Session agent={app.agent} />
      {/key}
    {/if}
  {:else}
    <Home />
  {/if}
</div>

<style>
  .agents {
    display: grid;
    grid-template-columns: minmax(0, 1fr);
    height: 100%;
  }
</style>
