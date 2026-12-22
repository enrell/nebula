<script lang="ts">
  // Automations: tasks an agent runs on a schedule in a workspace (a morning recap of the case, a nightly load test, a
  // check for a new version of the app). Each run opens an agent with the task as its first message.
  import { fly } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { ago, until } from '../lib/format';
  import type { Automation, Schedule } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import Button from '../components/Button.svelte';
  import Dialog from '../components/Dialog.svelte';

  let all = $state<Automation[]>([]);
  let loading = $state(false);
  let tab = $state<'here' | 'all'>('here');
  let q = $state('');
  let now = $state(Date.now());
  $effect(() => {
    const t = setInterval(() => (now = Date.now()), 20_000);
    return () => clearInterval(t);
  });

  async function load() {
    loading = true;
    all = (await app.run<{ automations: Automation[] }>('automations.list'))?.automations ?? [];
    loading = false;
  }
  $effect(() => {
    void app.automationsRev;
    void load();
  });

  const here = $derived(all.filter((a) => a.workspace === app.ws?.dir));
  const list = $derived((tab === 'here' ? here : all).filter((a) => !q.trim() || `${a.name} ${a.prompt}`.toLowerCase().includes(q.trim().toLowerCase())));
  const name = (dir: string) => dir.split(/[\\/]/).filter(Boolean).pop() ?? dir;

  function when(s: Schedule) {
    if (s.kind === 'interval') return s.minutes % 60 === 0 ? `Every ${s.minutes / 60 === 1 ? 'hour' : `${s.minutes / 60} hours`}` : `Every ${s.minutes} minutes`;
    return `${s.kind === 'daily' ? 'Every day' : 'Weekdays'} at ${s.time}`;
  }

  // the editor
  const INVESTIGATION: { name: string; prompt: string; schedule: Schedule; hint: string }[] = [
    { name: 'Morning recap', hint: 'What changed in the case overnight, and what is still open', prompt: 'Read the case catalog and the other agents (nebula_catalog, nebula_agents). Write a short recap for the examiner: what changed since yesterday, which hypotheses are still open, which requests no one analyzed, and the next three things worth doing. Record the recap as a note in the catalog (key "recap").', schedule: { kind: 'weekdays', time: '09:00' } },
    { name: 'Nightly load test', hint: 'Run the load test again and record its measurement', prompt: 'Run the load test the case describes (see the measurements in the catalog for the command and the target), through the proxy, against the staging API only. Record the success rate and latency as a measurement (kind measurement), and tell the examiner on the live panel if the success rate dropped below the last run.', schedule: { kind: 'daily', time: '02:00' } },
    { name: 'New app version', hint: 'Check whether the app under investigation shipped a new version', prompt: "Check whether the app under investigation has a new version (the package name and the store or source are in the case catalog). If it does, download it to the workspace, compare its version, permissions and native libraries with the last one, and record what changed as a note (key \"app-version\").", schedule: { kind: 'daily', time: '08:00' } },
    { name: 'Watch a route', hint: 'Call a route and record when its answer changes', prompt: "Call the route the examiner named in the catalog as watched (kind route, field watch: true) with the session in the catalog, and compare the status and the shape of the answer with the last time. Record a request entry for each call, and a note on the live panel when something changed.", schedule: { kind: 'interval', minutes: 60 } },
  ];
  const WORK: typeof INVESTIGATION = [
    { name: 'Morning recap', hint: 'What changed since yesterday, and what is left', prompt: "Read the repository's log since yesterday, its open branches and the other agents (nebula_agents). Write a short recap: what changed, what is unfinished, and the next three things worth doing. Change nothing.", schedule: { kind: 'weekdays', time: '09:00' } },
    { name: 'Nightly checks', hint: 'Build, lint and test, and report only what broke', prompt: "Run this project's own checks (build, lint, types, tests). If everything passes, say so in one line. If something fails, find the change that broke it and explain the cause and the smallest fix. Change nothing.", schedule: { kind: 'daily', time: '02:00' } },
    { name: 'Dependencies', hint: 'Which ones are behind, and which updates matter', prompt: 'List the outdated dependencies of this project. For the ones with a security fix or a breaking change, say what it means here, with links to the release notes. Change nothing.', schedule: { kind: 'weekdays', time: '08:00' } },
  ];
  const GENERAL: typeof INVESTIGATION = [
    { name: 'Daily brief', hint: 'The news on a subject, with sources', prompt: 'Research what happened since yesterday about <subject>. Write five short items at most, each with its source linked, and say what you could not confirm.', schedule: { kind: 'daily', time: '08:00' } },
    { name: 'Study session', hint: 'Ten minutes on what you are learning', prompt: "Prepare a ten-minute study session on <subject>: three questions on what came before, one new idea with an example, one exercise. Keep the progress in this conversation's folder.", schedule: { kind: 'weekdays', time: '19:00' } },
  ];
  const TEMPLATES = $derived(app.mode === 'investigation' ? INVESTIGATION : app.mode === 'general' ? GENERAL : WORK);
  let editing = $state<Automation | null>(null);
  let pickTemplate = $state(false);
  let kind = $state<Schedule['kind']>('daily');
  let minutes = $state(60);
  let time = $state('09:00');

  function edit(a?: Partial<Automation>) {
    pickTemplate = false;
    editing = { id: '', name: '', prompt: '', schedule: { kind: 'daily', time: '09:00' }, workspace: app.ws?.dir ?? '', enabled: true, created: 0, by: '', runs: [], ...a } as Automation;
    kind = editing.schedule.kind;
    minutes = editing.schedule.kind === 'interval' ? editing.schedule.minutes : 60;
    time = editing.schedule.kind !== 'interval' ? editing.schedule.time : '09:00';
  }
  async function save() {
    if (!editing) return;
    const schedule: Schedule = kind === 'interval' ? { kind, minutes: Number(minutes) } : { kind, time };
    const r = await app.run('automations.put', { automation: { ...$state.snapshot(editing), schedule } });
    if (r) {
      editing = null;
      app.toast('ok', 'Automation saved');
    }
  }
  async function toggle(a: Automation) {
    await app.run('automations.put', { automation: { ...a, enabled: !a.enabled } });
  }
  async function remove(a: Automation) {
    await app.run('automations.remove', { id: a.id });
    app.toast('info', `Removed ${a.name}`, { label: 'Undo', run: () => void app.run('automations.put', { automation: a }) });
  }
  async function runNow(a: Automation) {
    await app.run('automations.run', { id: a.id });
  }
  function withAgent() {
    void app.quickAgent(undefined, `Help me set up an automation for this ${app.info.one}: ask me what it should do and how often, then set it up with the nebula_automation tool and tell me when it first runs.`);
    app.view = 'agents';
  }
</script>

<div class="page scroll" in:fly={{ y: 6, duration: 200, easing: cubicOut }}>
  <div class="wrap">
    <header class="top">
      <h1>Automations</h1>
      <button class="icon" aria-label="Reload" title="Reload" onclick={load} disabled={loading}><Icon name="refresh" size={14} /></button>
      <span class="grow"></span>
      <Button variant="cta" icon="plus" onclick={() => edit()} disabled={!app.ws}>New automation</Button>
    </header>

    <div class="banner">
      <Icon name="alert" size={15} />
      <span>Automations run while nebula is open, in their own workspace: each run opens an agent there with its task.</span>
      {#if !app.ws}<Button size="sm" variant="quiet" onclick={() => app.showHome()}>Open a workspace</Button>{/if}
    </div>

    <nav class="tabs" aria-label="Which automations">
      <button class:on={tab === 'here'} onclick={() => (tab = 'here')}><span>{app.mode === 'general' ? 'These conversations' : `This ${app.info.one}`}</span> <span class="n mono">{here.length}</span></button>
      <button class:on={tab === 'all'} onclick={() => (tab = 'all')}>All <span class="n mono">{all.length}</span></button>
    </nav>

    <div class="tools">
      <label class="search"><Icon name="search" size={13} /><span class="visually-hidden">Search automations</span><input bind:value={q} placeholder="Search automations" /></label>
    </div>

    {#if list.length}
      <ul class="list">
        {#each list as a (a.id)}
          {@const last = a.runs.at(-1)}
          <li class="row" class:off={!a.enabled}>
            <button class="switch" role="switch" aria-checked={a.enabled} aria-label="{a.enabled ? 'Pause' : 'Resume'} {a.name}" onclick={() => toggle(a)}><span></span></button>
            <div class="main">
              <div class="name">{a.name}{#if a.by && a.by !== 'examiner'}<span class="by faint">set up by agent {a.by}</span>{/if}</div>
              <div class="meta faint">
                <span>{when(a.schedule)}</span>
                {#if tab === 'all'}<span>· {name(a.workspace)}</span>{/if}
                {#if a.enabled && a.nextRun}<span>· next {a.nextRun <= now ? 'now' : until(a.nextRun, now)}</span>{/if}
                {#if last}<span class:bad={!!last.error}>· last {ago(last.time, now)}{last.error ? `: ${last.error}` : last.agent ? `, agent ${last.agent}` : ''}</span>{/if}
              </div>
            </div>
            <div class="acts">
              <button class="mini" onclick={() => runNow(a)} disabled={a.workspace !== app.ws?.dir} title={a.workspace !== app.ws?.dir ? `Runs in ${name(a.workspace)}: open it first` : 'Run it now'}><Icon name="play" size={12} /> Run now</button>
              <button class="mini" onclick={() => edit(a)} aria-label="Edit {a.name}"><Icon name="pencil" size={12} /></button>
              <button class="mini" onclick={() => remove(a)} aria-label="Remove {a.name}"><Icon name="trash" size={12} /></button>
            </div>
          </li>
        {/each}
      </ul>
    {:else}
      <div class="empty">
        <h2>{q.trim() ? 'No automation matches' : 'No automations yet'}</h2>
        <p class="faint">Start from a template, or describe the job and an agent sets it up with you.</p>
        <div class="row-btns">
          <Button variant="quiet" onclick={() => (pickTemplate = true)} disabled={!app.ws}>Browse templates</Button>
          <Button variant="quiet" onclick={withAgent} disabled={!app.ws}>Create with an agent</Button>
        </div>
      </div>
    {/if}
  </div>
</div>

<Dialog bind:open={pickTemplate} title="Start from a template" width={560}>
  <ul class="tpls">
    {#each TEMPLATES as t (t.name)}
      <li><button onclick={() => edit({ name: t.name, prompt: t.prompt, schedule: t.schedule })}><span class="tn">{t.name}</span><span class="faint">{t.hint}</span><span class="faint mono when">{when(t.schedule)}</span></button></li>
    {/each}
  </ul>
</Dialog>

{#if editing}
  <Dialog open={true} onclose={() => (editing = null)} title={editing.id ? 'Edit automation' : 'New automation'} width={560}>
    <form class="form" onsubmit={(e) => (e.preventDefault(), save())}>
      <div class="field"><label for="au-name">Name</label><input id="au-name" bind:value={editing.name} placeholder="Morning recap" /></div>
      <div class="field"><label for="au-task">Task <span class="faint">the first message of the agent each run opens</span></label><textarea id="au-task" rows="5" bind:value={editing.prompt} placeholder="Read the case catalog and write a recap of what changed…"></textarea></div>
      <div class="field">
        <span class="lbl">When</span>
        <div class="seg" role="radiogroup" aria-label="When">
          <button type="button" role="radio" aria-checked={kind === 'interval'} class:on={kind === 'interval'} onclick={() => (kind = 'interval')}>Every few minutes</button>
          <button type="button" role="radio" aria-checked={kind === 'daily'} class:on={kind === 'daily'} onclick={() => (kind = 'daily')}>Every day</button>
          <button type="button" role="radio" aria-checked={kind === 'weekdays'} class:on={kind === 'weekdays'} onclick={() => (kind = 'weekdays')}>Weekdays</button>
        </div>
        {#if kind === 'interval'}
          <label class="inline">Every <input type="number" min="5" step="5" bind:value={minutes} aria-label="Minutes" /> minutes</label>
        {:else}
          <label class="inline">At <input type="time" bind:value={time} aria-label="Time" /> <span class="faint">your local time</span></label>
        {/if}
      </div>
      <p class="faint small">Runs in {name(editing.workspace)}, while nebula has it open.</p>
      <div class="actions">
        <Button variant="ghost" onclick={() => (editing = null)}>Cancel</Button>
        <Button variant="cta" type="submit" disabled={!editing.name.trim() || !editing.prompt.trim()}>Save</Button>
      </div>
    </form>
  </Dialog>
{/if}

<style>
  .page {
    height: 100%;
    overflow-y: auto;
  }
  .wrap {
    width: min(1240px, calc(100% - 96px));
    margin: 0 auto;
    padding: 28px 0 60px;
  }
  .top {
    display: flex;
    align-items: center;
    gap: 10px;
    margin-bottom: 20px;
  }
  h1 {
    margin: 0;
    font-size: 20px;
    font-weight: 400;
    letter-spacing: -0.01em;
  }
  .grow {
    flex: 1;
  }
  .icon {
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .icon:hover {
    background: var(--hover);
  }
  .banner {
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 12px 14px;
    border-radius: var(--radius);
    background: color-mix(in srgb, var(--cta) 6%, var(--bg));
    color: var(--text);
    font-size: 12.5px;
    font-weight: 600;
  }
  .banner :global(.icon) {
    color: var(--cta);
  }
  .banner span {
    flex: 1;
  }
  .tabs {
    display: flex;
    gap: 18px;
    margin: 26px 0 14px;
    border-bottom: 1px solid var(--line);
  }
  .tabs button {
    position: relative;
    height: 34px;
    padding: 0 2px;
    border: 0;
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .tabs button.on {
    color: var(--text);
  }
  .tabs button.on::after {
    content: '';
    position: absolute;
    left: 0;
    right: 0;
    bottom: -1px;
    height: 2px;
    background: var(--cta);
  }
  .n {
    margin-left: 4px;
    font-size: 11px;
    color: var(--text-3);
  }
  .tools {
    display: flex;
    gap: 8px;
    margin-bottom: 18px;
  }
  .search {
    display: flex;
    align-items: center;
    gap: 8px;
    width: 300px;
    height: 26px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-3);
  }
  .search input {
    flex: 1;
    min-width: 0;
    border: 0;
    outline: none;
    background: transparent;
    color: var(--text);
    font-size: var(--text-sm);
  }
  .search input:focus-visible {
    box-shadow: none;
  }
  .list {
    list-style: none;
    margin: 0;
    padding: 0;
    border: 1px solid var(--line);
    border-radius: var(--radius);
  }
  .row {
    display: flex;
    align-items: center;
    gap: 14px;
    padding: 12px 14px;
  }
  .row + .row {
    border-top: 1px solid var(--line);
  }
  .row.off .main {
    opacity: 0.55;
  }
  .main {
    flex: 1;
    min-width: 0;
  }
  .name {
    display: flex;
    align-items: baseline;
    gap: 10px;
    font-weight: 500;
  }
  .by {
    font-size: var(--text-xs);
    font-weight: 400;
  }
  .meta {
    display: flex;
    flex-wrap: wrap;
    gap: 5px;
    font-size: var(--text-sm);
  }
  .bad {
    color: var(--bad);
  }
  .acts {
    display: flex;
    gap: 6px;
  }
  .mini {
    display: flex;
    align-items: center;
    gap: 5px;
    height: 26px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    font-size: var(--text-sm);
  }
  .mini:hover:not(:disabled) {
    border-color: var(--line-3);
  }
  .mini:disabled {
    opacity: 0.45;
  }
  .switch {
    position: relative;
    width: 34px;
    height: 18px;
    border: 0;
    border-radius: 9px;
    background: var(--bg-4);
    flex: none;
  }
  .switch span {
    position: absolute;
    top: 3px;
    left: 3px;
    width: 12px;
    height: 12px;
    border-radius: 50%;
    background: var(--text-2);
    transition: transform var(--dur-2) var(--spring);
  }
  .switch[aria-checked='true'] {
    background: var(--cta);
  }
  .switch[aria-checked='true'] span {
    transform: translateX(16px);
    background: white;
  }
  .empty {
    display: flex;
    flex-direction: column;
    align-items: center;
    padding: 48px 0;
    text-align: center;
  }
  .empty h2 {
    margin: 0 0 6px;
    font-size: var(--text-lg);
    font-weight: 500;
  }
  .empty p {
    margin: 0 0 16px;
  }
  .row-btns {
    display: flex;
    gap: 8px;
  }
  .tpls {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .tpls button {
    width: 100%;
    display: grid;
    grid-template-columns: 1fr auto;
    gap: 2px 12px;
    padding: 10px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    text-align: left;
  }
  .tpls button:hover {
    border-color: var(--text-3);
  }
  .tn {
    font-weight: 500;
  }
  .tpls .faint:not(.when) {
    grid-column: 1;
    font-size: var(--text-sm);
  }
  .when {
    grid-row: 1;
    grid-column: 2;
    font-size: 11px;
  }
  .form {
    display: flex;
    flex-direction: column;
    gap: 14px;
  }
  .field {
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .field label,
  .lbl {
    font-weight: 500;
  }
  .field input,
  .field textarea {
    padding: 7px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    resize: vertical;
  }
  .seg {
    display: inline-flex;
    align-self: flex-start;
    gap: 2px;
    padding: 2px;
    border-radius: var(--radius);
    background: var(--raised);
  }
  .seg button {
    height: 26px;
    padding: 0 10px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .seg button.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .inline {
    display: flex !important;
    align-items: center;
    gap: 8px;
    font-weight: 400 !important;
  }
  .inline input {
    width: 110px;
  }
  .small {
    margin: 0;
    font-size: var(--text-sm);
  }
  .actions {
    display: flex;
    justify-content: flex-end;
    gap: 8px;
  }
</style>
