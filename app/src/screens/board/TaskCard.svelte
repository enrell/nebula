<script lang="ts">
  import { app } from '../../lib/app.svelte';
  import { active, agentAt, kindOf, stageWord } from '../../lib/board';
  import { ago } from '../../lib/format';
  import type { Task } from '../../lib/types';
  import Icon from '../../components/Icon.svelte';
  import Steps from './Steps.svelte';
  let { task, now }: { task: Task; now: number } = $props();

  const agent = $derived(agentAt(task, app.ws?.agents ?? []));
  const asks = $derived(agent?.activity.state === 'waiting');
  const planning = $derived(task.stage === 'draft' && agent?.activity.state === 'working');
  const started = $derived(active(task.stage) || task.stage === 'yours' || task.stage === 'blocked');
  const rounds = $derived(app.settings?.board.rounds ?? 3);
  const tone = $derived(task.stage === 'blocked' ? 'bad' : asks || task.stage === 'yours' || (task.paused && active(task.stage)) ? 'needs' : '');
  // what its agent said last, while it works
  const doing = $derived.by(() => {
    if (asks) return agent?.activity.permission ? 'Its agent wants your permission' : 'Its agent asked you something';
    if (planning) return 'Being planned';
    const live = agent?.live?.[agent.live.length - 1];
    if (task.stage === 'implementing' && !task.paused && agent?.activity.state === 'working' && live) return live.text;
    return task.doing;
  });
</script>

<button class="card {tone}" onclick={() => app.openTask(task.number)} aria-label="Task {task.number}: {task.title}, {stageWord(task)}">
  <span class="top">
    <span class="num mono">{task.number}</span>
    <span class="title">{task.title}</span>
  </span>
  {#if started}
    <Steps {task} />
    <span class="doing" title={doing}>{doing}</span>
  {:else if doing && task.stage !== 'done'}
    <span class="doing" class:shine={planning}>{doing}</span>
  {/if}
  <span class="foot">
    {#if task.kind}<span>{kindOf(task).label}</span>{/if}
    {#if task.stage === 'blocked' || (active(task.stage) && task.paused)}<span class="word">{stageWord(task)}</span>{/if}
    {#if task.stage === 'done'}<span class="ends"><Icon name={task.outcome === 'merged' ? 'check' : task.outcome === 'request' ? 'github' : 'branch'} size={11} /> {stageWord(task)}</span>{/if}
    {#if task.stage === 'draft' || task.stage === 'ready'}<span>{task.criteria.length ? `${task.criteria.length} ${task.criteria.length === 1 ? 'criterion' : 'criteria'}` : 'No criteria yet'}</span>{/if}
    {#if active(task.stage) && task.round > 1}<span title="It went back to its implementer {task.round - 1} time{task.round > 2 ? 's' : ''}">Round {task.round} of {rounds}</span>{/if}
    <span class="when">{ago(task.updated, now)}</span>
  </span>
</button>

<style>
  .card {
    display: flex;
    flex-direction: column;
    gap: 9px;
    width: 100%;
    padding: 11px 12px 10px;
    border: 0;
    border-radius: var(--radius-lg);
    background: var(--raised);
    box-shadow: var(--shadow-card);
    text-align: left;
    transition: background var(--dur-1) var(--ease), transform var(--dur-1) var(--ease);
  }
  .card:hover {
    background: var(--raised-2);
  }
  .card:active {
    transform: scale(0.99);
  }
  .top {
    display: flex;
    gap: 8px;
  }
  .num {
    flex: none;
    color: var(--text-3);
    font-size: 11px;
    line-height: 19px;
  }
  .title {
    display: -webkit-box;
    -webkit-box-orient: vertical;
    -webkit-line-clamp: 3;
    line-clamp: 3;
    overflow: hidden;
    overflow-wrap: anywhere;
    color: var(--text);
    font-weight: 500;
    line-height: 19px;
  }
  .doing {
    display: -webkit-box;
    -webkit-box-orient: vertical;
    -webkit-line-clamp: 2;
    line-clamp: 2;
    overflow: hidden;
    overflow-wrap: anywhere;
    color: var(--text-2);
    font-size: var(--text-sm);
    line-height: 17px;
  }
  .shine {
    color: var(--text-3);
    animation: breathe 1.8s ease-in-out infinite alternate;
  }
  @keyframes breathe {
    to {
      color: var(--text);
    }
  }
  .foot {
    display: flex;
    gap: 10px;
    color: var(--text-3);
    font-size: var(--text-xs);
  }
  .when {
    margin-left: auto;
  }
  .ends {
    display: inline-flex;
    align-items: center;
    gap: 5px;
  }
  .needs .doing,
  .needs .word {
    color: var(--needs);
  }
  .bad .doing,
  .bad .word {
    color: var(--bad);
  }
</style>
