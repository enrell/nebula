<script lang="ts">
  import { flip } from 'svelte/animate';
  import { fly, slide } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { ago } from '../../lib/format';
  import type { Agent, Live, Playbook } from '../../lib/types';
  import Icon from '../../components/Icon.svelte';
  import Button from '../../components/Button.svelte';

  // embedded: inside the tools panel, whose tab already names it
  let { agent, onclose, embedded = false }: { agent: Agent; onclose: () => void; embedded?: boolean } = $props();
  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 10_000);
    return () => clearInterval(t);
  });

  const live = $derived([...agent.live].reverse());
  const icon: Record<string, string> = { trying: 'activity', ok: 'check', failed: 'x', blocked: 'alert', note: 'note', open: 'dot' };
  const word: Record<string, string> = { trying: 'trying', ok: 'worked', failed: 'failed', blocked: 'blocked', note: 'note', open: 'left open' };
  const key = (l: Live) => `${l.source}:${l.time}:${l.text}`;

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

<aside class="aside scroll" style="--c: var(--agent-{agent.color % 8})" aria-label="Live working and playbook">
  <section class="live">
    <header>
      {#if !embedded}<span class="label">Live working</span>{/if}
      <span class="faint sub">what {agent.letter} tries, as it tries it</span>
      {#if !embedded}<button class="x" aria-label="Hide the panel" title="Hide (Ctrl+\)" onclick={onclose}><Icon name="sidebar" size={14} /></button>{/if}
    </header>
    {#if agent.summary}<p class="doing selectable" title="Its summary, rewritten as it works">{agent.summary}</p>{/if}
    <ul class="entries">
      {#each live as l (key(l))}
        <li class="entry st-{l.state}" animate:flip={{ duration: 200 }} in:fly={{ y: 6, duration: 180, easing: cubicOut }}>
          <span class="ic" aria-label={word[l.state] ?? l.state}><Icon name={icon[l.state] ?? 'dot'} size={11} stroke={2.2} /></span>
          <span class="txt selectable">{l.text}</span>
          <span class="meta faint">{word[l.state] ?? l.state} · {ago(l.time, now)}{l.source === 'summary' ? ' · summary' : ''}</span>
        </li>
      {:else}
        <li class="empty faint">Nothing yet. {agent.letter} posts here each attempt and how it went, as it works.</li>
      {/each}
    </ul>
  </section>

  <section class="playbook">
    <header>
      <span class="label">Playbook</span>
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
          <p class="warn" transition:slide={{ duration: 150 }}>This playbook changes production. {agent.letter} will still ask before each command that needs your permission.</p>
        {/if}
        <div class="pactions">
          <Button size="sm" variant="ghost" onclick={() => ((preview = null), (confirm = false))}>Back</Button>
          <Button size="sm" variant={confirm ? 'danger' : 'primary'} icon="play" onclick={() => start(preview!)}>{confirm ? 'Start it anyway' : `Start with ${agent.letter}`}</Button>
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
</aside>

<style>
  .aside {
    min-height: 0;
    border-left: 1px solid var(--line);
    background: var(--bg);
    padding-bottom: 16px;
  }
  header {
    position: sticky;
    top: 0;
    z-index: 1;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 12px 12px 8px 16px;
    background: var(--bg);
  }
  .doing {
    margin: 0 16px 10px;
    padding: 10px 12px;
    border-radius: var(--radius);
    background: var(--bg-2);
    color: var(--text);
    font-size: 12.5px;
    line-height: 1.5;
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
  .entries {
    list-style: none;
    margin: 0;
    padding: 0 10px;
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .entry {
    display: grid;
    grid-template-columns: 16px 1fr;
    column-gap: 10px;
    row-gap: 2px;
    padding: 7px 8px;
    border-radius: var(--radius);
  }
  .entry:hover {
    background: var(--hover);
  }
  .ic {
    grid-row: span 2;
    display: grid;
    place-items: center;
    width: 16px;
    height: 16px;
    margin-top: 2px;
    border-radius: 50%;
    background: var(--raised-2);
    color: var(--text-2);
  }
  .st-trying .ic {
    color: var(--accent);
    background: var(--accent-bg);
    animation: pulse 1.6s ease-in-out infinite;
  }
  .st-ok .ic {
    color: var(--ok);
    background: var(--ok-bg);
  }
  .st-failed .ic {
    color: var(--bad);
    background: var(--bad-bg);
  }
  .st-blocked .ic {
    color: var(--needs);
    background: var(--needs-bg);
  }
  .st-open .txt {
    color: var(--text-2);
  }
  @keyframes pulse {
    50% {
      box-shadow: 0 0 0 3px var(--accent-bg);
    }
  }
  .txt {
    line-height: 1.45;
    font-size: 13px;
    overflow-wrap: anywhere;
  }
  .meta {
    font-size: 11px;
  }
  .empty {
    padding: 4px 8px 8px;
    font-size: var(--text-sm);
    line-height: 1.5;
  }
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
    border-radius: 6px;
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
    border-radius: 4px;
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
    border-radius: 5px;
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
