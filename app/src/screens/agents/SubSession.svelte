<script lang="ts">
  // A subagent's conversation, inside its agent: a breadcrumb back to the agent, what the subagent did, and a box to
  // send it a follow-up (opencode passes it on while it runs, or starts its next round)
  import { fly } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import { elsewhere } from '../../lib/keys';
  import { duration, tokens } from '../../lib/format';
  import { copy, timelineMarkdown } from '../../lib/export';
  import { programName } from '../../lib/engine';
  import type { Agent, Sub } from '../../lib/types';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import Icon from '../../components/Icon.svelte';
  import ShowTools from './ShowTools.svelte';
  import { Follow } from '../../lib/follow.svelte';
  import TimelineItem from './TimelineItem.svelte';

  let { agent, sub }: { agent: Agent; sub: Sub } = $props();
  const items = $derived(app.timelines[sub.session] ?? []);
  const running = $derived(sub.status === 'running' || sub.activity.state === 'working');
  let menu = $state(false);
  const text = $derived(app.drafts[sub.session] ?? '');
  const follow = new Follow();
  // its own parent, when it was launched by another subagent
  const parentSub = $derived(sub.parent !== agent.session ? agent.subagents.find((s) => s.session === sub.parent) : null);

  async function send() {
    const t = text.trim();
    if (!t) return;
    const to = sub.session;
    app.drafts[to] = '';
    if ((await app.run('agent.prompt', { session: to, text: t })) === null) app.drafts[to] = t;
  }
  async function copyIt(what: string, value: string) {
    menu = false;
    const ok = await copy(value);
    app.toast(ok ? 'ok' : 'error', ok ? `${what} copied` : `Could not copy the ${what.toLowerCase()}`);
  }
</script>

<section class="sub" style="--c: var(--agent-{agent.color % 8})" aria-label="Subagent {sub.title}" in:fly={{ x: 10, duration: 180, easing: cubicOut }}>
  <header class="head">
    <nav class="crumbs" aria-label="Where you are">
      <button class="crumb" onclick={() => (app.sub = null)} title="Back to {agent.name} (Esc)">
        <AgentBadge letter={agent.letter} color={agent.color} size={18} /> <span class="ellipsis">{agent.name}</span>
      </button>
      {#if parentSub}
        <Icon name="chevron-right" size={13} />
        <button class="crumb" onclick={() => app.openSub(parentSub.session)}><span class="ellipsis">{parentSub.title}</span></button>
      {/if}
      <Icon name="chevron-right" size={13} />
      <span class="here">
        <Icon name="sparkle" size={13} />
        <span class="ellipsis"><span class="faint kind">{sub.agent || 'Subagent'}:</span> {sub.description || sub.title}</span>
        <span class="more-wrap">
          <button class="icon-btn" aria-label="Subagent menu" aria-expanded={menu} onclick={() => (menu = !menu)}><Icon name="more" size={15} /></button>
          {#if menu}
            <div class="menu" role="menu" transition:fly={{ y: -4, duration: 120 }}>
              <button role="menuitem" onclick={() => copyIt('Session ID', sub.session)}><Icon name="copy" size={14} /> Copy session ID</button>
              <button role="menuitem" onclick={() => copyIt('Working directory', app.ws?.dir ?? '')}><Icon name="folder" size={14} /> Copy working directory</button>
              <button role="menuitem" onclick={() => copyIt('Conversation', timelineMarkdown(`${sub.agent}: ${sub.description || sub.title}`, items))}><Icon name="note" size={14} /> Copy as Markdown</button>
              <div class="sep"></div>
              <button role="menuitem" onclick={() => ((menu = false), app.loadTimeline(sub.session, true))}><Icon name="refresh" size={14} /> Reload conversation</button>
              {#if running}<button role="menuitem" class="danger" onclick={() => ((menu = false), app.run('agent.interrupt', { session: sub.session }))}><Icon name="stop" size={14} /> Stop it</button>{/if}
            </div>
          {/if}
        </span>
      </span>
    </nav>
    <span class="meta faint">
      {#if running}<span class="spin" aria-hidden="true"></span> Running{:else}{sub.status === 'completed' ? 'Completed' : sub.status}{/if}
      {#if sub.completed}· {duration(sub.completed - sub.started)}{/if}
      {#if sub.activity.tokens}<span class="tok">· {tokens(sub.activity.tokens)} tok</span>{/if}
    </span>
    <ShowTools />
  </header>

  <div class="scroll body" use:follow.attach>
    <div class="inner">
      {#if !items.length}
        <p class="faint empty">{app.timelineLoading[sub.session] ? 'Loading its conversation…' : 'Nothing yet.'}</p>
      {/if}
      {#each items as item (item.id)}
        <TimelineItem {item} color={agent.color} />
      {/each}
    </div>
  </div>

  {#if agent.engine !== 'opencode'}
    <p class="faint only">{programName(agent.engine)} runs its subagents by itself: write to <button onclick={() => (app.sub = null)}>{agent.name}</button> to steer it.</p>
  {:else}
  <form class="box" data-act onsubmit={(e) => (e.preventDefault(), send())}>
    <label class="visually-hidden" for="sub-msg">Message to the subagent</label>
    <textarea id="sub-msg" rows="1" bind:value={() => text, (v) => (app.drafts[sub.session] = v)} placeholder={running ? 'A follow-up: it gets it while it works' : 'A follow-up: it starts another round'} onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && (e.preventDefault(), send())}></textarea>
    <button class="send" type="submit" aria-label="Send" disabled={!text.trim()}><Icon name="arrow" size={14} /></button>
  </form>
  {/if}
</section>

<svelte:window onkeydown={(e) => e.key === 'Escape' && !elsewhere(e) && (menu ? (menu = false) : (app.sub = null))} onclick={(e) => menu && !e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains('more-wrap')) && (menu = false)} />

<style>
  .only {
    width: 100%;
    max-width: 792px;
    margin: 0 auto;
    padding: 10px 24px 16px;
    font-size: var(--text-sm);
  }
  .only button {
    padding: 0;
    border: 0;
    background: none;
    color: var(--text);
    text-decoration: underline;
    text-underline-offset: 2px;
  }
  .sub {
    container: sub / inline-size;
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
  }
  .head {
    display: flex;
    align-items: center;
    gap: 12px;
    height: 44px;
    flex: none;
    padding: 0 14px 0 calc(14px + var(--lead, 0px));
  }
  .crumbs {
    flex: 1;
    min-width: 0;
    display: flex;
    align-items: center;
    gap: 6px;
    color: var(--text-3);
  }
  .crumb {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    flex: 0 1 auto;
    min-width: 72px;
    max-width: 220px;
    height: 28px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
  }
  .crumb:hover {
    background: var(--hover);
    color: var(--text);
  }
  .here {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    flex: 0 1 auto;
    min-width: 96px;
    height: 28px;
    color: var(--text);
    font-weight: 500;
  }
  .more-wrap {
    position: relative;
  }
  .icon-btn {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .icon-btn:hover {
    background: var(--hover);
    color: var(--text);
  }
  .menu {
    position: absolute;
    top: 30px;
    left: 0;
    z-index: 20;
    min-width: 230px;
    padding: 5px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
  }
  .menu button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 10px;
    height: 32px;
    padding: 0 10px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
    font-weight: 400;
  }
  .menu button:hover {
    background: var(--hover);
  }
  .menu .danger {
    color: var(--bad);
  }
  .sep {
    height: 1px;
    margin: 5px 4px;
    background: var(--line);
  }
  .meta {
    display: inline-flex;
    flex: none;
    align-items: center;
    gap: 6px;
    font-size: var(--text-sm);
    white-space: nowrap;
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
  .body {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    overflow-x: hidden;
  }
  .inner {
    max-width: 792px;
    margin: 0 auto;
    padding: 20px 24px 32px;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .empty {
    padding: 40px 0;
    text-align: center;
  }
  .box {
    display: flex;
    align-items: flex-end;
    gap: 8px;
    width: min(768px, calc(100% - 24px));
    margin: 0 auto 16px;
    padding: 7px 8px 7px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--field);
    transition: border-color var(--dur-1) var(--ease);
  }
  .box:focus-within {
    border-color: var(--accent);
  }
  textarea {
    flex: 1;
    min-height: 28px;
    max-height: 160px;
    padding: 5px 0;
    border: 0;
    outline: none;
    resize: none;
    background: transparent;
    color: var(--text);
    font: inherit;
    field-sizing: content;
  }
  textarea:focus-visible {
    box-shadow: none;
  }
  .send {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    margin-bottom: 2px;
    border: 0;
    border-radius: var(--radius-sm);
    background: var(--text);
    color: var(--bg);
    transform: rotate(-90deg);
  }
  .send:disabled {
    background: var(--bg-4);
    color: var(--text-3);
  }
  /* the subagent's name before what is said about it */
  @container sub (max-width: 560px) {
    .tok,
    .kind {
      display: none;
    }
    .crumb {
      max-width: 120px;
    }
  }
  /* its letter alone still leads back to the agent */
  @container sub (max-width: 460px) {
    .crumb {
      min-width: 0;
    }
    .crumb:first-child .ellipsis {
      display: none;
    }
  }
</style>
