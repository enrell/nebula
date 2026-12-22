<script lang="ts">
  import { called } from '../lib/format';
  import { holding } from '../lib/engine';
  import { focusHere } from '../lib/focus';
  import { fade, scale } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { MODE_INFO, modeInfo } from '../lib/modes';
  import { inTauri } from '../lib/api';
  import { stageWord } from '../lib/board';
  import Icon from './Icon.svelte';
  import AgentBadge from './AgentBadge.svelte';

  interface Cmd {
    id: string;
    group: string;
    label: string;
    hint?: string;
    icon?: string;
    letter?: { l: string; c: number };
    kbd?: string;
    run: () => unknown;
  }

  let q = $state('');
  let index = $state(0);
  let list: HTMLUListElement | undefined = $state();

  const commands = $derived.by((): Cmd[] => {
    const out: Cmd[] = [];
    const ws = app.ws;
    MODE_INFO.forEach((m, i) => m.id !== app.mode && out.push({ id: `mode:${m.id}`, group: 'Go to', label: m.label, hint: `your ${m.many.toLowerCase()}`, icon: m.icon, kbd: `Ctrl Shift ${i + 1}`, run: () => app.setMode(m.id) }));
    if (ws) {
      app.agents.forEach((a, i) =>
        out.push({ id: `agent:${a.session}`, group: 'Agents', label: `${called(a)}`, hint: a.summary || a.goal, letter: { l: a.letter, c: a.color }, kbd: `${/Mac/.test(navigator.platform) ? '⌥' : 'Alt '}${i + 1}`, run: () => app.select(a.session) }),
      );
      out.push({ id: 'new-agent', group: 'Agents', label: `New ${app.info.agent}`, hint: 'its first message is its task', icon: 'plus', kbd: 'Ctrl N', run: () => app.quickAgent() });
      out.push({ id: 'new-agent-options', group: 'Agents', label: 'New agent with options…', hint: 'name, goal, model, skills', icon: 'plus', kbd: 'Ctrl Shift N', run: () => (app.newAgent = true) });
      out.push({ id: 'view:agents', group: 'Go to', label: 'Agents', icon: 'arrow', kbd: 'Ctrl 1', run: () => (app.view = 'agents') });
      if (app.info.board) {
        out.push({ id: 'view:board', group: 'Go to', label: 'Board', icon: 'board', kbd: 'Ctrl 2', run: () => app.openTask(null) });
        out.push({ id: 'new-task', group: 'Tasks', label: 'New task…', hint: 'planned with an agent, then implemented and reviewed', icon: 'plus', run: () => (app.openTask(null), (app.focusTask = true)) });
        for (const t of ws.board.tasks) if (t.stage !== 'done') out.push({ id: `task:${t.number}`, group: 'Tasks', label: `${t.number} · ${t.title}`, hint: stageWord(t), icon: 'board', run: () => app.openTask(t.number) });
      }
      out.push({ id: 'view:automations', group: 'Go to', label: 'Automations', icon: 'arrow', run: () => (app.view = 'automations') });
      if (app.info.codeReview) out.push({ id: 'view:codereview', group: 'Go to', label: 'Code Review', icon: 'arrow', run: () => (app.view = 'codereview') });
      app.tools.forEach((t) => out.push({ id: `tool:${t.id}`, group: 'Tools', label: t.label, hint: t.hint, icon: t.icon, kbd: app.keyOf(t.id), run: () => ((app.view = 'agents'), app.openTool(t.id)) }));
      const a = app.agent;
      if (a) {
        for (const p of ws.playbooks) out.push({ id: `pb:${p.id}`, group: `Playbooks for ${a.letter}`, label: `Playbook “${p.name}” for ${a.letter}`, hint: p.description, icon: 'book', run: () => (app.select(a.session), app.openTool('live'), (app.playbookPreview = p.id)) });
        for (const sk of ws.skills) out.push({ id: `skill:${sk.id}`, group: `Skills for ${a.letter}`, label: `Load skill “${sk.name}” into ${a.letter}`, hint: sk.description, icon: 'sparkle', run: () => app.loadSkill(a.session, sk.id) });
        out.push({ id: 'summarize', group: `${called(a)}`, label: 'Summarize now', icon: 'refresh', run: () => app.run('agent.summarize', { session: a.session }) });
        out.push({ id: 'interrupt', group: `${called(a)}`, label: 'Stop the agent', icon: 'stop', kbd: 'Ctrl .', run: () => app.run('agent.interrupt', { session: a.session }) });
        if (holding(a, app.timelines[a.session] ?? []).length) out.push({ id: 'background', group: `${called(a)}`, label: 'Move what it waits for to the background', icon: 'activity', kbd: 'Ctrl B', run: () => app.run('agent.background', { session: a.session }) });
      }
      if (ws.mode === 'investigation') out.push({ id: 'seen', group: 'Case', label: 'Mark the catalog as seen', icon: 'check', run: () => app.run('catalog.seen') });
      out.push({ id: 'skills', group: 'Workspace', label: 'Reload skills and models', icon: 'refresh', run: () => app.run('skills.refresh').then(() => app.refresh()) });
    }
    for (const dir of app.settings?.recent ?? []) {
      if (dir === ws?.dir) continue;
      out.push({ id: `open:${dir}`, group: 'Open workspace', label: dir.split(/[\\/]/).filter(Boolean).pop() ?? dir, hint: `${modeInfo(app.modeOf(dir) ?? app.mode).label} · ${dir}`, icon: 'folder', run: () => app.openWorkspace(dir) });
    }
    if (app.remote) out.push({ id: 'disconnect', group: 'Workspace', label: `Disconnect from ${app.remote}`, hint: 'Back to this machine; nebula-core and opencode end there', icon: 'x', run: () => app.disconnectRemote() });
    else if (inTauri()) for (const h of app.remoteHosts) out.push({ id: `ssh:${h}`, group: 'Open workspace', label: `Connect to ${h} over SSH`, icon: 'link', run: () => app.connectRemote(h) });
    if (app.mode === 'investigation') out.push({ id: 'new-investigation', group: 'Workspace', label: 'New investigation…', hint: 'a template, a folder, its agents', icon: 'plus', run: () => app.newInvestigation() });
    if (app.ws) out.push({ id: 'resume', group: 'Workspace', label: 'Resume a session…', hint: "carry on with one of opencode's sessions as an agent", icon: 'refresh', run: () => (app.resumeOpen = true) });
    if (app.ws && app.selected && !app.sub) out.push({ id: 'move', group: 'Workspace', label: 'Move this agent to another folder…', hint: 'that folder becomes its workspace', icon: 'folder', run: () => (app.moving = app.selected) });
    if (ws && ws.dir !== app.snap?.generalDir) for (const m of MODE_INFO) if (m.id !== ws.mode) out.push({ id: `use:${m.id}`, group: 'Workspace', label: `Use ${ws.name} for ${m.label}`, hint: 'its instructions, tools, connectors and default model', icon: m.icon, run: () => app.useFor(ws.dir, m.id) });
    if (ws) out.push({ id: 'close', group: 'Workspace', label: `Close ${ws.name}`, hint: 'its agents stop, their conversations stay', icon: 'x', run: () => app.closeWorkspace(ws.dir) });
    out.push({ id: 'nav', group: 'nebula', label: app.navOpen ? 'Close the navigation' : 'Open the navigation', icon: 'sidebar', kbd: 'Ctrl Shift \\', run: () => app.toggleNav() });
    if (app.ws && app.view === 'agents') out.push({ id: 'panel', group: 'nebula', label: app.panelOpen ? 'Close the tools' : 'Open the tools', icon: 'panel', kbd: 'Ctrl \\', run: () => (app.panelOpen = !app.panelOpen) });
    out.push({ id: 'settings', group: 'nebula', label: 'Settings', icon: 'settings', kbd: 'Ctrl ,', run: () => (app.openSettings()) });
    out.push({
      id: 'theme',
      group: 'nebula',
      label: app.settings?.theme === 'light' ? 'Use the dark theme' : 'Use the light theme',
      icon: 'eye',
      run: () => app.settings && app.saveSettings({ ...app.settings, theme: app.settings.theme === 'light' ? 'dark' : 'light' }),
    });
    return out;
  });

  function score(c: Cmd, words: string[]): number {
    const hay = `${c.label} ${c.group} ${c.hint ?? ''}`.toLowerCase();
    let s = 0;
    for (const w of words) {
      const i = hay.indexOf(w);
      if (i < 0) return -1;
      s += i === 0 ? 3 : c.label.toLowerCase().includes(w) ? 2 : 1;
    }
    return s;
  }

  const results = $derived.by(() => {
    const words = q.toLowerCase().split(/\s+/).filter(Boolean);
    if (!words.length) return commands;
    return commands
      .map((c) => ({ c, s: score(c, words) }))
      .filter((x) => x.s >= 0)
      .sort((a, b) => b.s - a.s)
      .map((x) => x.c);
  });

  let box: HTMLDivElement | undefined = $state();
  let before: Element | null = null;
  $effect(() => {
    if (app.palette) {
      before = document.activeElement;
      q = '';
      index = 0;
    } else if (before) {
      // back where the person was, unless the command took them somewhere
      if (before instanceof HTMLElement && before.isConnected && box?.contains(document.activeElement)) before.focus();
      before = null;
    }
  });
  $effect(() => {
    void results;
    if (index >= results.length) index = Math.max(0, results.length - 1);
  });

  // the words typed, shown in what they matched
  function mark(label: string): { t: string; hit: boolean }[] {
    const words = q.toLowerCase().split(/\s+/).filter(Boolean);
    if (!words.length) return [{ t: label, hit: false }];
    const hits = new Array(label.length).fill(false);
    const low = label.toLowerCase();
    for (const w of words) {
      const i = low.indexOf(w);
      if (i >= 0) for (let k = i; k < i + w.length; k++) hits[k] = true;
    }
    const out: { t: string; hit: boolean }[] = [];
    for (let i = 0; i < label.length; i++) {
      if (out.length && out[out.length - 1].hit === hits[i]) out[out.length - 1].t += label[i];
      else out.push({ t: label[i], hit: hits[i] });
    }
    return out;
  }

  function go(c: Cmd) {
    app.palette = false;
    void c.run();
  }

  function key(e: KeyboardEvent) {
    if (e.key === 'ArrowDown') {
      e.preventDefault();
      index = (index + 1) % Math.max(1, results.length);
    } else if (e.key === 'ArrowUp') {
      e.preventDefault();
      index = (index - 1 + results.length) % Math.max(1, results.length);
    } else if (e.key === 'Enter' && results[index]) {
      e.preventDefault();
      go(results[index]);
    } else if (e.key === 'Escape') {
      e.preventDefault();
      app.palette = false;
    }
    queueMicrotask(() => list?.querySelector('[aria-selected="true"]')?.scrollIntoView({ block: 'nearest' }));
  }
</script>

{#if app.palette}
  <div class="scrim" transition:fade={{ duration: 120 }} onclick={() => (app.palette = false)} role="presentation"></div>
  <div class="palette" bind:this={box} role="dialog" aria-modal="true" aria-label="Command palette" transition:scale={{ start: 0.98, duration: 150, easing: cubicOut, opacity: 0 }}>
    <div class="search">
      <Icon name="search" size={16} />
      <input bind:value={q} onkeydown={key} placeholder="Search agents, screens, playbooks, workspaces…" use:focusHere aria-label="Search commands" role="combobox" aria-expanded="true" aria-controls="palette-list" />
      <kbd>Esc</kbd>
    </div>
    <ul id="palette-list" class="scroll" role="listbox" bind:this={list}>
      {#each results as c, i (c.id)}
        {#if i === 0 || results[i - 1].group !== c.group}<li class="group label" role="presentation">{c.group}</li>{/if}
        <li role="option" aria-selected={i === index}>
          <button class:on={i === index} onclick={() => go(c)} onmouseenter={() => (index = i)} tabindex="-1">
            {#if c.letter}<AgentBadge letter={c.letter.l} color={c.letter.c} size={20} />{:else}<span class="ic"><Icon name={c.icon ?? 'dot'} size={14} /></span>{/if}
            <span class="text">
              <span class="ellipsis">{#each mark(c.label) as part, k (k)}{#if part.hit}<mark>{part.t}</mark>{:else}{part.t}{/if}{/each}</span>
              {#if c.hint}<span class="hint faint ellipsis">{c.hint}</span>{/if}
            </span>
            {#if c.kbd}<kbd>{c.kbd}</kbd>{/if}
          </button>
        </li>
      {:else}
        <li class="none faint">Nothing matches “{q}”</li>
      {/each}
    </ul>
  </div>
{/if}

<style>
  .scrim {
    position: fixed;
    inset: 0;
    background: var(--scrim);
    backdrop-filter: blur(3px);
    z-index: 60;
  }
  mark {
    background: none;
    color: var(--text);
    font-weight: 600;
  }
  button:not(.on) .text > span:first-child {
    color: var(--text-2);
  }
  .palette {
    position: fixed;
    left: 50%;
    top: 14vh;
    width: min(620px, calc(100vw - 32px));
    margin-left: calc(min(620px, calc(100vw - 32px)) / -2);
    z-index: 61;
    border-radius: var(--radius-xl);
    background: var(--bg-1);
    box-shadow: var(--shadow-pop);
    overflow: hidden;
  }
  .search {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 0 14px;
    height: 50px;
    border-bottom: 1px solid var(--line);
    color: var(--text-3);
  }
  input,
  input:focus-visible {
    flex: 1;
    border: 0;
    outline: none;
    box-shadow: none;
    background: transparent;
    font-size: var(--text-lg);
    color: var(--text);
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 6px;
    max-height: min(60vh, 460px);
  }
  .group {
    padding: 10px 10px 4px;
  }
  button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 11px;
    padding: 7px 10px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
    min-width: 0;
  }
  button.on {
    background: var(--bg-3);
  }
  .ic {
    display: grid;
    place-items: center;
    width: 20px;
    height: 20px;
    color: var(--text-3);
  }
  .text {
    flex: 1;
    min-width: 0;
    display: flex;
    flex-direction: column;
  }
  .hint {
    font-size: var(--text-sm);
  }
  .none {
    padding: 20px;
    text-align: center;
  }
</style>
