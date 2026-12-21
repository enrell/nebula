<script lang="ts">
  // An agent's letter in its color: how the examiner tells agents apart at a glance
  let { letter, color, size = 22, pulse = false }: { letter: string; color: number; size?: number; pulse?: boolean } = $props();
</script>

<span class="badge" class:pulse style="--c: var(--agent-{color % 8}); --s: {size}px" aria-hidden="true">{letter}</span>

<style>
  .badge {
    position: relative;
    display: inline-grid;
    place-items: center;
    flex: none;
    width: var(--s);
    height: var(--s);
    border-radius: calc(var(--s) * 0.3);
    font-family: var(--font-mono);
    font-size: calc(var(--s) * 0.56);
    font-weight: 600;
    color: var(--c);
    background: color-mix(in srgb, var(--c) 20%, transparent);
    box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--c) 28%, transparent);
  }
  .pulse::after {
    content: '';
    position: absolute;
    inset: -3px;
    border-radius: calc(var(--s) * 0.38);
    box-shadow: 0 0 0 1.5px var(--c);
    opacity: 0;
    animation: ring 1.8s var(--ease) infinite;
  }
  @keyframes ring {
    0% {
      opacity: 0.55;
      transform: scale(0.92);
    }
    100% {
      opacity: 0;
      transform: scale(1.18);
    }
  }
</style>
