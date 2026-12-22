<script lang="ts">
  import { called } from '../../lib/format';
  import { untrack } from 'svelte';
  import { focusHere } from '../../lib/focus';
  import { flip, fly, scale } from '../../lib/motion';
  import { fit, named } from '../../lib/markup';
  import Thumb from '../../components/media/Thumb.svelte';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../../lib/app.svelte';
  import type { Agent, Attachment } from '../../lib/types';
  import AgentBadge from '../../components/AgentBadge.svelte';
  import Icon from '../../components/Icon.svelte';
  import ModelPicker from './ModelPicker.svelte';
  import EffortPicker from './EffortPicker.svelte';
  import ModePicker from './ModePicker.svelte';
  import ContextMeter from './ContextMeter.svelte';

  let { agent, onsend }: { agent: Agent; onsend?: () => void } = $props();
  // the Session around this composer is keyed by the agent: this runs once per agent
  // svelte-ignore state_referenced_locally
  app.ensureComposer(agent.session);
  // the engine's own commands: Claude Code's and Antigravity's come once they were asked what they offer here
  $effect(() => {
    void app.commandsRev;
    if (agent.engine === 'opencode' || app.snap?.[agent.engine].status === 'ready') untrack(() => void app.loadCommands(agent));
  });
  const c = $derived(app.composer(agent.session));
  const isImage = (f: Attachment) => !!f.data && !!f.mime?.startsWith('image/');
  const images = $derived(c.files.filter(isImage));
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
  let plusOpen = $state(false);
  let wrap: HTMLDivElement | undefined = $state();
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
    if (!c.text.trim() && !c.files.length) return;
    sug = null;
    onsend?.();
    await app.send(agent.session);
    area?.focus();
  }

  // the menus the text opens: / at the start for its engine's commands, @ for the workspace's files and the other agents
  type Option = { kind: 'command'; name: string; description?: string } | { kind: 'file'; path: string } | { kind: 'agent'; session: string; letter: string; name: string; color: number };
  let sug = $state<{ kind: 'command' | 'mention'; start: number; query: string } | null>(null);
  let options = $state<Option[]>([]);
  let optIndex = $state(0);
  let seq = 0;
  let findTimer: ReturnType<typeof setTimeout> | undefined;

  function detect() {
    if (!area || area.selectionStart !== area.selectionEnd) return void (sug = null);
    const before = c.text.slice(0, area.selectionStart);
    const cmd = before.match(/^\/(\S*)$/);
    const at = before.match(/(?:^|\s)@([^\s@]*)$/);
    if (cmd && app.commandsOf(agent).length) sug = { kind: 'command', start: 0, query: cmd[1] };
    else if (at) sug = { kind: 'mention', start: before.length - at[1].length - 1, query: at[1] };
    else sug = null;
    refresh();
  }

  function refresh() {
    const n = ++seq;
    clearTimeout(findTimer);
    if (!sug) return void (options = []);
    const q = sug.query.toLowerCase();
    optIndex = 0;
    if (sug.kind === 'command') {
      options = app.commandsOf(agent).filter((x) => x.name.toLowerCase().includes(q)).sort((a, b) => Number(b.name.toLowerCase().startsWith(q)) - Number(a.name.toLowerCase().startsWith(q))).slice(0, 12).map((x) => ({ kind: 'command' as const, ...x }));
      return;
    }
    const agents: Option[] = others
      .filter((o) => !q || o.letter.toLowerCase() === q || o.name.toLowerCase().includes(q))
      .map((o) => ({ kind: 'agent', session: o.session, letter: o.letter, name: o.name, color: o.color }));
    options = agents;
    const query = sug.query;
    findTimer = setTimeout(async () => {
      const r = await app.run<{ files: string[] }>('files.find', { query });
      if (n !== seq) return;
      options = [...agents, ...(r?.files ?? []).slice(0, 10).map((path) => ({ kind: 'file' as const, path }))];
    }, 90);
  }

  function pick(o: Option) {
    if (!sug || !area) return;
    const end = area.selectionStart;
    let insert: string;
    if (o.kind === 'command') insert = `/${o.name} `;
    else if (o.kind === 'agent') {
      insert = `@${o.letter} `;
      if (!c.share.includes(o.session)) c.share = [...c.share, o.session];
    } else {
      insert = `@${o.path} `;
      if (!c.files.some((f) => f.path === o.path)) c.files = [...c.files, { name: o.path, path: o.path }];
    }
    const caret = sug.start + insert.length;
    c.text = c.text.slice(0, sug.start) + insert + c.text.slice(end);
    sug = null;
    options = [];
    queueMicrotask(() => (area?.focus(), area?.setSelectionRange(caret, caret)));
  }

  // images and files from this machine: pasted, dropped, or picked; they go as data: URLs (20 MB at most each)
  const MAX = 20 * 1024 * 1024;
  let dragging = $state(false);
  let picker: HTMLInputElement | undefined = $state();
  async function addFiles(list: Iterable<File>) {
    for (const f of list) {
      if (f.size > MAX) {
        app.toast('error', `${f.name} is larger than 20 MB`);
        continue;
      }
      const data = await new Promise<string>((res, rej) => {
        const r = new FileReader();
        r.onload = () => res(r.result as string);
        r.onerror = () => rej(r.error);
        r.readAsDataURL(f);
      });
      const mime = f.type || 'application/octet-stream';
      const fits = await fit(data, mime);
      c.files = [...c.files, { name: named(f.name || 'pasted image.png', fits.mime), ...fits }];
    }
  }
  function paste(e: ClipboardEvent) {
    const files = Array.from(e.clipboardData?.files ?? []);
    if (!files.length) return;
    e.preventDefault();
    void addFiles(files);
  }
  function drop(e: DragEvent) {
    e.preventDefault();
    dragging = false;
    if (e.dataTransfer?.files.length) void addFiles(Array.from(e.dataTransfer.files));
  }

  // Arrow up in an empty box brings back what was sent, the latest first; down goes forward again
  let back = 0;
  let recalled = '';
  function recall(step: number): boolean {
    const sent = (app.timelines[agent.session] ?? []).filter((i) => i.kind === 'user' && i.text && !i.name).map((i) => i.text!);
    if (c.text && c.text !== recalled) back = 0;
    if ((c.text && !back) || (!back && step < 0)) return false;
    // inside a message of many lines the arrows move between them first
    const caret = area?.selectionStart ?? 0;
    if ((step > 0 ? c.text.slice(0, caret) : c.text.slice(caret)).includes('\n')) return false;
    const at = Math.min(sent.length, back + step);
    if (at === back) return !!back;
    back = at;
    recalled = c.text = back ? sent[sent.length - back] : '';
    return true;
  }

  function key(e: KeyboardEvent) {
    if (sug && options.length) {
      if (e.key === 'ArrowDown') return void (e.preventDefault(), (optIndex = (optIndex + 1) % options.length));
      if (e.key === 'ArrowUp') return void (e.preventDefault(), (optIndex = (optIndex - 1 + options.length) % options.length));
      if ((e.key === 'Enter' || e.key === 'Tab') && !e.shiftKey && !e.isComposing) return void (e.preventDefault(), pick(options[optIndex]));
      if (e.key === 'Escape') return void (e.preventDefault(), e.stopPropagation(), (sug = null), (options = []));
    }
    if ((e.key === 'ArrowUp' || e.key === 'ArrowDown') && !e.shiftKey && !e.altKey && !e.ctrlKey && !e.metaKey && recall(e.key === 'ArrowUp' ? 1 : -1)) return e.preventDefault();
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
    plusOpen = false;
    skillQuery = '';
    await app.loadSkill(agent.session, id);
    area?.focus();
  }

  function skillKey(e: KeyboardEvent) {
    if (e.key === 'ArrowDown') (e.preventDefault(), (skillIndex = Math.min(skillIndex + 1, skills.length - 1)));
    else if (e.key === 'ArrowUp') (e.preventDefault(), (skillIndex = Math.max(skillIndex - 1, 0)));
    else if (e.key === 'Enter' && skills[skillIndex]) (e.preventDefault(), loadSkill(skills[skillIndex].id));
    else if (e.key === 'Escape') (e.stopPropagation(), (skillsOpen = false), (plusOpen = false));
  }
</script>

<div class="composer" data-act style="--c: var(--agent-{agent.color % 8})">
  {#if c.share.length || c.catalog || c.files.length > images.length}
    <div class="with" transition:fly={{ y: 3, duration: 140 }}>
      <span class="faint">With</span>
      {#each c.share as x (x)}
        {@const o = app.agentBy(x)}
        {#if o}<button class="att" onclick={() => toggleShare(x)} title="{o.letter}'s goal, last steps and last answer: click to remove"><AgentBadge letter={o.letter} color={o.color} size={16} /> {o.name}'s context <Icon name="x" size={10} /></button>{/if}
      {/each}
      {#if c.catalog}<button class="att" onclick={() => (c.catalog = false)} title="Click to remove"><Icon name="database" size={11} /> the case catalog <Icon name="x" size={10} /></button>{/if}
      {#each c.files as f, i (f.path ?? `${i}:${f.name}`)}
        {#if !isImage(f)}
        <span class="att file" title={f.path ? `${f.path}, from the workspace` : f.name}>
          <Icon name={f.path ? 'file' : 'link'} size={11} />
          <span class="ellipsis">{f.name}</span>
          <button class="rm" aria-label="Remove {f.name}" onclick={() => (c.files = c.files.filter((_, j) => j !== i))}><Icon name="x" size={10} /></button>
        </span>
        {/if}
      {/each}
    </div>
  {/if}

  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <div class="box" class:has-text={!!c.text.trim()} class:dragging ondragover={(e) => (e.preventDefault(), (dragging = true))} ondragleave={() => (dragging = false)} ondrop={drop}>
    {#if sug && options.length}
      <ul class="sug scroll" role="listbox" aria-label={sug.kind === 'command' ? 'Commands' : 'Files and agents'} transition:fly={{ y: 4, duration: 120 }}>
        {#each options as o, i (o.kind === 'command' ? `c:${o.name}` : o.kind === 'agent' ? `a:${o.session}` : `f:${o.path}`)}
          <li>
            <button role="option" aria-selected={i === optIndex} class:on={i === optIndex} onmousedown={(e) => (e.preventDefault(), pick(o))} onmouseenter={() => (optIndex = i)}>
              {#if o.kind === 'command'}<span class="oname mono">/{o.name}</span>{#if o.description}<span class="odesc faint ellipsis">{o.description}</span>{/if}
              {:else if o.kind === 'agent'}<AgentBadge letter={o.letter} color={o.color} size={16} /><span class="oname">{o.name}</span><span class="odesc faint">its context</span>
              {:else}<Icon name="file" size={12} /><span class="oname mono ellipsis">{o.path}</span>{/if}
            </button>
          </li>
        {/each}
      </ul>
    {/if}
    {#if images.length}
      <ul class="images" aria-label="Images with this message">
        {#each images as f, i (f)}
          <li animate:flip={{ duration: 180 }} in:scale={{ start: 0.9, duration: 160, easing: cubicOut }}><Thumb src={f.data!} name={f.name} comment={f.comment} onopen={() => (app.picture = { draft: agent.session, index: i })} onremove={() => (c.files = c.files.filter((x) => x !== f))} /></li>
        {/each}
      </ul>
    {/if}
    <label class="visually-hidden" for="composer-{agent.session}">Message to {called(agent)}</label>
    <textarea
      id="composer-{agent.session}"
      data-composer
      bind:this={area}
      bind:value={c.text}
      onkeydown={key}
      oninput={detect}
      onclick={detect}
      onpaste={paste}
      onblur={() => setTimeout(() => (sug = null), 120)}
      rows="1"
      placeholder={working ? 'It is working: your message waits its turn' : !agent.goal ? 'Its task: what should it find out or do?' : `Message ${agent.name}: @ for files, / for commands`}
      spellcheck="true"
    ></textarea>
    <div class="bar">
      <div class="pop-wrap" bind:this={wrap}>
        <button class="plus" onclick={() => ((plusOpen = !plusOpen), (skillsOpen = false), (skillIndex = 0))} aria-expanded={plusOpen} aria-label="Add to the message" title="Load a skill, attach another agent's context or the case catalog"><Icon name="plus" size={15} /></button>
        {#if plusOpen}
          <div class="pop" transition:fly={{ y: 6, duration: 150, easing: cubicOut }}>
            {#if skillsOpen}
              <input class="pop-search" placeholder="Load a skill into {agent.letter}…" bind:value={skillQuery} onkeydown={skillKey} oninput={() => (skillIndex = 0)} use:focusHere aria-label="Search skills" />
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
            {:else}
              <div class="menu" role="menu">
                <button role="menuitem" onclick={() => (skillsOpen = true)}><Icon name="sparkle" size={14} /> Load skill <span class="faint more">{app.ws?.skills.length ?? 0}</span></button>
                <button role="menuitem" onclick={() => ((plusOpen = false), picker?.click())}><Icon name="file" size={14} /> Attach a file or image…</button>
                {#if others.length}<div class="mlabel">Attach context</div>{/if}
                {#each others as o (o.session)}
                  <button role="menuitemcheckbox" aria-checked={c.share.includes(o.session)} class="share" onclick={() => toggleShare(o.session)} title="Attach what {called(o)} is doing">
                    <AgentBadge letter={o.letter} color={o.color} size={16} /><span class="ellipsis">{o.name}</span>{#if c.share.includes(o.session)}<Icon name="check" size={13} />{/if}
                  </button>
                {/each}
                {#if app.mode === 'investigation'}<button role="menuitemcheckbox" aria-checked={c.catalog} onclick={() => (c.catalog = !c.catalog)}><Icon name="database" size={14} /> Case catalog {#if c.catalog}<Icon name="check" size={13} />{/if}</button>{/if}
              </div>
            {/if}
          </div>
        {/if}
      </div>
      <span class="to" class:flash title="This message goes to {called(agent)}. Enter sends, Shift+Enter adds a line"><span class="dot-c" aria-hidden="true"></span><span class="ellipsis">{agent.name}</span></span>
      <span class="grow"></span>
      <ContextMeter {agent} />
      <ModePicker {agent} />
      <ModelPicker {agent} bare />
      <EffortPicker {agent} />
      {#if working && !c.text.trim() && !c.files.length}
        <button class="send stop" aria-label="Stop the agent" title="Stop (Ctrl+.)" onclick={() => app.run('agent.interrupt', { session: agent.session })}><Icon name="stop" size={12} /></button>
      {:else}
        <button class="send" aria-label="Send to {agent.letter}" title="Send to {agent.letter} (Enter)" disabled={!c.text.trim() && !c.files.length} onclick={send}><Icon name="arrow" size={13} /></button>
      {/if}
    </div>
  </div>
  <input class="visually-hidden" type="file" multiple bind:this={picker} tabindex="-1" aria-hidden="true" onchange={(e) => { const t = e.currentTarget; void addFiles(Array.from(t.files ?? [])).then(() => (t.value = '')); }} />
</div>

<!-- the path as it was when the click began: a menu item the click replaces is no longer inside the menu -->
<svelte:window onclick={(e) => plusOpen && wrap && !e.composedPath().includes(wrap) && ((plusOpen = false), (skillsOpen = false))} />

<style>
  .composer {
    padding: 6px 12px 16px;
    background: var(--bg-1);
  }
  .with,
  .box {
    max-width: 768px;
    margin-left: auto;
    margin-right: auto;
  }
  .with {
    display: flex;
    align-items: center;
    flex-wrap: wrap;
    gap: 6px;
    margin-bottom: 6px;
    font-size: var(--text-sm);
  }
  .att {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 22px;
    padding: 0 7px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg-2);
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .att:hover {
    color: var(--text);
    border-color: var(--line-3);
  }
  .box {
    display: flex;
    flex-direction: column;
    gap: 6px;
    padding: 12px 8px 8px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    transition: border-color var(--dur-1) var(--ease);
  }
  /* its own menus open over the conversation; how much of the bar shows follows its width, not the window's */
  .box {
    container: composer / inline-size;
    position: relative;
    z-index: 10;
  }
  .box.dragging {
    border-color: var(--accent);
    background: var(--accent-bg);
  }
  .sug {
    position: absolute;
    left: -1px;
    right: -1px;
    bottom: calc(100% + 6px);
    z-index: 35;
    max-height: 300px;
    overflow-y: auto;
    margin: 0;
    padding: 4px;
    list-style: none;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
  }
  .sug button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 9px;
    height: 30px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
    min-width: 0;
  }
  .sug button.on {
    background: var(--bg-4);
  }
  .oname {
    flex: none;
    max-width: 60%;
  }
  .odesc {
    min-width: 0;
    font-size: var(--text-sm);
  }
  .att.file {
    max-width: 260px;
    padding-right: 2px;
  }
  .images {
    display: flex;
    flex-wrap: wrap;
    gap: 10px;
    margin: 0 0 4px;
    padding: 0;
    list-style: none;
  }
  .att .rm {
    display: grid;
    place-items: center;
    width: 16px;
    height: 16px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .att .rm:hover {
    color: var(--text);
    background: var(--hover);
  }
  .box:focus-within {
    border-color: color-mix(in srgb, var(--c) 45%, var(--line-3));
  }
  textarea {
    min-height: 52px;
    max-height: 40vh;
    padding: 0 4px 0 0;
    border: 0;
    outline: none;
    resize: none;
    background: transparent;
    color: var(--text);
    font: inherit;
    line-height: 1.5;
  }
  textarea:focus-visible {
    box-shadow: none;
  }
  textarea::placeholder {
    color: var(--text-3);
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 8px;
    min-width: 0;
  }
  .grow {
    flex: 1;
  }
  .pop-wrap {
    position: relative;
  }
  .plus {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    margin-left: -4px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .plus:hover,
  .plus[aria-expanded='true'] {
    background: var(--hover);
    color: var(--text);
  }
  .to {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    min-width: 0;
    max-width: 260px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .to.flash {
    animation: flash 1.2s var(--ease);
  }
  @keyframes flash {
    20%,
    60% {
      color: var(--c);
    }
  }
  .dot-c {
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--c);
    flex: none;
  }
  .send {
    display: grid;
    place-items: center;
    flex: none;
    width: 24px;
    height: 24px;
    margin-left: 4px;
    border: 0;
    border-radius: var(--radius-sm);
    background: var(--text);
    color: var(--bg);
    transform: rotate(-90deg);
    transition: background var(--dur-1) var(--ease), opacity var(--dur-1) var(--ease);
  }
  .send:disabled {
    background: var(--off);
    color: var(--text-3);
  }
  .send.stop {
    transform: none;
    background: var(--bg-4);
    color: var(--text);
  }
  .pop {
    position: absolute;
    bottom: 32px;
    left: -6px;
    z-index: 40;
    width: 300px;
    padding: 5px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
  }
  .menu button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 9px;
    height: 32px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text);
    text-align: left;
    min-width: 0;
  }
  .menu button:hover {
    background: var(--hover);
  }
  .menu .ellipsis {
    flex: 1;
  }
  .more {
    margin-left: auto;
    font-size: var(--text-xs);
  }
  .mlabel {
    padding: 8px 9px 4px;
    color: var(--text-3);
    font-size: var(--text-xs);
  }
  .pop-search {
    width: 100%;
    height: 32px;
    padding: 0 9px;
    border: 0;
    border-bottom: 1px solid var(--line);
    outline: none;
    background: transparent;
    margin-bottom: 4px;
  }
  .pop-search:focus-visible {
    box-shadow: none;
  }
  .pop ul {
    list-style: none;
    margin: 0;
    padding: 0;
    max-height: 280px;
    overflow-y: auto;
  }
  .pop li button {
    width: 100%;
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 1px;
    padding: 6px 9px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    text-align: left;
  }
  .pop li button.on {
    background: var(--hover);
  }
  .sname {
    color: var(--text);
  }
  .loaded {
    color: var(--ok);
    font-size: var(--text-xs);
  }
  .sdesc {
    width: 100%;
    color: var(--text-3);
    font-size: var(--text-xs);
  }
  .none {
    padding: 10px 9px;
    font-size: var(--text-sm);
  }
  @container composer (max-width: 600px) {
    .to {
      display: none;
    }
  }
  @container composer (max-width: 480px) {
    .bar {
      gap: 2px;
    }
    .pop {
      left: 0;
    }
  }
</style>
