<script lang="ts">
  // A shell in the workspace, on the machine nebula runs on (over SSH, that machine)
  import { app } from '../lib/app.svelte';
  import { shellOf } from '../lib/shells';
  import Icon from '../components/Icon.svelte';
  import { watch } from '../lib/watch.svelte';

  let { dir }: { dir: string } = $props();
  let host: HTMLDivElement | undefined = $state();
  let ended = $state(false);

  $effect(() => {
    if (!host) return;
    const shell = shellOf(dir);
    const box = host;
    shell.changed = () => (ended = shell.ended);
    ended = shell.ended;
    shell.show(box);
    const ro = new ResizeObserver(() => shell.size());
    ro.observe(box);
    return () => {
      ro.disconnect();
      shell.changed = () => {};
      box.replaceChildren();
    };
  });
  // Appearance: its colors, size and font follow the settings at once
  watch(() => [dir, app.look.terminalSize, app.look.codeFont, app.look.background, app.look.foreground, app.settings?.theme], () => {
    const shell = shellOf(dir);
    requestAnimationFrame(() => (shell.look(), shell.size()));
  });
</script>

<div class="terminal">
  <div class="bar">
    <span class="faint where mono">{app.remote ? `${app.remote}:` : ''}{dir}</span>
    {#if ended}<button onclick={() => shellOf(dir).start()}><Icon name="refresh" size={13} /> New shell</button>{/if}
  </div>
  <div class="xterm-host" bind:this={host}></div>
</div>

<style>
  .terminal {
    display: flex;
    flex-direction: column;
    height: 100%;
    background: var(--bg-1);
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 30px;
    padding: 0 12px;
    border-bottom: 1px solid var(--line);
  }
  .where {
    flex: 1;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    font-size: 11px;
  }
  .bar button {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 22px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    font-size: var(--text-sm);
  }
  .xterm-host {
    flex: 1;
    min-height: 0;
    padding: 6px 0 0 10px;
  }
  .xterm-host :global(.xterm) {
    height: 100%;
  }
  .xterm-host :global(.xterm-viewport) {
    background: transparent !important;
  }
</style>
