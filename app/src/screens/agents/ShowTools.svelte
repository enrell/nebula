<script lang="ts">
  // The way back to the tools once their panel is hidden, at the end of a conversation's header
  import { fade } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import Icon from '../../components/Icon.svelte';
</script>

{#if !app.panelOpen}
  <button aria-label="Show the tools" title="Show the tools (Ctrl+\)" onclick={() => (app.panelOpen = true)} in:fade={{ duration: 140 }}><Icon name="panel" size={15} /></button>
{/if}

<style>
  button {
    display: grid;
    place-items: center;
    flex: none;
    width: 28px;
    height: 28px;
    margin-right: -4px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  button:hover {
    background: var(--hover);
    color: var(--text);
  }
</style>
