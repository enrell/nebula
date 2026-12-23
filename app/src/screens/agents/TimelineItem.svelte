<script lang="ts">
  import { slide } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import type { Item } from '../../lib/types';
  import Markdown from '../../components/Markdown.svelte';
  import Streamed from '../../components/Streamed.svelte';
  import { called, duration, plainText } from '../../lib/format';
  import Icon from '../../components/Icon.svelte';
  import Thumb from '../../components/media/Thumb.svelte';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import { copy } from '../../lib/export';
  import { isSubagent, toolBase, toolLabel } from '../../lib/engine';
  import { app } from '../../lib/app.svelte';
  import { mediaPaths } from '../../lib/media';
  import Media from '../../components/media/Media.svelte';
  import HeldHint from './HeldHint.svelte';

  // held: the agent waits for it, and it can go on in the background instead
  let { item, color, session = '', held = false }: { item: Item; color: number; session?: string; held?: boolean } = $props();
  let textEl: HTMLDivElement | undefined = $state();

  // an answer (or the part of it you selected) quoted into another agent's draft
  const others = $derived(app.agents.filter((a) => a.session !== session));
  function forward(to: string) {
    const from = app.agentBy(session);
    const sel = window.getSelection();
    const picked = sel && textEl && !sel.isCollapsed && textEl.contains(sel.anchorNode) ? sel.toString().trim() : '';
    let body = picked || (item.text ?? '').trim();
    if (body.length > 4000) body = `${body.slice(0, 4000)}…`;
    const quote = body.split('\n').map((l) => `> ${l}`).join('\n');
    app.ask(to, `${from ? `${from.letter} (${from.name}) wrote` : 'Another agent wrote'}${picked ? ', in part' : ''}:\n${quote}\n\n`);
  }
  let open = $state(false);
  let copied = $state(false);
  async function copyAnswer() {
    copied = await copy(item.text ?? '');
    if (!copied) return app.toast('error', 'Could not copy the answer');
    setTimeout(() => (copied = false), 1500);
  }
  // written before the eyes: it ends a little after its last character came
  // svelte-ignore state_referenced_locally
  let live = $state(!!item.streaming);
  $effect(() => {
    if (item.streaming) live = true;
  });
  // svelte-ignore state_referenced_locally
  const ran = item.status === 'running' || item.status === 'streaming';
  let thought: HTMLDivElement | undefined = $state();
  $effect(() => {
    void item.text;
    if (item.streaming && thought) thought.scrollTop = thought.scrollHeight;
  });

  const toolIcon: Record<string, string> = {
    bash: 'terminal', shell: 'terminal', read: 'file', write: 'pencil', edit: 'pencil', patch: 'pencil', grep: 'search', glob: 'search',
    webfetch: 'link', websearch: 'search', todowrite: 'note', todo: 'note', multiedit: 'pencil', notebookedit: 'pencil', skill: 'bolt', toolsearch: 'search',
  };
  function iconFor(name = '') {
    name = toolBase(name);
    if (name.startsWith('nebula_')) return name.includes('catalog') ? 'database' : name.includes('playbook') ? 'book' : 'dot';
    const base = name.split(/[_.]/).pop()?.toLowerCase() ?? '';
    return toolIcon[base] ?? 'bolt';
  }
  function shortName(name = '') {
    return toolLabel(name);
  }
  const input = $derived(item.input && typeof item.input === 'object' ? JSON.stringify(item.input, null, 2) : String(item.input ?? ''));
  const pictures = $derived((item.files ?? []).filter((f) => f.image));
  // the board's agents go back through their task, and a subagent with the agent that launched it
  const agent = $derived(app.agentBy(session));
  const back = $derived(item.kind === 'user' && item.status !== 'queued' && !!agent && !agent.task);
  let going = $state(false);
  async function goBack() {
    going = true;
    await app.goBack(session, item);
    going = false;
  }
  const took = $derived(item.ended && item.time ? duration(item.ended - item.time) : '');
</script>

{#if item.kind === 'user'}
  <div class="user" class:queued={item.status === 'queued'}>
    {#if item.name || item.status === 'queued'}<div class="who">{#if item.name}<span class="chip"><Icon name="sparkle" size={11} /> {item.name}</span>{/if}{#if item.status === 'queued'}<span class="chip warn">queued</span>{/if}</div>{/if}
    {#if item.text}<div class="body">{item.text}</div>{/if}
    {#if item.files?.length}
      <div class="files">
        {#each item.files as f, i (i)}
          {#if f.image}
            <figure class="shot" class:with={!!f.comment}>
              <Thumb src={f.image} name={f.name} size={96} onopen={() => (app.picture = { sent: pictures, index: pictures.indexOf(f) })} />
              {#if f.comment}<figcaption>{f.comment}</figcaption>{/if}
            </figure>
          {:else}
            <span class="fchip" title={f.uri ?? f.name}><Icon name={f.uri ? 'file' : 'link'} size={11} /> <span class="ellipsis">{f.name}</span></span>
          {/if}
        {/each}
      </div>
    {/if}
    {#if back}<button class="act back" aria-label="Go back to before this message" title="Go back to before this message" disabled={going} onclick={goBack}><Icon name="undo" size={13} /></button>{/if}
  </div>
{:else if item.kind === 'text'}
  <div class="text" style="--c: var(--agent-{color % 8})">
    {#if item.streaming || live}
      <Streamed text={item.text ?? ''} streaming={!!item.streaming} onend={() => (live = false)} />
    {:else}
      <Markdown text={item.text ?? ''} bind:el={textEl} />
      {#if session}<Media paths={mediaPaths(item.text ?? '')} {session} />{/if}
      {#if (item.text ?? '').trim()}
      <div class="acts">
        <button class="act" aria-label="Copy this answer" title="Copy it as Markdown" onclick={copyAnswer}><Icon name={copied ? 'check' : 'copy'} size={13} /></button>
        {#if session && others.length}
        <div class="fwd" role="group" aria-label="Send this answer to another agent">
          <span class="faint">Send to</span>
          {#each others as o (o.session)}
            <button title="Add this answer (or the part you selected) to {called(o)}'s draft" onclick={() => forward(o.session)}><AgentBadge letter={o.letter} color={o.color} size={18} /></button>
          {/each}
        </div>
        {/if}
      </div>
      {/if}
    {/if}
  </div>
{:else if item.kind === 'reasoning'}
  <!-- a model can keep its thinking to itself: then there is how long it took, and nothing to open -->
  {@const words = !!(item.text ?? '').trim()}
  {#if words || item.streaming || (item.ended ?? 0) - item.time >= 1000}
    <div class="reasoning">
      <button class="row" onclick={() => (open = !open)} aria-expanded={words ? open : undefined} disabled={!words} title={words || item.streaming ? undefined : 'The model did not share what it thought'}>
        <span class="tw" class:shine={item.streaming}>{item.streaming ? 'Thinking…' : 'Thought'}</span>
        {#if took}<span class="faint">for {took}</span>{/if}
        {#if words}<Icon name={open ? 'chevron-down' : 'chevron-right'} size={13} class="chev" />{/if}
      </button>
      {#if words && (open || item.streaming)}
        <div class="thought" class:now={item.streaming && !open} bind:this={thought} transition:slide={{ duration: 180, easing: cubicOut }}>{#if live}<Streamed text={item.text ?? ''} streaming={!!item.streaming} plain onend={() => (live = false)} />{:else}{item.text}{/if}</div>
      {/if}
    </div>
  {/if}
{:else if item.kind === 'tool' && isSubagent(item.name)}
  <!-- a subagent it launched: its state, and a click opens its conversation -->
  {@const inp = (item.input ?? {}) as { description?: string; agent?: string; subagent_type?: string }}
  {@const found = item.child ? app.subOf(item.child) : null}
  {@const st = found?.sub.status ?? (item.status === 'error' ? 'failed' : item.child ? 'running' : 'starting')}
  {@const spent = found ? (found.sub.completed ?? Date.now()) - found.sub.started : 0}
  <button class="subrow s-{st}" class:landed={ran} disabled={!item.child} onclick={() => item.child && app.openSub(item.child)} title={item.child ? 'Open its conversation' : ''}>
    <span class="ic">
      {#if st === 'running' || st === 'starting'}<span class="spin" aria-label="running"></span>
      {:else if st === 'completed'}<Icon name="check" size={13} />
      {:else}<Icon name="x" size={13} />{/if}
    </span>
    <span class="subtext">
      <span class="subtitle"><span class="ellipsis">{inp.description || found?.sub.title || 'Subagent'}</span><span class="faint kind">{found?.sub.agent || inp.agent || inp.subagent_type || 'subagent'}</span></span>
      <span class="faint substate">{st === 'completed' ? 'Completed' : st === 'running' || st === 'starting' ? 'Running' : st === 'cancelled' ? 'Cancelled' : 'Failed'}{#if item.error} · {item.error}{/if}</span>
    </span>
    {#if held}<HeldHint />{/if}
    {#if spent > 0}<span class="took faint mono">{duration(spent)}</span>{/if}
  </button>
{:else if item.kind === 'context' && (item.text ?? '').startsWith('<background-result')}
  <!-- work that ran in the background came back: a subagent opens to its conversation; a command shows its output -->
  {@const raw = item.text ?? ''}
  {@const head = raw.slice(0, raw.indexOf('>') + 1)}
  {@const at = Object.fromEntries([...head.matchAll(/([\w-]+)="([^"]*)"/g)].map((m) => [m[1], plainText(m[2])]))}
  {@const what = (at.description || item.name || '').replace(/\s+/g, ' ').trim()}
  {@const body = raw.slice(head.length).replace(/<\/background-result>\s*$/, '').trim()}
  {#if (at.kind ?? 'subagent') === 'subagent'}
    <button class="received" onclick={() => at.sessionID && app.openSub(at.sessionID)} disabled={!at.sessionID || !app.subOf(at.sessionID)} title={what}>
      <span class="rlabel">Received result for</span> <span class="rwhat faint ellipsis">{what || 'a subagent'}</span>
    </button>
  {:else}
    <div class="context">
      <button class="received" onclick={() => (open = !open)} aria-expanded={open} title={what}>
        <span class="rlabel">{at.kind === 'shell' || at.kind === 'bash' ? 'Background command' : `Background ${at.kind}`}{at.state ? ` ${at.state}` : ' done'}</span>
        <span class="rwhat faint mono ellipsis">{what}</span>
        <Icon name={open ? 'chevron-down' : 'chevron-right'} size={13} />
      </button>
      {#if open}<pre class="ctx mono scroll" transition:slide={{ duration: 180 }}>{what ? `$ ${what}\n\n` : ''}{body || '(no output)'}</pre>{/if}
    </div>
  {/if}
{:else if item.kind === 'tool' || item.kind === 'shell'}
  {@const st = item.status ?? 'running'}
  <div class="tool s-{st}" class:landed={ran}>
    <button class="row" onclick={() => (open = !open)} aria-expanded={open}>
      <span class="ic">
        {#if st === 'running' || st === 'streaming'}<span class="spin" aria-label="running"></span>
        {:else if st === 'error'}<Icon name="x" size={13} />
        {:else}<Icon name={item.kind === 'shell' ? 'terminal' : iconFor(item.name)} size={13} />{/if}
      </span>
      <span class="tname">{item.kind === 'shell' ? 'shell' : shortName(item.name)}</span>
      <span class="ttitle mono ellipsis">{item.title || (st === 'streaming' ? 'preparing…' : '')}</span>
      {#if held}<HeldHint />{/if}
      {#if took || (st === 'streaming' && item.text)}<span class="took faint mono">{took || item.text}</span>{/if}
      <Icon name={open ? 'chevron-down' : 'chevron-right'} size={13} class="chev" />
    </button>
    {#if open}
      <div class="detail" transition:slide={{ duration: 180, easing: cubicOut }}>
        {#if input && input !== '{}' && input !== 'null'}
          <div class="label">Input</div>
          <pre class="mono scroll">{input}</pre>
        {/if}
        {#if item.error}
          <div class="label">Error</div>
          <pre class="mono err scroll">{item.error}</pre>
        {/if}
        {#if item.output}
          <div class="label">Output</div>
          <pre class="mono scroll">{item.output}</pre>
        {/if}
      </div>
    {/if}
  </div>
{:else if item.kind === 'context' && item.name === 'moved to another folder'}
  <div class="notice"><Icon name="folder" size={13} /> <span class="selectable">{item.text}</span></div>
{:else if item.kind === 'context' && (item.text ?? '').startsWith('User requested that active blocking work be moved')}
  <!-- what opencode tells the agent when the person does that -->
  <div class="notice"><Icon name="activity" size={13} /> You moved what it was waiting for to the background</div>
{:else if item.kind === 'context'}
  <div class="context">
    <button class="row" onclick={() => (open = !open)} aria-expanded={open}>
      <Icon name="link" size={13} />
      <span>Context{#if item.name}<span class="faint"> · {item.name}</span>{/if}</span>
      {#if item.status === 'queued'}<span class="chip warn">queued</span>{/if}
      <Icon name={open ? 'chevron-down' : 'chevron-right'} size={13} class="chev" />
    </button>
    {#if open}<pre class="ctx mono scroll" transition:slide={{ duration: 180 }}>{item.text}</pre>{/if}
  </div>
{:else if item.kind === 'skill'}
  <div class="notice"><Icon name="sparkle" size={13} /> Skill <strong>{item.name}</strong> loaded into the session</div>
{:else if item.kind === 'error'}
  <div class="error"><Icon name="alert" size={14} /><span>{item.text}</span></div>
{:else}
  <div class="notice">{item.text}</div>
{/if}

<style>
  .user {
    position: relative;
    margin: 16px -12px 4px;
    padding: 10px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bubble);
  }
  .user.queued {
    border-color: color-mix(in srgb, var(--needs) 45%, transparent);
  }
  .who {
    display: flex;
    align-items: center;
    gap: 8px;
    margin-bottom: 3px;
  }
  .files {
    display: flex;
    flex-wrap: wrap;
    align-items: flex-end;
    gap: 6px;
    margin-top: 8px;
  }
  .shot {
    display: flex;
    gap: 12px;
    margin: 0;
  }
  /* one with a comment has a line of its own */
  .shot.with {
    width: 100%;
  }
  figcaption {
    min-width: 0;
    font-family: var(--font-content);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    line-height: 1.5;
  }
  .fchip {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    max-width: 280px;
    height: 22px;
    padding: 0 7px;
    border-radius: var(--radius);
    background: var(--bg-4);
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .body {
    font-family: var(--font-content);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    line-height: 1.55;
  }
  .chip {
    display: inline-flex;
    align-items: center;
    gap: 4px;
    padding: 0 6px;
    border-radius: var(--radius);
    font-size: 10.5px;
    font-weight: 500;
    line-height: 17px;
    color: var(--text-2);
    background: var(--bg-4);
  }
  .chip.warn {
    color: var(--warn);
    background: var(--warn-bg);
  }
  .text {
    position: relative;
    padding: 2px 0;
  }
  .subrow {
    width: calc(100% + 16px);
    display: flex;
    align-items: flex-start;
    gap: 6px;
    margin: 2px -8px;
    padding: 6px 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    color: var(--text-2);
  }
  .subrow:not(:disabled):hover {
    background: var(--hover);
  }
  .subrow .ic {
    display: grid;
    place-items: center;
    width: 14px;
    height: 20px;
    flex: none;
    background: none;
    border-radius: 0;
  }
  .subrow.s-completed .ic {
    color: var(--ok);
  }
  .subrow.s-failed .ic,
  .subrow.s-cancelled .ic {
    color: var(--bad);
  }
  .subtext {
    flex: 1;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: 1px;
  }
  .subtitle {
    display: flex;
    align-items: baseline;
    gap: 10px;
    min-width: 0;
    color: var(--text);
    font-weight: 500;
  }
  .kind,
  .substate {
    font-size: var(--text-xs);
    font-weight: 400;
  }
  .received {
    display: flex;
    align-items: center;
    gap: 5px;
    width: 100%;
    min-width: 0;
    margin: 4px 0;
    padding: 2px 0;
    border: 0;
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
    text-align: left;
    white-space: nowrap;
  }
  .rlabel {
    flex: none;
  }
  .rwhat {
    min-width: 0;
    flex: 0 1 auto;
  }
  .received:not(:disabled):hover .rwhat {
    color: var(--text);
    text-decoration: underline;
  }
  .fwd {
    display: flex;
    align-items: center;
    gap: 4px;
    font-size: var(--text-xs);
  }
  .acts {
    display: flex;
    align-items: center;
    gap: 10px;
    min-height: 24px;
    margin-top: 4px;
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .act {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    margin-left: -6px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  /* over the corner, on the message's own fill: the text under it is read when the pointer is elsewhere */
  .back {
    position: absolute;
    top: 6px;
    right: 6px;
    margin: 0;
    background: var(--bubble);
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .user:hover .back,
  .back:focus-visible {
    opacity: 1;
  }
  .act:hover {
    background: var(--hover);
    color: var(--text);
  }
  .fwd .faint {
    margin-right: 2px;
  }
  .fwd button {
    display: inline-flex;
    padding: 2px;
    border: 0;
    background: transparent;
    border-radius: var(--radius);
    transition: background var(--dur-1) var(--ease);
  }
  .fwd button:hover {
    background: var(--hover);
  }
  .text:hover .acts,
  .acts:focus-within {
    opacity: 1;
  }
  /* the row's hover fill reaches past the column; its text lines up with the prose and the code blocks */
  .row {
    width: calc(100% + 16px);
    margin-inline: -8px;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 5px 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    color: var(--text-2);
    min-width: 0;
  }
  .row:hover {
    background: var(--hover);
    color: var(--text);
  }
  /* its place is kept, so nothing moves when it shows */
  .row :global(.chev) {
    flex: none;
    color: var(--text-3);
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .row:hover :global(.chev),
  .row:focus-visible :global(.chev),
  .row[aria-expanded='true'] :global(.chev) {
    opacity: 1;
  }
  .reasoning .row {
    font-size: var(--text-sm);
    color: var(--text-3);
    width: auto;
  }
  .reasoning .tw {
    color: var(--text-2);
  }
  .thought {
    margin: 2px 0 6px 22px;
    padding-left: 12px;
    border-left: 1px solid var(--line-2);
    color: var(--text-3);
    font-size: 12.5px;
    line-height: 1.55;
    white-space: pre-wrap;
    max-height: 320px;
    overflow: auto;
  }
  /* while it thinks: its last lines */
  .thought.now {
    max-height: 118px;
    overflow: hidden;
    mask-image: linear-gradient(transparent, black 28px);
  }
  .tool {
    border-radius: var(--radius);
  }
  .tool .row {
    font-size: 12.5px;
  }
  .ic {
    display: grid;
    place-items: center;
    width: 20px;
    height: 20px;
    border-radius: var(--radius);
    background: var(--bg-3);
    color: var(--text-2);
    flex: none;
  }
  .s-error .ic {
    background: var(--bad-bg);
    color: var(--bad);
  }
  .s-completed .ic {
    color: var(--text-2);
  }
  /* what ended while one looked: its mark lands */
  .landed .ic > :global(.icon) {
    animation: land var(--dur-3) var(--spring);
  }
  @keyframes land {
    from {
      opacity: 0;
      transform: scale(0.4);
    }
  }
  .spin {
    width: 10px;
    height: 10px;
    border-radius: 50%;
    border: 1.5px solid var(--line-3);
    border-top-color: var(--accent);
    animation: spin 0.7s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .tname {
    flex: none;
    font-weight: 500;
    color: var(--text-2);
  }
  .ttitle {
    flex: 1;
    min-width: 0;
    color: var(--text-3);
    font-size: 11.5px;
  }
  .took {
    font-size: 11px;
    font-variant-numeric: tabular-nums;
  }
  .detail {
    margin: 2px 0 8px 36px;
    display: flex;
    flex-direction: column;
    gap: 4px;
  }
  pre {
    margin: 0 0 6px;
    padding: 9px 11px;
    max-height: 320px;
    border-radius: var(--radius);
    background: var(--raised);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    line-height: 1.5;
    color: var(--text-2);
  }
  pre.err {
    color: var(--bad);
    background: var(--bad-bg);
    border-color: transparent;
  }
  .context {
    margin: 6px -8px;
    border-radius: var(--radius);
    background: var(--raised);
  }
  .context .row {
    width: 100%;
    margin: 0;
    font-size: var(--text-sm);
  }
  .context .received {
    margin: 0;
    padding: 5px 8px;
  }
  .ctx {
    margin: 0 8px 8px;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    max-height: 360px;
    overflow-y: auto;
  }
  .notice {
    display: flex;
    align-items: center;
    gap: 7px;
    padding: 4px 0;
    font-size: var(--text-sm);
    color: var(--text-3);
  }
  .notice strong {
    color: var(--text-2);
    font-weight: 500;
  }
  .error {
    display: flex;
    gap: 8px;
    align-items: flex-start;
    margin: 6px -12px;
    padding: 9px 12px;
    border-radius: var(--radius);
    background: var(--bad-bg);
    color: var(--bad);
    font-size: 12.5px;
    overflow-wrap: anywhere;
  }
  .error :global(.icon) {
    margin-top: 2px;
  }
</style>
