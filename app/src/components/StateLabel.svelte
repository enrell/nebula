<script lang="ts">
  // An agent's state as a dot and a word, the same everywhere: Working, Needs you, Done, Stopped, Error
  import type { Activity } from '../lib/types';
  import { ago } from '../lib/format';
  // `open`: attempts the agent left open when its turn ended; an agent with some is paused, not done
  let { activity, now = Date.now(), compact = false, open = 0 }: { activity: Activity; now?: number; compact?: boolean; open?: number } = $props();
  const word = $derived.by(() => {
    switch (activity.state) {
      case 'working':
        return 'Working';
      case 'waiting':
        return activity.permission ? 'Needs you' : activity.question ? 'Asked you' : 'Needs you';
      case 'stopped':
        return 'Stopped';
      case 'error':
        return 'Error';
      default:
        return activity.steps ? (open ? `Paused · ${open} open` : 'Done') : 'Idle';
    }
  });
</script>

<span class="state s-{activity.state}" title={activity.error ?? ''}>
  <span class="dot" aria-hidden="true"></span>
  <span class="word">{word}</span>
  {#if !compact}<span class="since">{ago(activity.since, now)}</span>{/if}
</span>

<style>
  .state {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    font-size: var(--text-sm);
    color: var(--text-2);
    white-space: nowrap;
  }
  .dot {
    position: relative;
    width: 7px;
    height: 7px;
    border-radius: 50%;
    background: var(--text-3);
    flex: none;
  }
  .since {
    color: var(--text-3);
  }
  .since::before {
    content: '·';
    margin-right: 6px;
  }
  .s-working .dot {
    background: var(--accent);
    animation: breathe 1.4s ease-in-out infinite;
  }
  .s-waiting {
    gap: 8px;
    color: var(--needs);
    font-weight: 500;
  }
  .s-waiting .dot {
    background: var(--needs);
  }
  .s-waiting .dot::after {
    content: '';
    position: absolute;
    inset: -3px;
    border-radius: 50%;
    border: 1.5px solid var(--needs);
    animation: ping 1.6s var(--ease) infinite;
  }
  .s-error {
    color: var(--bad);
  }
  .s-error .dot {
    background: var(--bad);
  }
  .s-stopped .dot {
    background: transparent;
    box-shadow: inset 0 0 0 1.5px var(--text-3);
  }
  @keyframes breathe {
    50% {
      opacity: 0.35;
      transform: scale(0.8);
    }
  }
  @keyframes ping {
    0% {
      opacity: 0.7;
      transform: scale(0.6);
    }
    100% {
      opacity: 0;
      transform: scale(1.35);
    }
  }
</style>
