<script lang="ts">
  import { onMount } from 'svelte';
  import { fade } from './lib/motion';
  import { MODE_INFO } from './lib/modes';
  import { app } from './lib/app.svelte';
  import { keepShells, place } from './lib/shells';
  import Nav from './components/shell/Nav.svelte';
  import Panel from './components/shell/Panel.svelte';
  import EnvRequest from './components/EnvRequest.svelte';
  import Viewer from './components/media/Viewer.svelte';
  import Toasts from './components/Toasts.svelte';
  import CommandPalette from './components/CommandPalette.svelte';
  import NewAgentDialog from './components/NewAgentDialog.svelte';
  import Settings from './screens/Settings.svelte';
  import NewInvestigation from './components/NewInvestigation.svelte';
  import ResumeDialog from './components/ResumeDialog.svelte';
  import MoveAgentDialog from './components/MoveAgentDialog.svelte';
  import Home from './screens/Home.svelte';
  import Agents from './screens/Agents.svelte';
  import Automations from './screens/Automations.svelte';
  import CodeReview from './screens/CodeReview.svelte';
  import Board from './screens/Board.svelte';

  $effect(() => app.syncTitle());
  $effect(() => keepShells(app.projects.map((p) => place(p.dir))));

  onMount(() => {
    void app.start();
    const mq = matchMedia('(prefers-color-scheme: dark)');
    const onTheme = () => app.applyTheme();
    mq.addEventListener('change', onTheme);
    // under this the agent and the panel do not fit side by side
    const small = matchMedia('(max-width: 820px)');
    const onSmall = () => ((app.tight = small.matches), (app.panelOpen = small.matches ? false : app.panelOpen));
    onSmall();
    small.addEventListener('change', onSmall);
    return () => (mq.removeEventListener('change', onTheme), small.removeEventListener('change', onSmall));
  });

  function typing(t: EventTarget | null) {
    const el = t as HTMLElement | null;
    return !!el && (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA' || el.isContentEditable);
  }

  // text cut short by its place says itself whole under the pointer, unless something around it already does
  function whole(e: PointerEvent) {
    const el = (e.target as Element | null)?.closest?.<HTMLElement>('.ellipsis');
    if (!el || (el.title && !('whole' in el.dataset))) return;
    const text = el.scrollWidth > el.clientWidth + 1 && !el.parentElement?.closest('[title]:not([title=""])') ? (el.textContent ?? '').replace(/\s+/g, ' ').trim() : '';
    if (text === el.title) return;
    if (text) (el.title = text), (el.dataset.whole = '');
    else el.removeAttribute('title'), delete el.dataset.whole;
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
    // the window's zoom, for reading from further away
    if (mod && !e.altKey && (e.key === '=' || e.key === '+')) {
      e.preventDefault();
      app.setZoom(app.zoom + 0.1);
      return;
    }
    if (mod && !e.altKey && (e.key === '-' || e.key === '_')) {
      e.preventDefault();
      app.setZoom(app.zoom - 0.1);
      return;
    }
    if (mod && !e.altKey && e.key === '0') {
      e.preventDefault();
      app.setZoom(1);
      return;
    }
    if (mod && e.key === ',') {
      e.preventDefault();
      app.openSettings();
      return;
    }
    // the tools' own keys: Ctrl+P files, Ctrl+` terminal, Ctrl+Shift+B browser, Ctrl+Alt+S side chat
    if (app.ws && mod && !e.altKey && !e.shiftKey && e.key.toLowerCase() === 'p') {
      e.preventDefault();
      app.view = 'agents';
      app.openTool('files');
      app.focusFinder = true;
      return;
    }
    if (app.ws && mod && e.key === '`') {
      e.preventDefault();
      app.view = 'agents';
      app.toggleTool('terminal');
      return;
    }
    if (app.ws && mod && e.shiftKey && e.key.toLowerCase() === 'b') {
      e.preventDefault();
      app.view = 'agents';
      app.toggleTool('browser');
      return;
    }
    if (app.ws && mod && e.altKey && e.key.toLowerCase() === 's') {
      e.preventDefault();
      app.view = 'agents';
      app.toggleTool('chat');
      return;
    }
    if (mod && e.key === '\\') {
      e.preventDefault();
      app.panelOpen = !app.panelOpen;
      return;
    }
    // the kinds of work, by the digit's place: Shift changes what the key types
    if (mod && e.shiftKey && !e.altKey && /^Digit[1-4]$/.test(e.code)) {
      e.preventDefault();
      void app.setMode(MODE_INFO[Number(e.code.slice(5)) - 1].id);
      return;
    }
    if (!app.ws) return;
    if (mod && !e.shiftKey && !e.altKey && /^[1-5]$/.test(e.key)) {
      e.preventDefault();
      const k = app.info.keys[Number(e.key) - 1];
      if (k === 'agents') app.view = 'agents';
      else if (k === 'board') app.openTask(null);
      else (app.view = 'agents'), app.toggleTool(k);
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
      else app.showHome();
      return;
    }
    if (!typing(e.target) && !mod && !e.altKey && e.key === '/') {
      e.preventDefault();
      (document.querySelector('[data-composer]') as HTMLElement | null)?.focus();
    }
  }
</script>

<!-- capture: the window's shortcuts work in the terminal too, as in an editor -->
<svelte:window onkeydowncapture={keys} onpointerover={whole} />

<div class="shell" class:with-panel={!!app.ws && !!app.agent && app.panelOpen && app.view === 'agents'} class:tight={app.tight} class:expanded={app.panel.expanded} inert={app.settingsPage}>
  <Nav />
  <main class="stage">
    {#if app.loading && !app.snap}
      <div class="boot" in:fade={{ duration: 200, delay: 150 }}>
        <span class="spinner" aria-hidden="true"></span>
        <span class="faint">Starting…</span>
      </div>
    {:else if app.view === 'automations'}
      <div class="view" in:fade={{ duration: 140 }}><Automations /></div>
    {:else if app.view === 'codereview'}
      <div class="view" in:fade={{ duration: 140 }}><CodeReview /></div>
    {:else if !app.ws}
      <Home />
    {:else if app.view === 'board'}
      <div class="view" in:fade={{ duration: 140 }}><Board /></div>
    {:else}
      <div class="view" in:fade={{ duration: 140 }}><Agents /></div>
    {/if}
  </main>
  {#if app.ws && app.agent && app.panelOpen && app.view === 'agents'}<Panel />{/if}
</div>

<CommandPalette />
<NewAgentDialog />
{#if app.settingsPage}<Settings />{/if}
<NewInvestigation />
<ResumeDialog />
<MoveAgentDialog />
<EnvRequest />
<Viewer />
<Toasts />

<style>
  .shell {
    display: grid;
    grid-template-columns: var(--nav) minmax(0, 1fr);
    height: 100%;
  }
  .shell.with-panel {
    grid-template-columns: var(--nav) minmax(420px, 1fr) minmax(340px, var(--panel));
  }
  /* zoomed in, or a small window: the two share what there is; smaller still, one at a time */
  @media (max-width: 1010px) {
    .shell.with-panel {
      grid-template-columns: var(--nav) minmax(0, 1fr) minmax(0, 0.9fr);
    }
  }
  /* by its mark, not by a width here: styles would hide the agent a moment before the panel closes, and take the focus
     from who is writing to it */
  .shell.with-panel.tight {
    grid-template-columns: var(--nav) 0 minmax(0, 1fr);
  }
  .shell.with-panel.tight .stage {
    visibility: hidden;
  }
  /* a tool that takes the whole window: the agent steps aside */
  .shell.with-panel.expanded {
    grid-template-columns: var(--nav) 0 minmax(0, 1fr);
  }
  .shell.with-panel.expanded .stage {
    visibility: hidden;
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
