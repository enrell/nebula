<script lang="ts">
  // Words from an agent (or about its work) as Markdown, sanitized (lib/markdown.ts)
  import { markdown } from '../lib/markdown';
  let { text, el = $bindable() }: { text: string; el?: HTMLDivElement } = $props();
</script>

<div class="md selectable" bind:this={el}>{@html markdown(text)}</div>

<style>
  .md {
    font-family: var(--font-content);
    line-height: 1.62;
    overflow-wrap: anywhere;
  }
  .md :global(p) {
    margin: 0 0 0.65em;
  }
  .md :global(p:last-child) {
    margin-bottom: 0;
  }
  .md :global(code) {
    font-family: var(--font-mono);
    font-size: 0.9em;
    padding: 0.1em 0.35em;
    border-radius: 4px;
    background: var(--bg-3);
  }
  .md :global(pre) {
    box-shadow: var(--shadow-card);
    margin: 0.5em 0 0.8em;
    padding: 10px 12px;
    border-radius: var(--radius);
    background: var(--raised);
    overflow-x: auto;
  }
  .md :global(pre code) {
    padding: 0;
    background: none;
    font-size: var(--text-code);
    line-height: 1.55;
  }
  .md :global(ul),
  .md :global(ol) {
    margin: 0.2em 0 0.7em;
    padding-left: 1.4em;
  }
  .md :global(li) {
    margin: 0.15em 0;
  }
  .md :global(h1),
  .md :global(h2),
  .md :global(h3) {
    margin: 0.9em 0 0.4em;
    font-size: 1.04em;
    font-weight: 600;
    letter-spacing: -0.01em;
  }
  .md :global(a) {
    color: var(--accent);
  }
  .md :global(table) {
    border-collapse: collapse;
    margin: 0.4em 0 0.8em;
    font-size: 12.5px;
  }
  .md :global(th),
  .md :global(td) {
    border: 1px solid var(--line-2);
    padding: 4px 8px;
    text-align: left;
  }
  .md :global(blockquote) {
    margin: 0.4em 0;
    padding-left: 12px;
    border-left: 2px solid var(--line-3);
    color: var(--text-2);
  }
</style>
