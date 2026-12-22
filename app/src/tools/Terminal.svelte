<script lang="ts">
  // A shell in the workspace, on the machine nebula runs on (over SSH, that machine). Each terminal tab keeps its shell
  // while the panel is open; "New" opens another.
  import { onDestroy, onMount } from 'svelte';
  import { Terminal } from '@xterm/xterm';
  import { FitAddon } from '@xterm/addon-fit';
  import '@xterm/xterm/css/xterm.css';
  import { app } from '../lib/app.svelte';
  import Icon from '../components/Icon.svelte';

  let { dir }: { dir: string } = $props();
  let host: HTMLDivElement | undefined = $state();
  let id = $state<string | null>(null);
  let ended = $state(false);
  let term: Terminal | null = null;
  let fit: FitAddon | null = null;
  let ro: ResizeObserver | null = null;
  const dec = (b64: string) => Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));

  // What is typed goes one write at a time, and what comes meanwhile goes together in the next: calls sent at once may
  // arrive in another order, and "echo" would become "ceho"
  let typed = '';
  let writing = false;
  async function write(data: string) {
    if (!id || ended) return;
    typed += data;
    if (writing) return;
    writing = true;
    while (typed && id && !ended) {
      const chunk = typed;
      typed = '';
      await app.run('term.write', { id, data: chunk });
    }
    typed = '';
    writing = false;
  }

  function css(name: string) {
    return getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  }

  async function start() {
    ended = false;
    term?.reset();
    const r = await app.run<{ id: string }>('term.open', { cols: term?.cols ?? 100, rows: term?.rows ?? 30 });
    if (!r) return;
    id = r.id;
    app.termListeners.set(r.id, (data, exit) => {
      if (data) term?.write(dec(data));
      if (exit) {
        ended = true;
        term?.write('\r\n\x1b[2m[the shell ended]\x1b[0m\r\n');
        app.termListeners.delete(r.id);
      }
    });
  }

  // Appearance: its size and the code font follow the settings at once
  $effect(() => {
    const size = app.look.terminalSize;
    void app.look.codeFont;
    if (!term) return;
    term.options.fontSize = size;
    term.options.fontFamily = css('--font-mono') || 'monospace';
    fit?.fit();
  });

  onMount(() => {
    term = new Terminal({
      fontFamily: css('--font-mono') || 'monospace',
      fontSize: app.look.terminalSize,
      lineHeight: 1.25,
      cursorBlink: true,
      allowProposedApi: false,
      scrollback: 5000,
      theme: { background: css('--bg-1'), foreground: css('--text'), cursor: css('--text'), selectionBackground: '#3a4a7a88' },
    });
    fit = new FitAddon();
    term.loadAddon(fit);
    term.open(host!);
    fit.fit();
    term.onData((d) => void write(d));
    term.onResize(({ cols, rows }) => id && !ended && app.run('term.resize', { id, cols, rows }));
    ro = new ResizeObserver(() => fit?.fit());
    ro.observe(host!);
    void start();
    term.focus();
  });
  onDestroy(() => {
    ro?.disconnect();
    if (id) {
      app.termListeners.delete(id);
      void app.run('term.close', { id });
    }
    term?.dispose();
  });
</script>

<div class="terminal">
  <div class="bar">
    <span class="faint where mono">{app.remote ? `${app.remote}:` : ''}{dir}</span>
    {#if ended}<button onclick={start}><Icon name="refresh" size={13} /> New shell</button>{/if}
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
