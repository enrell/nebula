<script lang="ts">
  // The project's tasks: say what should change, agents plan, implement and review it, and what is ready comes back
  import { tick } from 'svelte';
  import { crossfade, fade, flip, fly, slide } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { strip } from '../lib/strip';
  import { COLUMNS, inColumn, KINDS } from '../lib/board';
  import Button from '../components/Button.svelte';
  import Icon from '../components/Icon.svelte';
  import BoardSetup from './board/BoardSetup.svelte';
  import TaskCard from './board/TaskCard.svelte';
  import TaskPage from './board/TaskPage.svelte';
  import { watch } from '../lib/watch.svelte';

  const board = $derived(app.ws!.board);
  const open = $derived(app.boardTask !== null ? board.tasks.find((t) => t.number === app.boardTask) : undefined);
  let repo = $state<{ branch: string; dirty: number } | null | undefined>(undefined);
  let setup = $state(false);
  /** a task approved before the checks were looked at: approved once they are */
  let after = $state<number | null>(null);
  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 15_000);
    return () => clearInterval(t);
  });
  async function info() {
    repo = (await app.run<{ repo: typeof repo }>('board.info'))?.repo ?? null;
  }
  watch(() => [app.ws?.dir], () => void info());
  async function init() {
    if (await app.done('board.init')) await info();
  }

  const draftKey = $derived(`board ${app.ws?.dir}`);
  const text = $derived(app.drafts[draftKey] ?? '');
  let kind = $state('');
  let busy = $state(false);
  let box: HTMLTextAreaElement | undefined = $state();
  $effect(() => {
    if (app.focusTask && box) {
      app.focusTask = false;
      void tick().then(() => box?.focus());
    }
  });
  async function add(plan: boolean) {
    const what = text.trim();
    if (!what || busy) return;
    busy = true;
    const r = await app.run<{ number: number }>('board.create', { text: what, plan, kind: app.mode === 'games' ? kind : '' });
    busy = false;
    if (!r) return;
    app.drafts[draftKey] = '';
    if (plan) await app.openTaskAgent(r.number, 'plan');
    else app.openTask(r.number);
  }

  async function approve(n: number, checked = board.config.confirmed) {
    if (!checked) {
      after = n;
      setup = true;
      return;
    }
    if (await app.done('board.approve', { number: n })) app.boardTask = null;
  }
  /** the checks looked at on their own: a task whose approval was given up is not approved with them */
  function look() {
    after = null;
    setup = true;
  }
  async function saved() {
    const n = after;
    after = null;
    if (n !== null) await approve(n, true);
  }

  // cards travel between columns
  const [send, receive] = crossfade({ duration: 260, easing: cubicOut, fallback: (n) => fly(n, { y: 6, duration: 180 }) });
  const working = $derived(board.tasks.filter(COLUMNS[2].has).length);
  // a column with nothing in it gives way to the ones with cards
  const columns = $derived(COLUMNS.map((c) => (c.id === 'draft' || inColumn(c, board.tasks).length ? 'minmax(158px, 1fr)' : 'minmax(118px, 0.6fr)')).join(' '));
</script>

{#if open}
  {#key open.number}
    <TaskPage task={open} {now} onapprove={() => approve(open.number)} onsetup={look} />
  {/key}
{:else}
  <div class="board" in:fade={{ duration: 120 }}>
    <header>
      <h1>Board</h1>
      {#if repo}<span class="base mono" title="Tasks start from this branch, and are merged into it when you say so"><Icon name="branch" size={12} /> {board.config.base || repo.branch || 'no branch checked out'}</span>{/if}
      <span class="grow"></span>
      {#if board.config.play && !app.remote}<Button size="sm" variant="ghost" icon={board.playing.includes(0) ? 'stop' : 'play'} title={board.config.play} onclick={() => app.run('board.play', { number: 0 })}>{board.playing.includes(0) ? 'Close it' : app.mode === 'games' ? 'Play' : 'Open it'}</Button>{/if}
      <Button size="sm" variant="ghost" icon="settings" onclick={look}>{board.config.confirmed ? (board.config.gates.length ? `Checks: ${board.config.gates.map((g) => g.name).join(', ')}` : 'No checks') : 'Checks and roles'}</Button>
    </header>

    {#if repo === null}
      <div class="notice" transition:slide={{ duration: 160 }}>
        <span>Each task is made on a branch of its own, so this folder has to be a git repository with a first commit.</span>
        <Button size="sm" variant="primary" onclick={init}>Create it and commit what is here</Button>
      </div>
    {/if}

    <div class="columns strip" use:strip={''} style="--cols: {columns}">
      {#each COLUMNS as c (c.id)}
        {@const list = inColumn(c, board.tasks)}
        <section class="col" aria-label={c.label}>
          <h2 class:lit={c.id === 'yours' && list.length > 0}>{c.label}{#if list.length}<span class="n">{list.length}</span>{/if}
            {#if c.id === 'ready' && list.length && !working}<button class="start" onclick={() => (board.config.confirmed ? app.run('board.start') : look())}>Start</button>{/if}
          </h2>
          <div class="cards scroll">
            {#if c.id === 'draft'}
              <form class="new" onsubmit={(e) => (e.preventDefault(), add(true))}>
                <textarea
                  bind:this={box}
                  bind:value={() => text, (v) => (app.drafts[draftKey] = v)}
                  rows="3"
                  placeholder="What should change?"
                  aria-label="New task"
                  onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && !e.isComposing && (e.preventDefault(), add(true))}
                ></textarea>
                {#if text.trim() && app.mode === 'games'}
                  <div class="kinds" role="radiogroup" aria-label="What it is" transition:slide={{ duration: 140 }}>
                    {#each KINDS as k (k.id)}<button type="button" role="radio" aria-checked={kind === k.id} class:on={kind === k.id} onclick={() => (kind = k.id)}>{k.label}</button>{/each}
                  </div>
                {/if}
                {#if text.trim()}
                  <div class="how" transition:slide={{ duration: 140 }}>
                    <Button size="sm" variant="primary" type="submit" disabled={busy} title="An agent reads the code and writes the card with you (Enter)">Plan it</Button>
                    <Button size="sm" variant="ghost" disabled={busy} onclick={() => add(false)} title="No agent: you write the card">Write it myself</Button>
                  </div>
                {/if}
              </form>
            {/if}
            {#each list.slice(0, c.id === 'done' ? 30 : undefined) as t (t.number)}
              <div animate:flip={{ duration: 240, easing: cubicOut }} in:receive={{ key: t.number }} out:send={{ key: t.number }}><TaskCard task={t} {now} /></div>
            {/each}
            {#if !list.length && !(c.id === 'draft' && text)}<p class="empty">{c.empty}</p>{/if}
          </div>
        </section>
      {/each}
    </div>
  </div>
{/if}

<BoardSetup bind:open={setup} onsaved={saved} />

<style>
  .kinds {
    display: flex;
    flex-wrap: wrap;
    gap: 2px;
    padding: 0 6px 6px;
  }
  .kinds button {
    height: 24px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-3);
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .kinds button:hover {
    color: var(--text);
  }
  .kinds button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .board {
    display: flex;
    flex-direction: column;
    height: 100%;
  }
  header {
    display: flex;
    align-items: center;
    gap: 12px;
    height: var(--titlebar);
    padding: 0 14px 0 20px;
    border-bottom: 1px solid var(--line);
  }
  h1 {
    margin: 0;
    font-size: var(--text-md);
    font-weight: 600;
  }
  .base {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    color: var(--text-3);
    font-size: 11.5px;
  }
  .grow {
    flex: 1;
  }
  .notice {
    display: flex;
    align-items: center;
    gap: 14px;
    padding: 10px 20px;
    background: var(--needs-bg);
    font-size: var(--text-sm);
  }
  .notice span {
    flex: 1;
  }
  .columns {
    display: grid;
    grid-template-columns: var(--cols);
    transition: grid-template-columns var(--dur-3) var(--ease);
    flex: 1;
    min-height: 0;
    overflow-x: auto;
  }
  .col {
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
  }
  .col + .col {
    border-left: 1px solid var(--line);
  }
  h2 {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 38px;
    margin: 0;
    padding: 0 14px;
    color: var(--text-2);
    font-size: var(--text-sm);
    font-weight: 500;
  }
  h2.lit {
    color: var(--needs);
  }
  .n {
    color: var(--text-3);
    font-weight: 400;
  }
  .start {
    margin-left: auto;
    height: 24px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    font-size: var(--text-xs);
  }
  .start:hover {
    background: var(--hover);
  }
  .cards {
    display: flex;
    flex-direction: column;
    gap: 8px;
    flex: 1;
    min-height: 0;
    padding: 2px 10px 20px;
  }
  .cards > :global(*) {
    flex: none;
  }
  .empty {
    margin: 4px 4px 0;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .new {
    border: 1px solid var(--line-2);
    border-radius: var(--radius-lg);
    background: var(--bg);
    transition: border-color var(--dur-1) var(--ease);
  }
  .new:focus-within {
    border-color: var(--line-3);
  }
  textarea {
    display: block;
    width: 100%;
    padding: 10px 12px;
    border: 0;
    outline: none;
    background: transparent;
    resize: none;
    field-sizing: content;
    min-height: 62px;
    max-height: 260px;
  }
  textarea:focus-visible {
    box-shadow: none;
  }
  .how {
    display: flex;
    flex-wrap: wrap;
    gap: 4px;
    padding: 0 8px 8px;
  }
</style>
