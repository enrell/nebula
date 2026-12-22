<script lang="ts">
  // One task: its card (written with the planner while a draft), what its agents did, its checks, its review and its
  // changes; and, when it is the person's turn, the ways to finish it or send it back
  import { tick } from 'svelte';
  import { fade, fly, slide } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { elsewhere } from '../../lib/keys';
  import { active, agentAt, KINDS, kindOf, stageWord } from '../../lib/board';
  import { ago, duration } from '../../lib/format';
  import type { DiffFile, Role, Task } from '../../lib/types';
  import Button from '../../components/Button.svelte';
  import Dialog from '../../components/Dialog.svelte';
  import DiffView from '../../components/DiffView.svelte';
  import Icon from '../../components/Icon.svelte';
  import Media from '../../components/media/Media.svelte';
  import Markdown from '../../components/Markdown.svelte';
  import RolePicker from './RolePicker.svelte';
  import Steps from './Steps.svelte';
  import { watch } from '../../lib/watch.svelte';

  let { task, now, onapprove, onsetup }: { task: Task; now: number; onapprove: () => void; onsetup: () => void } = $props();
  const n = $derived(task.number);
  const agents = $derived(app.ws?.agents ?? []);
  const agent = $derived(agentAt(task, agents));
  const draft = $derived(task.stage === 'draft');
  const editable = $derived(draft || task.stage === 'ready');
  const mine = $derived(task.stage === 'yours' || task.stage === 'blocked');
  const planning = $derived(draft && agent?.activity.state === 'working');
  const failed = $derived(task.runs.filter((r) => r.state === 'failed'));
  const sent = $derived(task.stage === 'done' && task.outcome === 'request');

  const put = (fields: Record<string, unknown>) => app.run('board.put', { number: n, fields });
  const lines = (s: string) => s.split('\n').map((x) => x.replace(/^\s*[-*]\s+/, '').trim()).filter(Boolean);
  const role = (id: string, r: Role) => put({ roles: { ...$state.snapshot(task.roles), [id]: r } });

  // ---- its changes, read again whenever a step of the task ends
  let tab = $state<'task' | 'changes'>('task');
  let files = $state<DiffFile[]>([]);
  let behind = $state(0);
  let file = $state('');
  let loading = $state(false);
  watch(() => [task.number, task.stage, task.round, task.paused, !!task.worktree], () => {
    if (!task.worktree) {
      loading = false;
      files = [];
      behind = 0;
      tab = 'task';
      return;
    }
    // closed, or gone on to another step, before it answers
    let live = true;
    loading = true;
    void app.run<{ files: DiffFile[]; behind: number }>('board.diff', { number: n }).then((r) => {
      if (!live) return;
      loading = false;
      if (!r) return;
      files = r.files;
      behind = r.behind;
      if (!files.some((f) => f.file === file)) file = files[0]?.file ?? '';
    });
    return () => (live = false);
  });
  const shown = $derived(files.find((f) => f.file === file));
  const added = $derived(files.reduce((s, f) => s + f.additions, 0));
  const removed = $derived(files.reduce((s, f) => s + f.deletions, 0));
  function goTo(f: string) {
    const hit = files.find((x) => x.file === f || x.file.endsWith(`/${f}`));
    if (!hit) return;
    file = hit.file;
    tab = 'changes';
  }

  // ---- a check's whole output
  let openRun = $state('');
  let output = $state('');
  // what is open is one run of it: when it runs again, that text is no longer what it says
  let openAt = '';
  const stamp = (name: string) => JSON.stringify(task.runs.filter((r) => r.name === name).map((r) => [r.state, r.ms]));
  $effect(() => {
    if (openRun && stamp(openRun) !== openAt) openRun = '';
  });
  async function showRun(name: string, short: string) {
    if (openRun === name) return void (openRun = '');
    openAt = stamp(name);
    openRun = name;
    output = short;
    const r = await app.run<{ text: string }>('board.output', { number: n, name });
    if (openRun === name && r?.text) output = r.text;
  }

  // ---- the person's word
  const draftKey = $derived(`task ${app.ws?.dir} ${n}`);
  const changes = $derived(app.drafts[draftKey] ?? '');
  const write = (v: string) => (app.drafts[draftKey] = v);
  let box: HTMLTextAreaElement | undefined = $state();
  let busy = $state(false);
  // these run the project's commands: nebula refuses them until the person has looked at the checks
  const RUNS = ['board.start', 'board.resume', 'board.changes', 'board.update'];
  async function act(method: string, params: Record<string, unknown> = {}) {
    if (RUNS.includes(method) && !app.ws?.board.config.confirmed) return onsetup(), false;
    busy = true;
    const ok = await app.done(method, { number: n, ...params });
    busy = false;
    return ok;
  }
  async function ask() {
    if (busy || (!changes.trim() && task.stage !== 'blocked')) return;
    if (await act('board.changes', { text: changes.trim() })) write('');
  }
  async function quote(hunk: string) {
    write(`${changes ? `${changes.trimEnd()}\n\n` : ''}${file}:\n\`\`\`diff\n${hunk}\n\`\`\`\n`);
    await tick();
    box?.focus();
    if (box) box.scrollTop = box.scrollHeight;
  }
  let finish = $state<'merge' | 'request' | null>(null);
  let finishing = $state(false);
  let message = $state('');
  function ends(how: 'merge' | 'request') {
    message = task.message || task.title;
    finish = how;
    finishing = true;
  }
  async function end(how: 'merge' | 'request' | 'keep') {
    busy = true;
    const r = await app.run<{ url?: string; conflicts?: string[] }>('board.finish', { number: n, how, message: message.trim() });
    busy = false;
    if (!r) return;
    finishing = false;
    if (r.conflicts) app.toast('warn', `${task.base} changed the same lines (${r.conflicts.join(', ')}). The implementer is putting both together; the task comes back to you.`);
    else if (how === 'merge') app.toast('ok', `Merged into ${task.base}`);
  }
  let discarding = $state(false);
  async function discard() {
    if (await act('board.discard')) app.boardTask = null;
  }

  const ROLES = $derived([
    ['plan', 'Plan', () => task.planner],
    [kindOf(task).role, task.kind ? kindOf(task).label : 'Implement', () => task.implementer],
    ['review', 'Review', () => task.reviewer],
  ] as [string, string, () => string][]);
  const shots = $derived(task.runs.filter((r) => r.shots?.length));
  const play = $derived(app.ws?.board.config.play && !app.remote ? app.ws.board.config.play : '');
  const playing = $derived(!!app.ws?.board.playing.includes(n));
  const who = (id: string) => {
    // as the core chooses it: this task's own, this kind of work's, everyone's; levels and art fall back to who codes
    const all = app.settings?.board.roles ?? {};
    const of = (x: string) => [task.roles[x], all[`${app.mode}.${x}`], all[x]].find((r) => r?.model);
    const r = of(id) ?? (id === 'design' || id === 'art' ? of('implement') : undefined);
    const m = app.ws?.models.find((x) => `${x.providerID}/${x.id}` === r?.model);
    return r?.model ? `${m?.name ?? r.model}${r.variant ? `, ${r.variant}` : ''}` : 'The default model';
  };
  // the latest first; the same thing over and over is one line
  const happened = $derived.by(() => {
    const out: (Task['history'][number] & { times: number })[] = [];
    for (const h of [...task.history].reverse()) {
      const last = out[out.length - 1];
      if (last && last.kind === h.kind && last.text === h.text) last.times++;
      else out.push({ ...h, times: 1 });
    }
    return out;
  });
  const HARD = { must: 'Must fix', should: 'Should fix', nit: 'Detail' };
  function key(e: KeyboardEvent) {
    if (e.key === 'Escape' && !elsewhere(e)) app.boardTask = null;
  }
</script>

<svelte:window onkeydown={key} />

<div class="page" in:fade={{ duration: 120 }}>
  <header>
    <button class="back" onclick={() => (app.boardTask = null)} title="Back to the board (Esc)"><Icon name="board" size={13} /> Board</button>
    <span class="slash">/</span>
    <span class="mono faint">{n}</span>
    <h1 class="ellipsis" title={task.title}>{task.title || 'Untitled'}</h1>
    <span class="stage" class:needs={task.stage === 'yours' || (task.paused && active(task.stage))} class:bad={task.stage === 'blocked'}>{stageWord(task)}</span>
    <span class="grow"></span>
    {#if draft}
      {#if task.planner}<Button size="sm" variant="ghost" icon="chat" onclick={() => app.openTaskAgent(n, 'plan')}>Planner</Button>
      {:else}<Button size="sm" icon="chat" disabled={busy} onclick={async () => (await act('board.plan')) && app.openTaskAgent(n, 'plan')}>Plan with an agent</Button>{/if}
      <Button size="sm" variant="cta" disabled={busy || planning || !task.title.trim() || !task.goal.trim()} title={planning ? 'Its planner is still writing the card' : 'Its implementer starts as soon as there is a free place'} onclick={onapprove}>Approve</Button>
    {:else if task.stage === 'ready'}
      <Button size="sm" variant="ghost" disabled={busy} onclick={() => act('board.back')}>Back to draft</Button>
      <Button size="sm" disabled={busy} onclick={() => act('board.start')}>Start</Button>
    {:else if active(task.stage)}
      {#if task.paused}<Button size="sm" variant="primary" disabled={busy} onclick={() => act('board.resume')}>Continue</Button>
      {:else}<Button size="sm" icon="stop" disabled={busy} onclick={() => act('board.stop')}>Stop</Button>{/if}
    {/if}
    <Button size="sm" variant="ghost" icon="trash" label="Discard the task" onclick={() => (discarding = true)} />
  </header>

  {#if !editable}
    <div class="progress">
      <Steps {task} words />
      {#if task.doing && task.stage !== 'done'}
        <p class="doing" class:bad={task.stage === 'blocked'} class:needs={task.paused}>
          {task.doing}{#if active(task.stage) && task.round > 1}<span class="faint"> · round {task.round} of {app.settings?.board.rounds ?? 3}</span>{/if}
          {#if agent && agent.activity.state === 'waiting'}<button class="link" onclick={() => app.select(agent.session)}>{agent.activity.permission ? 'It wants your permission' : 'It asked you something'}</button>{/if}
        </p>
      {/if}
      {#if task.url}<p class="doing"><a href={task.url} target="_blank" rel="noreferrer">{task.url}</a></p>{/if}
    </div>
  {/if}

  {#if files.length}
    <div class="tabs" role="tablist">
      <button role="tab" aria-selected={tab === 'task'} class:on={tab === 'task'} onclick={() => (tab = 'task')}>Task</button>
      <button role="tab" aria-selected={tab === 'changes'} class:on={tab === 'changes'} onclick={() => (tab = 'changes')}>Changes <span class="faint">{files.length} file{files.length === 1 ? '' : 's'}</span>{#if added || removed}{' '}<span class="plus">+{added}</span> <span class="minus">−{removed}</span>{/if}</button>
    </div>
  {/if}

  {#if tab === 'changes' && files.length}
    <div class="diffs">
      <ul class="files scroll" aria-label="Changed files">
        {#each files as f (f.file)}
          <li><button class:on={f.file === file} aria-current={f.file === file ? 'true' : undefined} onclick={() => (file = f.file)} title={f.file}><span class="fname ellipsis">{f.file.split('/').pop()}</span><span class="fdir ellipsis faint">{f.file.split('/').slice(0, -1).join('/')}</span>{#if f.additions || f.deletions}<span class="mono count"><span class="plus">+{f.additions}</span> <span class="minus">−{f.deletions}</span></span>{/if}</button></li>
        {/each}
      </ul>
      <div class="diff-pane">
        {#if shown}{#key shown.file}<DiffView file={shown.file} patch={shown.patch} task={n} rev={task.round} asklabel="Ask for a change here" onask={mine || sent ? quote : undefined} />{/key}{/if}
      </div>
    </div>
  {:else}
    <div class="body scroll">
      <div class="words">
        {#if editable}
          <label class="f"><span>Title</span><input value={task.title} onchange={(e) => put({ title: e.currentTarget.value })} placeholder="What it is, in a few words" /></label>
          {#if app.mode === 'games'}
            <label class="f"><span>What it is</span><select value={task.kind} onchange={(e) => put({ kind: e.currentTarget.value })}>{#each KINDS as k (k.id)}<option value={k.id}>{k.label}</option>{/each}</select></label>
          {/if}
          <label class="f"><span>Goal</span><textarea rows="3" value={task.goal} onchange={(e) => put({ goal: e.currentTarget.value })} placeholder="What should be true when it is done, and why"></textarea></label>
          <label class="f"><span>Done when <em>one per line; the reviewer answers each</em></span><textarea rows="4" value={task.criteria.join('\n')} onchange={(e) => put({ criteria: lines(e.currentTarget.value) })} placeholder={'Empty input shows the message\nThe old format still opens'}></textarea></label>
          <label class="f"><span>Plan <em>Markdown</em></span><textarea class="plan" rows="8" value={task.plan} onchange={(e) => put({ plan: e.currentTarget.value })} placeholder="How to do it, step by step. An agent can write it with you."></textarea></label>
          <label class="f"><span>Files it touches</span><textarea class="mono" rows="2" value={task.files.join('\n')} onchange={(e) => put({ files: lines(e.currentTarget.value) })} spellcheck="false"></textarea></label>
          <label class="f"><span>Risks</span><textarea rows="2" value={task.risks} onchange={(e) => put({ risks: e.currentTarget.value })} placeholder="What it could break"></textarea></label>
        {:else}
          {#if task.stage === 'blocked' && failed.length}
            <section>
              <h2>Where it stopped</h2>
              {#each failed as g (g.name)}
                <h3>{g.name} <span class="mono faint">{g.command}</span></h3>
                <pre class="out scroll selectable">{g.output.trim() || 'It printed nothing.'}</pre>
              {/each}
            </section>
          {/if}
          {#if task.report}
            <section in:fly={{ y: 6, duration: 200, easing: cubicOut }}>
              <h2>What was done</h2>
              <Markdown text={task.report} />
              {#if task.verify}<h3>How to see it</h3><Markdown text={task.verify} />{/if}
            </section>
          {/if}
          {#each shots as r (r.name)}
            <section in:fly={{ y: 6, duration: 200, easing: cubicOut }}>
              <h2>{r.name}</h2>
              <div class="shots"><Media paths={r.shots} rev={r.ms} /></div>
            </section>
          {/each}
          {#if task.verdict}
            {@const v = task.verdict}
            <section in:fly={{ y: 6, duration: 200, easing: cubicOut }}>
              <h2>Review <span class="verdict" class:ok={v.approved} class:no={!v.approved}><Icon name={v.approved ? 'check' : 'x'} size={12} /> {v.approved ? 'Approved' : 'Sent back'}</span></h2>
              <Markdown text={v.summary} />
              {#if v.findings.length}
                <ul class="findings">
                  {#each v.findings as f, i (i)}
                    <li class={f.severity}>
                      <span class="sev">{HARD[f.severity]}</span>
                      <span><Markdown text={f.text} />{#if f.file}<button class="where mono" onclick={() => goTo(f.file)}>{f.file}{f.line ? `:${f.line}` : ''}</button>{/if}</span>
                    </li>
                  {/each}
                </ul>
              {/if}
            </section>
          {/if}
          <section>
            <h2>Goal</h2>
            <Markdown text={task.goal} />
          </section>
          {#if task.criteria.length}
            <section>
              <h2>Done when</h2>
              <ul class="criteria">
                {#each task.criteria as c, i (i)}
                  {@const m = task.verdict?.criteria[i]}
                  <li class:met={m?.met} class:unmet={m && !m.met}>
                    <span class="mark" title={m ? (m.met ? 'Met, says the reviewer' : 'Not met, says the reviewer') : 'Not reviewed yet'}>{#if m}<Icon name={m.met ? 'check' : 'x'} size={12} />{/if}</span>
                    <span class="selectable">{c}{#if m?.note}<span class="note"><Markdown text={m.note} /></span>{/if}</span>
                  </li>
                {/each}
              </ul>
            </section>
          {/if}
          {#if task.plan}<section><h2>Plan</h2><Markdown text={task.plan} /></section>{/if}
          {#if task.risks}<section><h2>Risks</h2><Markdown text={task.risks} /></section>{/if}
        {/if}
      </div>

      <aside>
        {#if task.runs.length}
          <section>
            <h2>Checks</h2>
            <ul class="runs">
              {#each task.runs as r (r.name)}
                <li class={r.state}>
                  <button onclick={() => showRun(r.name, r.output)} aria-expanded={openRun === r.name} title={r.command} disabled={r.state === 'waiting' || r.state === 'running'}>
                    <span class="mark">{#if r.state === 'running'}<span class="spin"></span>{:else if r.state === 'passed'}<Icon name="check" size={12} />{:else if r.state === 'failed'}<Icon name="x" size={12} />{:else}<span class="dot"></span>{/if}</span>
                    <span class="rname ellipsis">{r.name}</span>
                    <span class="faint">{r.state === 'waiting' ? '' : r.state === 'running' ? 'running' : r.state === 'stopped' ? 'stopped' : duration(r.ms)}</span>
                  </button>
                  {#if openRun === r.name}<pre class="out scroll selectable" transition:slide={{ duration: 160, easing: cubicOut }}>{output.trim() || 'It printed nothing.'}</pre>{/if}
                </li>
              {/each}
            </ul>
          </section>
        {:else if editable}
          <section>
            <h2>Checks</h2>
            <p class="faint small">{app.ws?.board.config.confirmed ? app.ws.board.config.gates.map((g) => g.name).join(', ') || 'None: only the reviewer looks at it before you.' : 'Not chosen yet for this project.'}</p>
            <button class="link" onclick={onsetup}>{app.ws?.board.config.confirmed ? 'Change them' : 'Choose them'}</button>
          </section>
        {/if}

        <section>
          <h2>Who</h2>
          {#each ROLES as [id, name, session] (id)}
            {#if editable && id !== 'plan'}
              <div class="whoset"><span>{name}</span><RolePicker label="{name.toLowerCase()} task {n}" value={task.roles[id]} fallback="As in the board" reads={id === 'plan' || id === 'review'} onchange={(r) => role(id, r)} /></div>
            {:else if !editable || task.planner}
              {@const a = agents.find((x) => x.session === session())}
              <button class="agent" disabled={!session()} onclick={() => app.openTaskAgent(n, id === 'plan' || id === 'review' ? id : 'implement')} title={session() ? 'Open its conversation' : 'Not started yet'}>
                <span class="aname">{name}</span>
                <span class="amodel ellipsis faint">{who(id)}</span>
                {#if a?.activity.state === 'working'}<span class="spin"></span>{:else if a?.activity.state === 'waiting'}<span class="needs">Needs you</span>{:else if session()}<Icon name="chevron-right" size={12} />{/if}
              </button>
            {/if}
          {/each}
        </section>

        {#if task.branch}
          <section>
            <h2>Branch</h2>
            <p class="mono small selectable branch">{task.branch}</p>
            <p class="faint small">from {task.base}{#if task.worktree}<br />in <span class="mono selectable">{task.worktree}</span>{/if}</p>
          </section>
        {/if}

        {#if task.history.length}
          <section>
            <h2>History</h2>
            <ol class="history">
              {#each happened as h, i (happened.length - i)}
                <li class:person={h.kind === 'person'}><span class="selectable">{h.text}{#if h.times > 1}<span class="faint">, {h.times} times</span>{/if}</span><time class="faint" title={new Date(h.time).toLocaleString()}>{ago(h.time, now)}</time></li>
              {/each}
            </ol>
          </section>
        {/if}
      </aside>
    </div>
  {/if}

  {#if mine || sent}
    <footer data-act transition:slide={{ duration: 200, easing: cubicOut }}>
      {#if behind > 0 && task.stage === 'yours'}
        <div class="behind"><span>{task.base} moved {behind} commit{behind === 1 ? '' : 's'} since this was checked.</span><button class="link" disabled={busy} onclick={() => act('board.update')}>Bring them in and check again</button></div>
      {/if}
      <form onsubmit={(e) => (e.preventDefault(), ask())}>
        <textarea
          bind:this={box}
          bind:value={() => changes, write}
          rows="1"
          placeholder={task.stage === 'blocked' ? 'What should it do differently? Empty tries again.' : 'What should change?'}
          aria-label="What should change"
          onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && !e.isComposing && (e.preventDefault(), ask())}
        ></textarea>
        {#if changes.trim() || task.stage === 'blocked' || sent}
          {#if play && !sent}{@render opens()}{/if}
          <Button type="submit" variant={sent ? 'quiet' : 'primary'} disabled={busy || (!changes.trim() && task.stage !== 'blocked')}>{changes.trim() ? 'Send it back' : task.stage === 'blocked' ? 'Try again' : 'Send it back'}</Button>
        {:else}
          {#if play}{@render opens()}{/if}
          <Button variant="ghost" disabled={busy} title="The branch {task.branch} stays; you merge it when you want" onclick={() => end('keep')}>Keep the branch</Button>
          <Button icon="github" disabled={busy} title="Pushes the branch and opens a request" onclick={() => ends('request')}>Open a PR</Button>
          <Button variant="cta" disabled={busy || loading} onclick={() => ends('merge')}>Merge into {task.base}</Button>
        {/if}
      </form>
    </footer>
  {/if}
</div>

{#snippet opens()}
  <Button icon={playing ? 'stop' : 'play'} title="Runs {play} on this task's own copy" onclick={() => app.run('board.play', { number: n })}>{playing ? 'Close it' : app.mode === 'games' ? 'Play' : 'Open it'}</Button>
{/snippet}

<Dialog bind:open={finishing} title={finish === 'merge' ? `Merge into ${task.base}` : 'Open a pull request'} width={560}>
  <p class="dtext">{finish === 'merge' ? `One commit on ${task.base}, on this machine: nothing is pushed.` : `Pushes ${task.branch} to the remote and opens a request against ${task.base}. Others can see it.`}</p>
  <label class="f"><span>{finish === 'merge' ? 'Commit message' : 'Title, then the description'}</span><textarea rows="7" class="mono" bind:value={message}></textarea></label>
  {#snippet footer()}
    <Button variant="ghost" onclick={() => (finishing = false)}>Cancel</Button>
    <Button variant="primary" disabled={busy || !message.trim()} onclick={() => finish && end(finish)}>{busy ? 'Working…' : finish === 'merge' ? 'Merge' : 'Push and open it'}</Button>
  {/snippet}
</Dialog>

<Dialog bind:open={discarding} title="Discard task {n}?" width={440}>
  <p class="dtext">{task.outcome || !task.branch ? 'Its card goes.' : `Its card, its branch ${task.branch} and every change in it go.`} This cannot be undone.</p>
  {#snippet footer()}
    <Button variant="ghost" onclick={() => (discarding = false)}>Keep it</Button>
    <Button variant="danger" disabled={busy} onclick={discard}>Discard</Button>
  {/snippet}
</Dialog>

<style>
  .shots :global(img) {
    max-height: 124px;
  }
  .page {
    container: task / inline-size;
    display: flex;
    flex-direction: column;
    height: 100%;
    min-width: 0;
  }
  header {
    display: flex;
    align-items: center;
    gap: 8px;
    flex: none;
    height: var(--titlebar);
    padding: 0 10px 0 14px;
    border-bottom: 1px solid var(--line);
  }
  .back {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    height: 26px;
    padding: 0 6px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .back:hover {
    background: var(--hover);
    color: var(--text);
  }
  .slash {
    color: var(--text-3);
  }
  h1 {
    margin: 0;
    min-width: 0;
    font-size: var(--text-md);
    font-weight: 600;
  }
  .stage {
    flex: none;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .needs {
    color: var(--needs);
  }
  .bad {
    color: var(--bad);
  }
  .grow {
    flex: 1;
  }
  .progress {
    flex: none;
    padding: 14px 24px 12px;
  }
  .doing {
    margin: 10px 0 0;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .doing.bad {
    color: var(--bad);
  }
  .doing.needs {
    color: var(--needs);
  }
  .doing a {
    color: var(--accent);
  }
  .link {
    padding: 0;
    border: 0;
    background: none;
    color: var(--accent);
    font-size: var(--text-sm);
  }
  .link:hover {
    text-decoration: underline;
  }
  .doing .link {
    margin-left: 10px;
  }
  .tabs {
    display: flex;
    gap: 18px;
    flex: none;
    padding: 0 24px;
    border-bottom: 1px solid var(--line);
  }
  .tabs button {
    height: 34px;
    padding: 0;
    border: 0;
    border-bottom: 1.5px solid transparent;
    background: none;
    color: var(--text-2);
    font-size: var(--text-sm);
    transition: color var(--dur-1) var(--ease), border-color var(--dur-2) var(--ease);
  }
  .tabs button:hover,
  .tabs button.on {
    color: var(--text);
  }
  .tabs button.on {
    border-color: var(--text);
  }
  .plus {
    color: var(--ok);
  }
  .minus {
    color: var(--bad);
  }
  .diffs {
    display: grid;
    grid-template-columns: 250px minmax(0, 1fr);
    flex: 1;
    min-height: 0;
  }
  .files {
    margin: 0;
    padding: 8px;
    list-style: none;
    border-right: 1px solid var(--line);
  }
  .files button {
    display: grid;
    grid-template-columns: minmax(0, 1fr) auto;
    column-gap: 8px;
    width: 100%;
    padding: 6px 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    font-size: var(--text-sm);
  }
  .files button:hover {
    background: var(--hover);
  }
  .files button.on {
    background: var(--bg-4);
  }
  .fdir {
    grid-column: 1;
    font-size: var(--text-xs);
  }
  .count {
    grid-column: 2;
    grid-row: 1 / 3;
    align-self: center;
    font-size: 11px;
  }
  .diff-pane {
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
  }
  .body {
    display: grid;
    grid-template-columns: minmax(0, 1fr) 300px;
    align-items: start;
    flex: 1;
    min-height: 0;
  }
  .words {
    max-width: 760px;
    padding: 18px 24px 40px;
  }
  aside {
    padding: 18px 20px 40px 0;
    font-size: var(--text-sm);
  }
  section + section {
    margin-top: 24px;
  }
  h2 {
    display: flex;
    align-items: center;
    gap: 10px;
    margin: 0 0 8px;
    font-size: var(--text-md);
    font-weight: 600;
  }
  aside h2 {
    margin-bottom: 6px;
    color: var(--text-2);
    font-size: var(--text-sm);
    font-weight: 500;
  }
  h3 {
    margin: 14px 0 4px;
    color: var(--text-2);
    font-size: var(--text-sm);
    font-weight: 500;
  }
  .small {
    margin: 0 0 4px;
    font-size: var(--text-sm);
    overflow-wrap: anywhere;
  }
  .branch {
    font-size: 11.5px;
  }
  .f {
    display: block;
    margin-bottom: 16px;
  }
  .f > span {
    display: block;
    margin-bottom: 5px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .f em {
    margin-left: 6px;
    color: var(--text-3);
    font-style: normal;
  }
  .f input,
  .f textarea {
    display: block;
    width: 100%;
    padding: 8px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    color: var(--text);
    line-height: 1.5;
    transition: border-color var(--dur-1) var(--ease);
  }
  .f textarea {
    resize: none;
    field-sizing: content;
    max-height: 60vh;
  }
  .f textarea.plan {
    min-height: 170px;
  }
  .f textarea.mono {
    font-size: var(--text-code);
  }
  .f input:hover,
  .f textarea:hover {
    border-color: var(--line-3);
  }
  .verdict {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    font-size: var(--text-sm);
    font-weight: 500;
  }
  .verdict.ok {
    color: var(--ok);
  }
  .verdict.no {
    color: var(--bad);
  }
  ul,
  ol {
    margin: 0;
    padding: 0;
    list-style: none;
  }
  .findings {
    margin-top: 10px;
  }
  .findings li {
    display: grid;
    grid-template-columns: 78px 1fr;
    gap: 10px;
    padding: 8px 0;
    border-top: 1px solid var(--line);
  }
  .sev {
    color: var(--text-3);
    font-size: var(--text-sm);
    line-height: 19.5px;
  }
  .must .sev {
    color: var(--bad);
  }
  .should .sev {
    color: var(--needs);
  }
  .where {
    display: block;
    margin-top: 2px;
    padding: 0;
    border: 0;
    background: none;
    color: var(--accent);
    font-size: 11.5px;
  }
  .where:hover {
    text-decoration: underline;
  }
  .criteria li {
    display: flex;
    gap: 10px;
    padding: 4px 0;
  }
  .mark {
    display: grid;
    place-items: center;
    flex: none;
    width: 16px;
    height: 19px;
    color: var(--text-3);
  }
  .criteria .mark:empty::before {
    content: '';
    width: 5px;
    height: 5px;
    border-radius: 50%;
    background: var(--line-3);
  }
  .met .mark,
  .passed .mark {
    color: var(--ok);
  }
  .unmet .mark,
  .failed .mark {
    color: var(--bad);
  }
  .note {
    display: block;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .runs button,
  .agent {
    display: flex;
    align-items: center;
    gap: 8px;
    width: calc(100% + 12px);
    min-height: 28px;
    margin: 0 -6px;
    padding: 0 6px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    font-size: var(--text-sm);
  }
  .runs button:hover:not(:disabled),
  .agent:hover:not(:disabled) {
    background: var(--hover);
  }
  .rname,
  .amodel {
    flex: 1;
  }
  .dot {
    width: 5px;
    height: 5px;
    border-radius: 50%;
    background: var(--line-3);
  }
  .out {
    max-height: 320px;
    margin: 4px 0 8px;
    padding: 8px 10px;
    border-radius: var(--radius);
    background: var(--raised);
    font-family: var(--font-mono);
    font-size: 11px;
    line-height: 1.5;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
  }
  .agent {
    color: var(--text);
  }
  .agent:disabled .aname {
    color: var(--text-3);
  }
  .aname {
    flex: 0 0 104px;
  }
  .agent :global(svg) {
    color: var(--text-3);
  }
  .whoset {
    margin-bottom: 8px;
  }
  .whoset > span {
    display: block;
    margin-bottom: 4px;
  }
  .spin {
    width: 10px;
    height: 10px;
    flex: none;
    border: 1.5px solid var(--line-3);
    border-top-color: var(--text);
    border-radius: 50%;
    animation: spin 0.7s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .history li {
    display: flex;
    gap: 10px;
    padding: 4px 0;
    color: var(--text-2);
  }
  .history li.person {
    color: var(--text);
  }
  .history span {
    flex: 1;
    overflow-wrap: anywhere;
  }
  .history time {
    font-size: var(--text-xs);
    line-height: 18px;
  }
  footer {
    flex: none;
    padding: 12px 20px 14px 24px;
    border-top: 1px solid var(--line);
    background: var(--bg-1);
  }
  .behind {
    display: flex;
    gap: 12px;
    margin-bottom: 10px;
    color: var(--needs);
    font-size: var(--text-sm);
  }
  footer form {
    display: flex;
    align-items: flex-end;
    gap: 8px;
  }
  footer textarea {
    flex: 1;
    min-width: 0;
    min-height: 30px;
    max-height: 220px;
    padding: 5px 0;
    border: 0;
    outline: none;
    resize: none;
    field-sizing: content;
    background: transparent;
    line-height: 19px;
  }
  footer textarea:focus-visible {
    box-shadow: none;
  }
  .dtext {
    margin: 0 0 14px;
    color: var(--text-2);
  }
  /* no room for two columns: what was done, then its checks and history */
  @container task (max-width: 640px) {
    .body {
      grid-template-columns: minmax(0, 1fr);
      align-content: start;
    }
    .words {
      padding-bottom: 8px;
    }
    aside {
      padding: 16px 24px 32px;
    }
    .diffs {
      grid-template-columns: minmax(0, 1fr);
      grid-template-rows: auto minmax(0, 1fr);
    }
    .files {
      max-height: 34vh;
      border-right: 0;
      border-bottom: 1px solid var(--line);
      overflow-y: auto;
    }
    footer form {
      flex-wrap: wrap;
      justify-content: flex-end;
    }
    footer textarea {
      flex-basis: 100%;
    }
  }
</style>
