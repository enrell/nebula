<script lang="ts">
  import { onMount } from 'svelte';
  import { fade } from 'svelte/transition';
  import { app, VIEWS } from './lib/app.svelte';
  import TitleBar from './components/TitleBar.svelte';
  import Toasts from './components/Toasts.svelte';
  import CommandPalette from './components/CommandPalette.svelte';
  import NewAgentDialog from './components/NewAgentDialog.svelte';
  import SettingsDialog from './components/SettingsDialog.svelte';
  import Welcome from './screens/Welcome.svelte';
  import Agents from './screens/Agents.svelte';
  import Case from './screens/Case.svelte';
  import Requests from './screens/Requests.svelte';
  import Tests from './screens/Tests.svelte';
  import Review from './screens/Review.svelte';

  $effect(() => app.syncTitle());

  onMount(() => {
    void app.start();
    const mq = matchMedia('(prefers-color-scheme: dark)');
    const onTheme = () => app.applyTheme();
    mq.addEventListener('change', onTheme);
    return () => mq.removeEventListener('change', onTheme);
  });

  function typing(t: EventTarget | null) {
    const el = t as HTMLElement | null;
    return !!el && (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA' || el.isContentEditable);
  }

  function keys(e: KeyboardEvent) {
    const mod = e.ctrlKey || e.metaKey;
    if (mod && e.key.toLowerCase() === 'k') {
      e.preventDefault();
      app.palette = !app.palette;
      return;
    }
    if (mod && !e.shiftKey && e.key.toLowerCase() === 'j') {
      e.preventDefault();
      app.jumpWaiting();
      return;
    }
    if (mod && e.key === ',') {
      e.preventDefault();
      app.settingsOpen = true;
      return;
    }
    if (!app.ws) return;
    if (mod && !e.shiftKey && !e.altKey && /^[1-5]$/.test(e.key)) {
      e.preventDefault();
      app.view = VIEWS[Number(e.key) - 1].id;
      return;
    }
    if (e.altKey && !mod && /^[1-8]$/.test(e.key)) {
      e.preventDefault();
      app.selectIndex(Number(e.key) - 1);
      return;
    }
    // Ctrl+N: an agent at once, its first message its task; Ctrl+Shift+N: one with a name, goal, model and skills
    if (mod && e.key.toLowerCase() === 'n') {
      e.preventDefault();
      if (e.shiftKey) app.newAgent = true;
      else void app.quickAgent();
      return;
    }
    if (!typing(e.target) && !mod && !e.altKey && e.key === '/') {
      e.preventDefault();
      (document.querySelector('[data-composer]') as HTMLElement | null)?.focus();
    }
  }
</script>

<svelte:window onkeydown={keys} />

<div class="shell">
  <TitleBar />
  <main class="stage">
    {#if app.loading && !app.snap}
      <div class="boot" in:fade={{ duration: 200, delay: 150 }}>
        <span class="spinner" aria-hidden="true"></span>
        <span class="faint">Starting…</span>
      </div>
    {:else if !app.ws}
      <Welcome />
    {:else}
      {#key app.view}
        <div class="view" in:fade={{ duration: 140 }}>
          {#if app.view === 'agents'}<Agents />
          {:else if app.view === 'case'}<Case />
          {:else if app.view === 'requests'}<Requests />
          {:else if app.view === 'tests'}<Tests />
          {:else}<Review />{/if}
        </div>
      {/key}
    {/if}
  </main>
</div>

<CommandPalette />
<NewAgentDialog />
<SettingsDialog />
<Toasts />

<style>
  .shell {
    display: grid;
    grid-template-rows: var(--titlebar) 1fr;
    height: 100%;
  }
  .stage {
    position: relative;
    min-height: 0;
    background: var(--bg-1);
  }
  .view {
    position: absolute;
    inset: 0;
  }
  .boot {
    height: 100%;
    display: flex;
    align-items: center;
    justify-content: center;
    gap: 10px;
  }
  .spinner {
    width: 14px;
    height: 14px;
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
</style>
