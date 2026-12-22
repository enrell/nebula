<script lang="ts">
  // Beside a command or subagent the agent has been waiting for: the key that lets it go on by itself. Most end before
  // anyone would want that, so it takes two seconds to show.
</script>

<span class="hint">Ctrl+B to background</span>

<style>
  .hint {
    flex: none;
    margin-left: auto;
    color: var(--text-3);
    font-size: var(--text-xs);
    white-space: nowrap;
    animation: late 0.2s 2s both;
  }
  @keyframes late {
    from {
      opacity: 0;
    }
  }
</style>
