<script lang="ts">
  // The one button: primary, quiet (default) or ghost; with an icon, a label, a shortcut hint
  import type { Snippet } from 'svelte';
  import Icon from './Icon.svelte';
  let {
    variant = 'quiet',
    size = 'md',
    icon,
    kbd,
    disabled = false,
    label,
    onclick,
    type = 'button',
    form,
    children,
    title,
    tone,
  }: {
    variant?: 'primary' | 'cta' | 'quiet' | 'ghost' | 'danger';
    size?: 'sm' | 'md';
    icon?: string;
    kbd?: string;
    disabled?: boolean;
    label?: string;
    onclick?: (e: MouseEvent) => void;
    type?: 'button' | 'submit';
    /** the form a submit button outside it sends */
    form?: string;
    children?: Snippet;
    title?: string;
    tone?: string;
  } = $props();
</script>

<button class="btn {variant} {size}" {type} {form} {disabled} {onclick} aria-label={label} title={title ?? label} style={tone ? `--tone: ${tone}` : ''}>
  {#if icon}<Icon name={icon} size={size === 'sm' ? 14 : 15} />{/if}
  {#if children}<span class="text">{@render children()}</span>{/if}
  {#if kbd}<kbd>{kbd}</kbd>{/if}
</button>

<style>
  .btn {
    display: inline-flex;
    align-items: center;
    justify-content: center;
    gap: 7px;
    height: 28px;
    padding: 0 11px;
    border-radius: var(--radius);
    border: 1px solid transparent;
    font-weight: 500;
    white-space: nowrap;
    transition: background var(--dur-1) var(--ease), border-color var(--dur-1) var(--ease), color var(--dur-1) var(--ease), transform var(--dur-1) var(--ease);
  }
  .btn:active:not(:disabled) {
    transform: translateY(0.5px) scale(0.985);
  }
  .sm {
    height: 26px;
    padding: 0 8px;
    font-size: var(--text-sm);
    gap: 5px;
  }
  .primary {
    --tone: var(--text);
    background: var(--tone);
    color: var(--text-inverse);
  }
  .primary:hover:not(:disabled) {
    background: color-mix(in srgb, var(--tone) 86%, var(--bg));
  }
  /* the one call to action on a screen */
  .cta {
    background: var(--cta);
    color: var(--cta-text);
  }
  .cta:hover:not(:disabled) {
    background: color-mix(in srgb, var(--cta) 88%, var(--lift));
  }
  .cta kbd {
    background: transparent;
    color: inherit;
    border-color: color-mix(in srgb, currentColor 45%, transparent);
  }
  .quiet {
    background: var(--bg);
    border-color: var(--line-2);
    color: var(--text);
  }
  .quiet:hover:not(:disabled) {
    background: var(--bg-3);
    border-color: var(--line-3);
  }
  .ghost {
    background: transparent;
    color: var(--text-2);
  }
  .ghost:hover:not(:disabled) {
    background: var(--bg-3);
    color: var(--text);
  }
  .danger {
    background: var(--bad-bg);
    color: var(--bad);
  }
  .danger:hover:not(:disabled) {
    background: color-mix(in srgb, var(--bad) 22%, transparent);
  }
  .btn:disabled {
    opacity: 0.45;
  }
  .btn kbd {
    margin-right: -3px;
  }
  .primary kbd {
    background: transparent;
    color: inherit;
    border-color: color-mix(in srgb, currentColor 45%, transparent);
  }
  .text {
    display: inline-flex;
  }
</style>
