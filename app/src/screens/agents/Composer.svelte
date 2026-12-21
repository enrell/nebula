<script lang="ts">
  import { fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import type { Agent } from '../../lib/types';
  import Icon from '../../components/Icon.svelte';
  import AgentBadge from '../../components/AgentBadge.svelte';

  let { agent }: { agent: Agent } = $props();
  // the Session around this composer is keyed by the agent: this runs once per agent
  // svelte-ignore state_referenced_locally
  app.ensureComposer(agent.session);
  const c = $derived(app.composer(agent.session));
  const others = $derived(app.agents.filter((a) => a.session !== agent.session));
  const working = $derived(agent.activity.state === 'working');
  let area: HTMLTextAreaElement | undefined = $state();
  // a new agent: its message box is where its task goes
  $effect(() => {
    if (area && app.focusComposer === agent.session) {
      area.focus();
      app.focusComposer = null;
    }
  });
  // a draft that follows the examiner to this agent makes the recipient blink once
  // svelte-ignore state_referenced_locally
  let flash = $state(!!app.composer(agent.session).text.trim());
  $effect(() => {
    if (!flash) return;
    const t = setTimeout(() => (flash = false), 1200);
    return () => clearTimeout(t);
  });
  let skillsOpen = $state(false);
  let skillQuery = $state('');
  let skillIndex = $state(0);
  const skills = $derived(
    (app.ws?.skills ?? []).filter((s) => !skillQuery || `${s.name} ${s.description ?? ''}`.toLowerCase().includes(skillQuery.toLowerCase())),
  );

  function grow() {
    if (!area) return;
    area.style.height = 'auto';
    area.style.height = `${Math.min(area.scrollHeight, window.innerHeight * 0.4)}px`;
  }
  $effect(() => {
    void c.text;
    queueMicrotask(grow);
  });

  async function send() {
    if (!c.text.trim()) return;
    await app.send(agent.session);
    area?.focus();
  }

  function key(e: KeyboardEvent) {
    if (e.key === 'Enter' && !e.shiftKey && !e.isComposing) {
      e.preventDefault();
      void send();
    }
  }

  function toggleShare(session: string) {
    c.share = c.share.includes(session) ? c.share.filter((s) => s !== session) : [...c.share, session];
  }

  async function loadSkill(id: string) {
    skillsOpen = false;
    skillQuery = '';
    await app.loadSkill(agent.session, id);
    area?.focus();
  }

  function skillKey(e: KeyboardEvent) {
    if (e.key === 'ArrowDown') (e.preventDefault(), (skillIndex = Math.min(skillIndex + 1, skills.length - 1)));
    else if (e.key === 'ArrowUp') (e.preventDefault(), (skillIndex = Math.max(skillIndex - 1, 0)));
    else if (e.key === 'Enter' && skills[skillIndex]) (e.preventDefault(), loadSkill(skills[skillIndex].id));
    else if (e.key === 'Escape') (e.stopPropagation(), (skillsOpen = false));
  }
</script>

<div class="composer" style="--c: var(--agent-{agent.color % 8})">
  <div class="chips" role="group" aria-label="Attach to the message">
    <div class="pop-wrap">
      <button class="chip" onclick={() => ((skillsOpen = !skillsOpen), (skillIndex = 0))} aria-expanded={skillsOpen} title="Load a skill into {agent.letter}">
        <Icon name="sparkle" size={13} /> Load skill
      </button>
      {#if skillsOpen}
        <div class="pop" transition:fly={{ y: 6, duration: 150, easing: cubicOut }}>
          <!-- svelte-ignore a11y_autofocus -->
          <input class="pop-search" placeholder="Load a skill into {agent.letter}…" bind:value={skillQuery} onkeydown={skillKey} oninput={() => (skillIndex = 0)} autofocus aria-label="Search skills" />
          <ul class="scroll" role="listbox" aria-label="Skills">
            {#each skills as s, i (s.id)}
              <li>
                <button role="option" aria-selected={i === skillIndex} class:on={i === skillIndex} onclick={() => loadSkill(s.id)} onmouseenter={() => (skillIndex = i)}>
                  <span class="sname">{s.name}{#if agent.skills.includes(s.id)}<span class="loaded"> · loaded</span>{/if}</span>
                  {#if s.description}<span class="sdesc ellipsis">{s.description}</span>{/if}
                </button>
              </li>
            {:else}
              <li class="none faint">No skill matches</li>
            {/each}
          </ul>
        </div>
      {/if}
    </div>
    <span class="sep" aria-hidden="true"></span>
    <span class="attach faint">Attach context</span>
    {#each others as o (o.session)}
      <button class="chip share" class:on={c.share.includes(o.session)} style="--oc: var(--agent-{o.color % 8})" aria-pressed={c.share.includes(o.session)} onclick={() => toggleShare(o.session)} title="Attach what {o.letter} · {o.name} is doing to this message">
        {#if c.share.includes(o.session)}<Icon name="check" size={12} />{/if}
        <span class="ol">{o.letter}</span><span class="ellipsis oname">{o.name}</span>
      </button>
    {/each}
    <button class="chip" class:on={c.catalog} aria-pressed={c.catalog} onclick={() => (c.catalog = !c.catalog)} title="Attach the case catalog to this message">
      {#if c.catalog}<Icon name="check" size={12} />{:else}<Icon name="database" size={12} />{/if} Case catalog
    </button>
  </div>

  <div class="box" class:has-text={!!c.text.trim()}>
    <span class="to" class:flash aria-hidden="true" title="This message goes to {agent.letter} · {agent.name}">
      <span class="tl">{agent.letter}</span><span class="tn ellipsis">{agent.name}</span>
    </span>
    <label class="visually-hidden" for="composer-{agent.session}">Message to {agent.letter} · {agent.name}</label>
    <textarea
      id="composer-{agent.session}"
      data-composer
      bind:this={area}
      bind:value={c.text}
      onkeydown={key}
      rows="1"
      placeholder={working ? 'It is working: your message waits its turn' : !agent.goal ? 'Its task: what should it find out or do?' : 'Message'}
      spellcheck="true"
    ></textarea>
    {#if !c.text.trim()}<span class="hint faint" aria-hidden="true"><kbd>Enter</kbd> send · <kbd>⇧ Enter</kbd> line</span>{/if}
    {#if working && !c.text.trim()}
      <button class="send stop" aria-label="Stop the agent" title="Stop (Ctrl+.)" onclick={() => app.run('agent.interrupt', { session: agent.session })}><Icon name="stop" size={14} /></button>
    {:else}
      <button class="send" aria-label="Send to {agent.letter}" title="Send to {agent.letter} (Enter)" disabled={!c.text.trim()} onclick={send}><Icon name="send" size={15} stroke={2} /></button>
    {/if}
  </div>
  {#if c.share.length || c.catalog}
    <div class="with faint" transition:fly={{ y: -3, duration: 140 }}>
      With {[...c.share.map((x) => app.agentBy(x)).filter(Boolean).map((x) => `${x!.letter}'s goal, summary, recent attempts and last answer`), ...(c.catalog ? ['the case catalog'] : [])].join(', and ')}
    </div>
  {/if}
</div>

<svelte:window onclick={(e) => skillsOpen && !(e.target as HTMLElement).closest('.pop-wrap') && (skillsOpen = false)} />

<style>
  .composer {
    padding: 8px 24px 14px;
    border-top: 1px solid var(--line);
    background: var(--bg-1);
  }
  .chips,
  .box,
  .with {
    max-width: 800px;
    margin-left: auto;
    margin-right: auto;
  }
  .chips {
    margin-bottom: 8px;
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 5px;
  }
  .attach {
    font-size: var(--text-xs);
    margin: 0 2px 0 4px;
  }
  .chip {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 22px;
    max-width: 200px;
    padding: 0 8px;
    border: 0;
    border-radius: 11px;
    background: var(--raised);
    color: var(--text-2);
    font-size: var(--text-xs);
    font-weight: 500;
    transition: background var(--dur-1) var(--ease), color var(--dur-1) var(--ease);
  }
  .chip:hover {
    color: var(--text);
    background: var(--raised-2);
  }
  .chip.on {
    color: var(--text);
    background: color-mix(in srgb, var(--oc, var(--accent)) 16%, transparent);
  }
  .chip.on :global(.icon) {
    color: var(--oc, var(--accent));
  }
  .ol {
    font-family: var(--font-mono);
    font-weight: 600;
    color: var(--oc);
  }
  .oname {
    min-width: 0;
  }
  .sep {
    width: 1px;
    height: 14px;
    background: var(--line-2);
    margin: 0 3px;
  }
  .pop-wrap {
    position: relative;
  }
  .pop {
    position: absolute;
    bottom: 30px;
    left: 0;
    z-index: 30;
    width: 340px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    overflow: hidden;
  }
  .pop-search {
    width: 100%;
    height: 36px;
    padding: 0 12px;
    border: 0;
    border-bottom: 1px solid var(--line-2);
    background: transparent;
    outline: none;
  }
  .pop ul {
    list-style: none;
    margin: 0;
    padding: 4px;
    max-height: 280px;
  }
  .pop li button {
    width: 100%;
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 1px;
    padding: 6px 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
  }
  .pop li button.on {
    background: var(--bg-4);
  }
  .sname {
    font-weight: 500;
  }
  .loaded {
    color: var(--ok);
    font-weight: 400;
    font-size: var(--text-sm);
  }
  .sdesc {
    width: 100%;
    font-size: var(--text-sm);
    color: var(--text-3);
  }
  .none {
    padding: 10px;
    font-size: var(--text-sm);
  }
  .box {
    display: flex;
    align-items: flex-end;
    gap: 10px;
    padding: 7px 7px 7px 7px;
    border: 1px solid color-mix(in srgb, var(--c) 32%, var(--line-2));
    border-radius: var(--radius-xl);
    background: var(--raised);
    transition: border-color var(--dur-2) var(--ease), box-shadow var(--dur-2) var(--ease);
  }
  .box:focus-within {
    border-color: color-mix(in srgb, var(--c) 62%, transparent);
    box-shadow: 0 0 0 3px color-mix(in srgb, var(--c) 15%, transparent);
  }
  .box :global(textarea:focus-visible) {
    box-shadow: none;
  }
  .to {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    max-width: 190px;
    height: 30px;
    padding: 0 10px 0 4px;
    border-radius: 9px;
    background: color-mix(in srgb, var(--c) 14%, transparent);
    color: var(--c);
    font-weight: 600;
    font-size: var(--text-sm);
    flex: none;
  }
  .tl {
    display: grid;
    place-items: center;
    width: 22px;
    height: 22px;
    border-radius: 6px;
    background: var(--c);
    color: var(--text-inverse);
    font-family: var(--font-mono);
    font-size: 12px;
  }
  .flash {
    animation: flash 0.4s var(--ease) 3;
  }
  @keyframes flash {
    50% {
      background: color-mix(in srgb, var(--c) 40%, transparent);
      transform: scale(1.04);
    }
  }
  textarea {
    flex: 1;
    min-height: 30px;
    max-height: 40vh;
    padding: 5px 0;
    border: 0;
    outline: none;
    resize: none;
    background: transparent;
    line-height: 1.5;
  }
  textarea::placeholder {
    color: var(--text-3);
  }
  .hint {
    align-self: center;
    display: flex;
    align-items: center;
    gap: 4px;
    font-size: var(--text-xs);
    white-space: nowrap;
    opacity: 0.7;
  }
  .send {
    display: grid;
    place-items: center;
    width: 30px;
    height: 30px;
    border: 0;
    border-radius: 50%;
    background: var(--c);
    color: var(--text-inverse);
    flex: none;
    transition: transform var(--dur-1) var(--spring), opacity var(--dur-1) var(--ease);
  }
  .send:hover:not(:disabled) {
    transform: scale(1.06);
  }
  .send:disabled {
    opacity: 0.25;
  }
  .stop {
    background: var(--bg-4);
    color: var(--text);
  }
  .with {
    margin-top: 6px;
    padding-left: 6px;
    font-size: var(--text-xs);
  }
  @media (max-width: 1350px) {
    .hint {
      display: none;
    }
  }
</style>
