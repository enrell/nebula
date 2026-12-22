<script lang="ts">
  // Implementing, Checks, Review, You: where a started task is
  import { steps } from '../../lib/board';
  import type { Task } from '../../lib/types';
  let { task, words = false }: { task: Task; words?: boolean } = $props();
  const list = $derived(steps(task));
</script>

<ol class="steps" class:words aria-label="Progress">
  {#each list as s (s.label)}
    <li class={s.state} title="{s.label}{s.state === 'now' ? ': now' : s.state === 'failed' ? ': it stopped here' : s.state === 'stopped' ? ': stopped' : ''}" aria-current={s.state === 'now' ? 'step' : undefined}>
      <span class="bar" aria-hidden="true"></span>
      <span class={words ? 'word' : 'visually-hidden'}>{s.label}</span>
    </li>
  {/each}
</ol>

<style>
  .steps {
    display: flex;
    gap: 3px;
    margin: 0;
    padding: 0;
    list-style: none;
  }
  li {
    flex: 1;
    min-width: 0;
  }
  .bar {
    position: relative;
    display: block;
    height: 3px;
    overflow: hidden;
    border-radius: 2px;
    background: var(--line-2);
    transition: background var(--dur-3) var(--ease);
  }
  .words {
    gap: 6px;
  }
  .word {
    display: block;
    margin-top: 6px;
    color: var(--text-3);
    font-size: var(--text-xs);
  }
  .done .bar {
    background: var(--ok);
  }
  .now .word,
  .done .word {
    color: var(--text-2);
  }
  .now .word {
    color: var(--text);
    font-weight: 500;
  }
  /* what is under way moves */
  .now .bar::after {
    content: '';
    position: absolute;
    inset: 0;
    border-radius: 2px;
    background: linear-gradient(90deg, transparent, var(--text), transparent);
    animation: run 1.6s linear infinite;
  }
  li.now:last-child .bar {
    background: var(--needs);
  }
  li.now:last-child .bar::after {
    display: none;
  }
  .stopped .bar {
    background: var(--needs);
  }
  .failed .bar {
    background: var(--bad);
  }
  .failed .word {
    color: var(--bad);
  }
  @keyframes run {
    from {
      transform: translateX(-100%);
    }
    to {
      transform: translateX(100%);
    }
  }
</style>
