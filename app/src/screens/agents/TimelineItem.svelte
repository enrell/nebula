<script lang="ts">
  import { slide } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import type { Item } from '../../lib/types';
  import { markdown } from '../../lib/markdown';
  import { duration } from '../../lib/format';
  import Icon from '../../components/Icon.svelte';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import { app } from '../../lib/app.svelte';

  let { item, color, session = '' }: { item: Item; color: number; session?: string } = $props();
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

  const toolIcon: Record<string, string> = {
    bash: 'terminal', shell: 'terminal', read: 'file', write: 'pencil', edit: 'pencil', patch: 'pencil', grep: 'search', glob: 'search',
    webfetch: 'link', websearch: 'search', task: 'sparkle', todowrite: 'note', todo: 'note',
  };
  function iconFor(name = '') {
    if (name.startsWith('nebula_')) return name.includes('catalog') ? 'database' : name.includes('live') ? 'activity' : name.includes('playbook') ? 'book' : 'dot';
    const base = name.split(/[_.]/).pop()?.toLowerCase() ?? '';
    return toolIcon[base] ?? 'bolt';
  }
  function shortName(name = '') {
    return name.replace(/^nebula_/, '').replace(/_/g, ' ');
  }
  const input = $derived(item.input && typeof item.input === 'object' ? JSON.stringify(item.input, null, 2) : String(item.input ?? ''));
  const took = $derived(item.ended && item.time ? duration(item.ended - item.time) : '');
</script>

{#if item.kind === 'user'}
  <div class="user" class:queued={item.status === 'queued'}>
    <div class="who"><span class="label">You</span>{#if item.name}<span class="chip"><Icon name="sparkle" size={11} /> {item.name}</span>{/if}{#if item.status === 'queued'}<span class="chip warn">queued</span>{/if}</div>
    <div class="body">{item.text}</div>
  </div>
{:else if item.kind === 'text'}
  <div class="text" style="--c: var(--agent-{color % 8})">
    {#if item.streaming}
      <div class="md stream">{item.text}<span class="caret" aria-hidden="true"></span></div>
    {:else}
      <div class="md" bind:this={textEl}>{@html markdown(item.text ?? '')}</div>
      {#if session && others.length && (item.text ?? '').trim()}
        <div class="fwd" role="group" aria-label="Send this answer to another agent">
          <span class="faint">Send to</span>
          {#each others as o (o.session)}
            <button title="Add this answer (or the part you selected) to {o.letter} · {o.name}'s draft" onclick={() => forward(o.session)}><AgentBadge letter={o.letter} color={o.color} size={18} /></button>
          {/each}
        </div>
      {/if}
    {/if}
  </div>
{:else if item.kind === 'reasoning'}
  <div class="reasoning">
    <button class="row" onclick={() => (open = !open)} aria-expanded={open}>
      <Icon name={open ? 'chevron-down' : 'chevron-right'} size={13} />
      <span>{item.streaming ? 'Thinking…' : 'Thought'}</span>
      {#if took}<span class="faint">{took}</span>{/if}
    </button>
    {#if open || item.streaming}
      <div class="thought" transition:slide={{ duration: 180, easing: cubicOut }}>{item.text}</div>
    {/if}
  </div>
{:else if item.kind === 'tool' || item.kind === 'shell'}
  {@const st = item.status ?? 'running'}
  <div class="tool s-{st}">
    <button class="row" onclick={() => (open = !open)} aria-expanded={open}>
      <span class="ic">
        {#if st === 'running' || st === 'streaming'}<span class="spin" aria-label="running"></span>
        {:else if st === 'error'}<Icon name="x" size={13} />
        {:else}<Icon name={item.kind === 'shell' ? 'terminal' : iconFor(item.name)} size={13} />{/if}
      </span>
      <span class="tname">{item.kind === 'shell' ? 'shell' : shortName(item.name)}</span>
      <span class="ttitle mono ellipsis">{item.title || (st === 'streaming' ? 'preparing…' : '')}</span>
      {#if took}<span class="took faint mono">{took}</span>{/if}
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
    margin: 16px 0 4px;
    padding: 10px 14px 11px;
    border-radius: var(--radius-lg);
    background: var(--raised);
    box-shadow: var(--shadow-card);
  }
  .user.queued {
    opacity: 0.8;
    box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--needs) 45%, transparent);
  }
  .who {
    display: flex;
    align-items: center;
    gap: 8px;
    margin-bottom: 3px;
  }
  .body {
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    line-height: 1.55;
  }
  .chip {
    display: inline-flex;
    align-items: center;
    gap: 4px;
    padding: 0 6px;
    border-radius: 9px;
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
  .fwd {
    display: flex;
    align-items: center;
    gap: 4px;
    margin-top: 6px;
    font-size: var(--text-xs);
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .fwd .faint {
    margin-right: 2px;
  }
  .fwd button {
    display: inline-flex;
    padding: 2px;
    border-radius: 6px;
    transition: background var(--dur-1) var(--ease);
  }
  .fwd button:hover {
    background: var(--hover);
  }
  .text:hover .fwd,
  .fwd:focus-within {
    opacity: 1;
  }
  .md {
    line-height: 1.62;
    overflow-wrap: anywhere;
  }
  .stream {
    white-space: pre-wrap;
  }
  .md :global(p) {
    margin: 0 0 0.65em;
  }
  .md :global(p:last-child) {
    margin-bottom: 0;
  }
  .md :global(code) {
    font-family: var(--font-mono);
    font-size: 0.9em;
    padding: 0.1em 0.35em;
    border-radius: 4px;
    background: var(--bg-3);
  }
  .md :global(pre) {
    box-shadow: var(--shadow-card);
    margin: 0.5em 0 0.8em;
    padding: 10px 12px;
    border-radius: var(--radius);
    background: var(--raised);
    overflow-x: auto;
  }
  .md :global(pre code) {
    padding: 0;
    background: none;
    font-size: 12px;
    line-height: 1.55;
  }
  .md :global(ul),
  .md :global(ol) {
    margin: 0.2em 0 0.7em;
    padding-left: 1.4em;
  }
  .md :global(li) {
    margin: 0.15em 0;
  }
  .md :global(h1),
  .md :global(h2),
  .md :global(h3) {
    margin: 0.9em 0 0.4em;
    font-size: 1.04em;
    font-weight: 600;
    letter-spacing: -0.01em;
  }
  .md :global(a) {
    color: var(--accent);
  }
  .md :global(table) {
    border-collapse: collapse;
    margin: 0.4em 0 0.8em;
    font-size: 12.5px;
  }
  .md :global(th),
  .md :global(td) {
    border: 1px solid var(--line-2);
    padding: 4px 8px;
    text-align: left;
  }
  .md :global(blockquote) {
    margin: 0.4em 0;
    padding-left: 12px;
    border-left: 2px solid var(--line-3);
    color: var(--text-2);
  }
  .caret {
    display: inline-block;
    width: 7px;
    height: 1.05em;
    margin-left: 2px;
    vertical-align: -2px;
    border-radius: 1px;
    background: var(--c);
    animation: caret 1s steps(2) infinite;
  }
  @keyframes caret {
    50% {
      opacity: 0;
    }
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
  .row :global(.chev) {
    display: none;
    color: var(--text-3);
  }
  .row:hover :global(.chev),
  .row[aria-expanded='true'] :global(.chev) {
    display: inline-block;
  }
  .reasoning .row {
    font-size: var(--text-sm);
    color: var(--text-3);
    width: auto;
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
    border-radius: 5px;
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
    opacity: 0.8;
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
    margin: 6px 0;
    border-radius: var(--radius-lg);
    background: var(--raised);
  }
  .context .row {
    font-size: var(--text-sm);
  }
  .ctx {
    margin: 0 8px 8px;
  }
  .notice {
    display: flex;
    align-items: center;
    gap: 7px;
    padding: 4px 8px;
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
    margin: 6px 0;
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
