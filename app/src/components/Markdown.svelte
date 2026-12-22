<script lang="ts">
  // Words from an agent (or about its work) as Markdown, sanitized (lib/markdown.ts)
  import { copies, markdown } from '../lib/markdown';
  let { text, el = $bindable() }: { text: string; el?: HTMLDivElement } = $props();
</script>

<div class="md selectable" bind:this={el} use:copies>{@html markdown(text)}</div>
