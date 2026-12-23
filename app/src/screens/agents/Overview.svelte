<script lang="ts">
  // An agent at a glance: its own to-do list, what it was asked and what came of each request (a click goes there), and
  // its playbook. Nothing here asks a model: it is all in the conversation already.
  import { flip, fly, slide } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { duration } from '../../lib/format';
  import { doingLine, todosOf, turnsOf } from '../../lib/turns';
  import { app } from '../../lib/app.svelte';
  import { ago } from '../../lib/format';
  import type { Agent, Playbook } from '../../lib/types';
  import Icon from '../../components/Icon.svelte';
  import Button from '../../components/Button.svelte';

  let { agent }: { agent: Agent } = $props();
  let now = $state(Date.now());
  const items = $derived(app.timelines[agent.session] ?? []);
  const turns = $derived(turnsOf(items).reverse());
  const todos = $derived(todosOf(items));
  const ticked = $derived(todos.filter((t) => t.state === 'done').length);
  const busy = $derived(agent.activity.state === 'working' || (agent.activity.state === 'waiting' && !agent.activity.question));
  // each second while it works, for how long it has; else as often as "how long ago" changes
  $effect(() => {
    now = Date.now();
    const t = setInterval(() => (now = Date.now()), busy ? 1000 : 10_000);
    return () => clearInterval(t);
  });
  const count = (n: number, one: string) => `${n} ${one}${n === 1 ? '' : 's'}`;

  const run = $derived(agent.playbook);
  const done = $derived(run ? run.steps.filter((s) => s.state === 'done').length : 0);
  let preview = $state<Playbook | null>(null);
  let confirm = $state(false);
  let showBooks = $state(false);
  // the palette asks for a playbook: its preview, with the same confirmation as a click here
  $effect(() => {
    const id = app.playbookPreview;
    if (!id) return;
    const p = app.ws?.playbooks.find((b) => b.id === id);
    if (p) {
      preview = p;
      confirm = false;
      showBooks = true;
    }
    app.playbookPreview = null;
  });

  async function start(p: Playbook) {
    if (p.danger && !confirm) {
      confirm = true;
      return;
    }
    preview = null;
    confirm = false;
    showBooks = false;
    await app.run('playbook.start', { session: agent.session, id: p.id });
  }
  function step(i: number, state: 'done' | 'blocked') {
    void app.run('playbook.step', { session: agent.session, step: i + 1, state });
  }
</script>

<aside class="overview scroll" style="--c: var(--agent-{agent.color % 8})" aria-label="Overview">
  {#if todos.length}
    <section class="todo">
      <header><h3>To do</h3><span class="faint sub">{ticked} of {todos.length}</span></header>
      <ol class="todos">
        {#each todos as d, i (i)}
          <li class="step s-{d.state}"><span class="mark" aria-hidden="true">{#if d.state === 'done'}<Icon name="check" size={11} stroke={2.4} />{/if}</span><span class="selectable">{d.text}</span></li>
        {/each}
      </ol>
    </section>
  {/if}

  <section class="asked">
    <header><h3>What you asked</h3></header>
    <ul class="turns">
      {#each turns as t, i (t.id)}
        {@const now_ = i === 0 && busy}
        <li animate:flip={{ duration: 200 }} in:fly={{ y: 6, duration: 180, easing: cubicOut }}>
          <button class="turn" onclick={() => app.showItem(t.id)} title="Go to it in the conversation">
            <span class="q">{t.asked}</span>
            {#if now_}
              <span class="a doing">{agent.activity.state === 'waiting' ? 'Waiting for you' : doingLine(agent.activity.doing) || 'Thinking'}</span>
            {:else if t.said}<span class="a">{t.said}</span>{/if}
            <span class="meta faint">
              <span>{ago(t.at, now)}</span>
              {#if now_}{#if now - t.at >= 1000}<span>working for {Math.round((now - t.at) / 1000) < 60 ? `${Math.round((now - t.at) / 1000)} s` : duration(now - t.at)}</span>{/if}{:else if t.ended > t.at}<span>took {duration(t.ended - t.at)}</span>{/if}
              {#if t.files.length}<span title={t.files.join('\n')}>{count(t.files.length, 'file')} changed</span>{/if}
              {#if t.steps}<span>{count(t.steps, 'step')}{#if t.failed}, <span class="bad">{t.failed} failed</span>{/if}</span>{/if}
              {#if t.error}<span class="bad">ended in an error</span>{/if}
            </span>
          </button>
        </li>
      {:else}
        <li class="empty faint">Nothing yet. Each message you send to {agent.name} is listed here, with how it was answered and what it changed.</li>
      {/each}
    </ul>
  </section>

  {#if app.mode !== 'general' && (run || app.ws?.playbooks.length)}
  <section class="playbook">
    <header>
      <h3>Playbook</h3>
      {#if run}
        <span class="faint sub">{run.name} · {done} of {run.steps.length}</span>
        <button class="x" aria-label="Clear the playbook" title="Clear" onclick={() => app.run('playbook.clear', { session: agent.session })}><Icon name="x" size={13} /></button>
      {/if}
    </header>

    {#if run && !showBooks}
      <div class="run" in:fly={{ y: 4, duration: 200 }}>
        <div class="progress"><span style="width: {(done / Math.max(1, run.steps.length)) * 100}%"></span></div>
        <ol>
          {#each run.steps as s, i (i)}
            <li class="step s-{s.state}">
              <span class="mark" aria-hidden="true">{#if s.state === 'done'}<Icon name="check" size={11} stroke={2.4} />{:else if s.state === 'blocked'}!{:else}{i + 1}{/if}</span>
              <span class="stext">
                {s.text}{#if s.note}<span class="note faint">{` — ${s.note}`}</span>{/if}
                {#if s.state === 'now'}
                  <span class="ctl" transition:slide={{ duration: 150 }}>
                    <button onclick={() => step(i, 'done')}><Icon name="check" size={11} /> Done</button>
                    <button onclick={() => step(i, 'blocked')}><Icon name="alert" size={11} /> Blocked</button>
                  </span>
                {/if}
              </span>
            </li>
          {/each}
        </ol>
        <Button size="sm" variant="ghost" icon="book" onclick={() => (showBooks = true)}>Another playbook</Button>
      </div>
    {:else if preview}
      <div class="preview" in:fly={{ y: 4, duration: 180 }}>
        <div class="pname"><Icon name="book" size={14} /> {preview.name}{#if preview.danger}<span class="danger">touches production</span>{/if}</div>
        <p class="faint pdesc">{preview.description}</p>
        <ol class="psteps">
          {#each preview.steps as s, i (i)}<li><span class="n">{i + 1}</span>{s}</li>{/each}
        </ol>
        {#if confirm}
          <p class="warn" transition:slide={{ duration: 150 }}>This playbook changes production. It still asks before each command that needs your permission.</p>
        {/if}
        <div class="pactions">
          <Button size="sm" variant="ghost" onclick={() => ((preview = null), (confirm = false))}>Back</Button>
          <Button size="sm" variant={confirm ? 'danger' : 'primary'} icon="play" onclick={() => start(preview!)}>{confirm ? `Start with ${agent.letter} anyway` : `Start with ${agent.letter}`}</Button>
        </div>
      </div>
    {:else}
      <ul class="books" transition:slide={{ duration: 180 }}>
        {#each app.ws?.playbooks ?? [] as p (p.id)}
          <li>
            <button class="book" onclick={() => (preview = p)}>
              <span class="bname">{p.name}{#if p.danger}<span class="prod" title="This playbook changes production: it asks before it starts">prod</span>{/if}<span class="faint steps">{p.steps.length} steps</span></span>
              <span class="bdesc faint">{p.description}</span>
            </button>
          </li>
        {/each}
      </ul>
      {#if run}<Button size="sm" variant="ghost" onclick={() => (showBooks = false)}>Back to {run.name}</Button>{/if}
    {/if}
  </section>
  {/if}
</aside>

<style>
  .overview {
    min-height: 0;
    height: 100%;
    padding-bottom: 16px;
  }
  header {
    position: sticky;
    top: 0;
    z-index: 1;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 14px 12px 8px 16px;
    background: var(--bg-1);
  }
  h3 {
    margin: 0;
    font-size: var(--text-md);
    font-weight: 600;
  }
  .sub {
    font-size: var(--text-xs);
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .x {
    margin-left: auto;
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    flex: none;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-3);
  }
  .x:hover {
    background: var(--hover);
    color: var(--text);
  }
  .todos {
    padding: 0 16px;
  }
  .turns {
    list-style: none;
    margin: 0;
    padding: 0 8px;
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .turn {
    display: flex;
    flex-direction: column;
    gap: 3px;
    width: 100%;
    padding: 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    line-height: 1.45;
  }
  .turn:hover {
    background: var(--hover);
  }
  .q,
  .a {
    display: -webkit-box;
    -webkit-line-clamp: 2;
    line-clamp: 2;
    -webkit-box-orient: vertical;
    overflow: hidden;
    overflow-wrap: anywhere;
    font-size: 13px;
  }
  .q {
    font-weight: 500;
  }
  .a {
    color: var(--text-2);
    font-size: 12.5px;
  }
  .doing {
    color: var(--c);
  }
  .meta {
    display: flex;
    flex-wrap: wrap;
    gap: 0 10px;
    font-size: 11px;
    font-variant-numeric: tabular-nums;
  }
  .bad {
    color: var(--bad);
  }
  .empty {
    padding: 4px 8px 8px;
    font-size: var(--text-sm);
    line-height: 1.5;
  }
  .todo + .asked,
  .playbook {
    margin-top: 16px;
    border-top: 1px solid var(--line);
  }
  .run,
  .preview {
    padding: 0 16px;
  }
  .progress {
    height: 3px;
    border-radius: 3px;
    background: var(--bg-4);
    overflow: hidden;
    margin: 2px 0 10px;
  }
  .progress span {
    display: block;
    height: 100%;
    background: var(--c);
    transition: width 300ms var(--ease);
  }
  ol {
    list-style: none;
    margin: 0 0 8px;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .step {
    display: flex;
    gap: 9px;
    padding: 5px 0;
    font-size: 12.5px;
    line-height: 1.45;
    color: var(--text-3);
  }
  .mark {
    display: grid;
    place-items: center;
    flex: none;
    width: 18px;
    height: 18px;
    border-radius: 50%;
    box-shadow: inset 0 0 0 1px var(--line-3);
    font-size: 10px;
    font-family: var(--font-mono);
  }
  .s-done {
    color: var(--text-2);
  }
  .s-done .mark {
    box-shadow: none;
    background: var(--ok-bg);
    color: var(--ok);
  }
  .s-now {
    color: var(--text);
  }
  .s-now .mark {
    box-shadow: inset 0 0 0 1.5px var(--c), 0 0 0 3px color-mix(in srgb, var(--c) 18%, transparent);
    color: var(--c);
  }
  .s-blocked {
    color: var(--needs);
  }
  .s-blocked .mark {
    box-shadow: inset 0 0 0 1.5px var(--needs);
    color: var(--needs);
  }
  .ctl {
    display: flex;
    gap: 4px;
    margin-top: 6px;
  }
  .ctl button {
    display: inline-flex;
    align-items: center;
    gap: 4px;
    height: 22px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius);
    background: var(--raised-2);
    color: var(--text-2);
    font-size: 11px;
  }
  .ctl button:hover {
    color: var(--text);
    background: var(--bg-4);
  }
  .books {
    list-style: none;
    margin: 0 0 6px;
    padding: 0 10px;
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .book {
    width: 100%;
    display: flex;
    flex-direction: column;
    gap: 1px;
    padding: 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
  }
  .book:hover {
    background: var(--hover);
  }
  .bname {
    display: flex;
    align-items: center;
    gap: 7px;
    font-weight: 500;
  }
  .prod {
    padding: 0 5px;
    border-radius: var(--radius);
    background: color-mix(in oklab, var(--bad) 16%, transparent);
    color: var(--bad);
    font-size: 10.5px;
    font-weight: 600;
    letter-spacing: 0.02em;
    line-height: 16px;
  }
  .steps {
    margin-left: auto;
    font-size: var(--text-xs);
    font-weight: 400;
  }
  .bdesc {
    display: -webkit-box;
    -webkit-line-clamp: 2;
    line-clamp: 2;
    -webkit-box-orient: vertical;
    overflow: hidden;
    font-size: var(--text-sm);
  }
  .pname {
    display: flex;
    align-items: center;
    gap: 7px;
    font-weight: 600;
  }
  .danger {
    font-size: 10.5px;
    font-weight: 600;
    padding: 0 6px;
    border-radius: var(--radius);
    line-height: 17px;
    color: var(--bad);
    background: var(--bad-bg);
  }
  .pdesc {
    margin: 4px 0 10px;
    font-size: var(--text-sm);
    line-height: 1.5;
  }
  .psteps li {
    display: flex;
    gap: 8px;
    font-size: 12.5px;
    line-height: 1.45;
    color: var(--text-2);
    padding: 3px 0;
  }
  .n {
    font-family: var(--font-mono);
    font-size: 11px;
    color: var(--text-3);
    width: 14px;
    flex: none;
  }
  .warn {
    margin: 4px 0 10px;
    padding: 8px 10px;
    border-radius: var(--radius);
    background: var(--bad-bg);
    color: var(--bad);
    font-size: var(--text-sm);
    line-height: 1.45;
  }
  .pactions {
    display: flex;
    justify-content: flex-end;
    gap: 6px;
  }
</style>
