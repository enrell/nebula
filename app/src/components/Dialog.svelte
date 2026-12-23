<script lang="ts">
  // A modal dialog: focus moves in and back, Escape closes it, the page behind is dimmed and inert
  import type { Snippet } from 'svelte';
  import { fade, scale } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  // onclose: told when the dialog closes itself (Escape, the close button, the scrim)
  let { open = $bindable(false), title, width = 520, children, footer, onclose }: { open?: boolean; title: string; width?: number; children: Snippet; footer?: Snippet; onclose?: () => void } = $props();
  let box: HTMLDivElement | undefined = $state();
  let before: Element | null = null;

  $effect(() => {
    if (open) {
      before = document.activeElement;
      // the field marked autofocus, else the first field, else the first button (never the close button first), else the
      // dialog itself, so that the keys are its own
      queueMicrotask(() => {
        const pick = (sel: string) => box?.querySelector(sel) as HTMLElement | null;
        (pick('[autofocus]') ?? pick('.body input, .body textarea, .body select') ?? pick('.body button') ?? box)?.focus();
      });
    } else {
      if (before instanceof HTMLElement) before.focus();
      onclose?.();
    }
  });

  function key(e: KeyboardEvent) {
    if (e.key === 'Escape') {
      e.preventDefault();
      e.stopPropagation();
      open = false;
    }
    if (e.key === 'Tab' && box) {
      const f = [...box.querySelectorAll<HTMLElement>('button, input, textarea, select, [tabindex]:not([tabindex="-1"])')].filter((x) => !x.hasAttribute('disabled'));
      if (!f.length) return;
      const first = f[0], last = f[f.length - 1];
      if (e.shiftKey && (document.activeElement === first || document.activeElement === box)) {
        e.preventDefault();
        last.focus();
      } else if (!e.shiftKey && document.activeElement === last) {
        e.preventDefault();
        first.focus();
      }
    }
  }
</script>

{#if open}
  <div class="scrim" transition:fade={{ duration: 140 }} onclick={() => (open = false)} role="presentation"></div>
  <div class="wrap" role="presentation">
    <div
      class="dialog"
      bind:this={box}
      role="dialog"
      aria-modal="true"
      aria-label={title}
      tabindex="-1"
      style="width: min({width}px, calc(100vw - 32px))"
      onkeydown={key}
      transition:scale={{ start: 0.97, duration: 170, easing: cubicOut, opacity: 0 }}
    >
      <header>
        <h2>{title}</h2>
        <button class="close" aria-label="Close" onclick={() => (open = false)}>
          <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="round" aria-hidden="true"><path d="M6 6l12 12M18 6L6 18" /></svg>
        </button>
      </header>
      <div class="body scroll">{@render children()}</div>
      {#if footer}<footer data-act>{@render footer()}</footer>{/if}
    </div>
  </div>
{/if}

<style>
  .scrim {
    position: fixed;
    inset: 0;
    background: var(--scrim);
    backdrop-filter: blur(2px);
    z-index: 50;
  }
  .wrap {
    position: fixed;
    inset: 0;
    display: grid;
    place-items: start center;
    padding-top: 12vh;
    z-index: 51;
    pointer-events: none;
  }
  .dialog {
    pointer-events: auto;
    display: flex;
    flex-direction: column;
    max-height: 76vh;
    background: var(--bg-1);
    border-radius: var(--radius-xl);
    box-shadow: var(--shadow-pop);
  }
  header {
    display: flex;
    align-items: center;
    padding: var(--space-4) var(--space-5) var(--space-2);
  }
  h2 {
    margin: 0;
    font-size: var(--text-lg);
    font-weight: 600;
    letter-spacing: -0.01em;
  }
  .close {
    margin-left: auto;
    display: grid;
    place-items: center;
    width: 28px;
    height: 28px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .close:hover {
    background: var(--bg-3);
    color: var(--text);
  }
  .body {
    padding: var(--space-2) var(--space-5) var(--space-4);
  }
  footer {
    display: flex;
    justify-content: flex-end;
    gap: var(--space-2);
    padding: var(--space-3) var(--space-5) var(--space-4);
    border-top: 1px solid var(--line);
  }
</style>
