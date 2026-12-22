<script lang="ts">
  // What the agent left running in the background (shell commands, mostly): each with how long it has run, its output
  // as it comes, and Stop. The finished ones stay a while, folded. Before them, the command or subagent that holds the
  // agent, once it takes long enough to be in the way: it can join them.
  import { tick } from 'svelte';
  import { slide } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import { commandLine, duration } from '../../lib/format';
  import type { Agent, Item, Job } from '../../lib/types';
  import { isSubagent } from '../../lib/engine';
  import Icon from '../../components/Icon.svelte';

  let { agent, held: holds = [], onbackground }: { agent: Agent; held?: Item[]; onbackground?: () => Promise<void> } = $props();
  const jobs = $derived(agent.jobs ?? []);
  // one whose output was being read when it ended stays where it is until its output is hidden
  let held = $state<string | null>(null);
  const running = $derived(jobs.filter((j) => j.status === 'running' || j.id === held));
  const finished = $derived(jobs.filter((j) => j.status !== 'running' && j.id !== held).reverse());
  let showFinished = $state(false);
  let open = $state<string | null>(null);
  let output = $state('');
  let box = $state<HTMLElement>();
  let stopping = $state<Record<string, boolean>>({});
  let now = $state(Date.now());
  $effect(() => {
    if (!running.length && !holds.length) return;
    now = Date.now();
    const t = setInterval(() => (now = Date.now()), 1000);
    return () => clearInterval(t);
  });

  // most commands end before anyone would want them out of the way
  const LONG = 2000;
  const slow = $derived(holds.filter((i) => now - i.time >= LONG));
  let moving = $state(false);
  async function background() {
    moving = true;
    await onbackground?.();
    moving = false;
  }
  function what(i: Item) {
    const input = (i.input ?? {}) as { command?: string; description?: string };
    return (input.command ? commandLine(input.command) : input.description || i.title || '').trim();
  }

  const label = (j: Job) => (j.command ? commandLine(j.command) : j.title || j.kind).trim();
  const HOW: Record<string, string> = { cancelled: 'stopped', error: 'failed', ended: 'ended with its opencode' };
  // how long, and how it ended; nobody knows how long one took that ended with its opencode
  const took = (j: Job) => [j.time.completed || j.status === 'running' ? duration((j.time.completed ?? now) - j.time.started) : '', HOW[j.status], j.elsewhere && j.status === 'running' ? 'in another opencode' : ''].filter(Boolean).join(' · ');

  // the shell whose output shows; the jobs come anew with every change of the agent, and the output must not start over
  const shell = $derived(jobs.find((j) => j.id === open)?.shellID ?? null);

  // its output, the last part first, then what follows as it comes (every second and a half while it runs)
  $effect(() => {
    const id = shell;
    output = '';
    if (!id) return;
    let cursor: number | null = null;
    let live = true;
    let ended = false;
    let t: ReturnType<typeof setTimeout>;
    async function read() {
      // read before asking, so what it prints as it ends is still asked for once more
      const over = jobs.find((j) => j.shellID === id)?.status !== 'running';
      const r = await app.run<{ output: string; cursor: number }>('job.output', cursor === null ? { shell: id, tail: 32768 } : { shell: id, cursor });
      if (!live || !r) return;
      const follow = !box || box.scrollHeight - box.scrollTop - box.clientHeight < 24;
      output = (output + r.output).slice(-200_000);
      cursor = r.cursor;
      if (follow) void tick().then(() => box?.scrollTo({ top: box.scrollHeight }));
      if (ended) return;
      ended = over;
      t = setTimeout(read, 1500);
    }
    void read();
    return () => ((live = false), clearTimeout(t));
  });

  function toggle(j: Job) {
    open = open === j.id ? null : j.id;
    held = open && j.status === 'running' ? j.id : null;
  }

  async function stop(j: Job) {
    stopping[j.id] = true;
    const r = await app.run<{ status: Job['status'] }>('job.cancel', { id: j.id });
    delete stopping[j.id];
    if (!r) return;
    const name = label(j).length > 60 ? `${label(j).slice(0, 60)}…` : label(j);
    // what happened, not what was asked: it may have ended before the click
    if (r.status === 'cancelled') app.toast('ok', `Stopped: ${name}`);
    else app.toast('info', `It had already ended: ${name}`);
  }
</script>

{#if slow.length}
  {@const first = slow[0]}
  <section class="bg" aria-label="What the agent waits for" data-act transition:slide={{ duration: 150 }}>
    <div class="job">
      <div class="line">
        <span class="spin" aria-hidden="true"></span>
        <span class="kind wait">Waiting for{' '}<span class="long">{isSubagent(first.name) ? 'a subagent' : 'a command'}</span>{slow.length > 1 ? ` (and ${slow.length - 1} more)` : ''}</span>
        <span class="cmd ellipsis" class:mono={!isSubagent(first.name)} title={what(first)}>{what(first)}</span>
        <span class="took mono faint">{duration(now - first.time)}</span>
        <button class="b" onclick={background} disabled={moving} title="It keeps running, and the agent goes on (Ctrl+B)">Move to background <kbd>Ctrl B</kbd></button>
      </div>
    </div>
  </section>
{/if}
{#if running.length || finished.length}
  <section class="bg" aria-label="In the background" data-act>
    {#each running as j (j.id)}
      {@render row(j)}
    {/each}
    {#if finished.length}
      <button class="more" onclick={() => (showFinished = !showFinished)} aria-expanded={showFinished}>
        <Icon name={showFinished ? 'chevron-down' : 'chevron-right'} size={12} /> {finished.length} finished in the background
      </button>
      {#if showFinished}
        <div transition:slide={{ duration: 150 }}>
          {#each finished as j (j.id)}{@render row(j)}{/each}
        </div>
      {/if}
    {/if}
  </section>
{/if}

{#snippet row(j: Job)}
  <div class="job s-{j.status}">
    <div class="line">
      {#if j.status === 'running'}<span class="spin" aria-label="running"></span>
      {:else if j.status === 'completed'}<Icon name="check" size={12} />
      {:else}<Icon name="x" size={12} />{/if}
      <span class="kind">{j.kind === 'shell' ? 'Background command' : `Background ${j.kind}`}</span>
      <span class="cmd mono ellipsis" title={j.command ?? label(j)}>{label(j)}</span>
      <span class="took mono faint">{took(j)}</span>
      {#if j.shellID && !j.elsewhere && j.status !== 'ended'}<button class="b" onclick={() => toggle(j)} aria-expanded={open === j.id}>{open === j.id ? 'Hide output' : 'Output'}</button>{/if}
      {#if j.status === 'running'}<button class="b stop" onclick={() => stop(j)} disabled={stopping[j.id]}><Icon name="stop" size={10} /> {stopping[j.id] ? 'Stopping…' : 'Stop'}</button>{/if}
    </div>
    {#if open === j.id}
      <pre bind:this={box} class="out mono scroll selectable" transition:slide={{ duration: 150 }}>{output || (j.status === 'running' ? 'Nothing printed yet.' : 'No output.')}</pre>
    {/if}
  </div>
{/snippet}

<style>
  .bg {
    container: jobs / inline-size;
    max-width: 768px;
    margin: 0 auto 6px;
    display: flex;
    flex-direction: column;
    gap: 4px;
  }
  .job {
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-2);
  }
  .line {
    display: flex;
    align-items: center;
    gap: 8px;
    min-width: 0;
    height: 32px;
    padding: 0 6px 0 10px;
    font-size: var(--text-sm);
  }
  .kind {
    flex: none;
    color: var(--text-2);
  }
  .cmd {
    flex: 1;
    min-width: 0;
    color: var(--text);
  }
  .took {
    flex: none;
    font-size: var(--text-xs);
  }
  .s-completed :global(.icon) {
    color: var(--ok);
  }
  .s-error :global(.icon),
  .s-cancelled :global(.icon) {
    color: var(--bad);
  }
  .b {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 24px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    color: var(--text);
    font-size: var(--text-sm);
    white-space: nowrap;
  }
  .b:hover:not(:disabled) {
    background: var(--hover);
  }
  .b.stop {
    color: var(--bad);
  }
  .out {
    max-height: 240px;
    margin: 0;
    padding: 8px 10px;
    border-top: 1px solid var(--line-2);
    background: var(--bg);
    color: var(--text-2);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    overflow-y: auto;
  }
  .more {
    align-self: flex-start;
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 2px 0;
    border: 0;
    background: none;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .more:hover {
    color: var(--text);
  }
  .spin {
    width: 10px;
    height: 10px;
    flex: none;
    border-radius: 50%;
    border: 1.5px solid var(--line-3);
    border-top-color: var(--text);
    animation: spin 0.7s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  /* the command says more than the word for it */
  @container jobs (max-width: 560px) {
    .b kbd,
    .long,
    .kind:not(.wait) {
      display: none;
    }
  }
</style>
