<script lang="ts">
  // The start: what should the agents work on. A task typed here opens an agent with it as its first message, in the
  // workspace picked below (this machine or one reached over SSH, and a folder there).
  import { fade, fly } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { inTauri } from '../lib/api';
  import { TEMPLATES } from '../lib/modes';
  import ModelPicker from './agents/ModelPicker.svelte';
  import { engineName } from '../lib/engine';
  import { ago } from '../lib/format';
  import { isUnreal, KNOWN } from '../lib/connect';
  import type { SessionRow, Settings, WorkMode } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import Dither from '../components/Dither.svelte';
  import { reducedMotion } from '../lib/look';
  import { homeImage as storedImage } from '../lib/homeImage';
  import FolderBrowser from '../components/FolderBrowser.svelte';
  import { watch } from '../lib/watch.svelte';

  let task = $state('');
  // what a conversation in General is for
  let template = $state('');
  const chosen = $derived(app.mode === 'general' ? TEMPLATES.find((t) => t.id === template) : undefined);
  function choose(id: string) {
    template = template === id ? '' : id;
    area?.focus();
  }
  // an image needs something that makes images
  const generator = $derived((app.settings?.connectors ?? []).some((c) => c.modes.includes('general')));
  let area: HTMLTextAreaElement | undefined = $state();
  let menu = $state<'machine' | 'folder' | null>(null);
  let host = $state('');
  let busy = $state(false);
  const name = (dir: string) => dir.split(/[\\/]/).filter(Boolean).pop() ?? dir;
  const machine = $derived(app.remote ?? 'Local');
  const recent = $derived((app.settings?.recent ?? []).filter((d) => app.modeOf(d) === app.mode && d !== app.snap?.generalDir).slice(0, 6));
  // by the click's path as it began: what the click replaced still counts as inside
  const inside = (e: Event, cls: string) => e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains(cls));

  $effect(() => {
    if (app.focusHome && area) {
      area.focus();
      app.focusHome = false;
    }
  });

  $effect(() => {
    if (app.pickFolder) {
      app.pickFolder = false;
      // after the click that asked for it, which would close the menu again
      setTimeout(() => (menu = 'folder'));
    }
  });

  async function start() {
    const t = task.trim();
    if (!t || busy) return;
    if (!app.ws && app.mode !== 'general') {
      menu = 'folder';
      app.toast('info', 'Choose the folder to work in first');
      return;
    }
    busy = true;
    const ok = await app.quickAgent(undefined, t, chosen?.id);
    busy = false;
    if (ok) (task = ''), (template = '');
  }
  async function pickLocal() {
    menu = null;
    const { open } = await import('@tauri-apps/plugin-dialog');
    const dir = await open({ directory: true, title: 'Open a workspace' });
    if (typeof dir === 'string') await app.openWorkspace(dir, app.mode);
  }
  // Appearance > Home background: an image of the examiner's own, kept in this window's storage
  const homeImage = $derived(app.look.home === 'image' ? storedImage() : null);

  // the folder's sessions that are not agents here: one click carries on with it
  let resumable = $state<SessionRow[] | null>(null);
  watch(() => [app.ws?.dir], () => void (resumable = null));
  watch(() => [app.ws?.dir, app.ws?.server.status, app.agents.map((a) => a.session)], () => {
    if (!app.ws) return;
    let live = true;
    app.run<SessionRow[]>('sessions.browse', { all: false }).then((r) => {
      if (live) resumable = (r ?? []).filter((x) => !x.agent || x.archived).slice(0, 4);
    });
    return () => (live = false);
  });
  // a menu under its button never goes past the window's end: it opens upwards where there is more room, and scrolls
  function fit(el: HTMLElement) {
    const size = () => {
      const at = el.parentElement!.getBoundingClientRect();
      const [over, under] = [at.top - 20, window.innerHeight - at.bottom - 20];
      const up = under < 320 && over > under;
      el.classList.toggle('up', up);
      el.style.maxHeight = `${Math.max(160, up ? over : under)}px`;
    };
    size();
    window.addEventListener('resize', size);
    return { destroy: () => window.removeEventListener('resize', size) };
  }
  // an Unreal project's assets are changed through its editor: one click, or its settings when it is there and off
  async function connectUnreal() {
    const all = app.settings!.connectors;
    if (all.some(isUnreal)) return app.openSettings('connectors');
    const { connector } = KNOWN.find((k) => k.connector.id === 'unreal')!;
    if (await app.saveSettings({ ...$state.snapshot(app.settings!), connectors: [...$state.snapshot(all), connector] } as Settings)) app.toast('ok', 'The agents can use the Unreal editor while it is open with this project');
  }
  async function openDir(dir: string, mode?: WorkMode) {
    menu = null;
    await app.openWorkspace(dir, mode);
    area?.focus();
  }
</script>

<div class="home">
  {#if app.look.home === 'dots'}{#key reducedMotion(app.look)}<Dither still={reducedMotion(app.look)} />{/key}
  {:else if app.look.home === 'grid'}<div class="bgx grid" aria-hidden="true"></div>
  {:else if app.look.home === 'glow'}<div class="bgx glow" aria-hidden="true"></div>
  {:else if app.look.home === 'image' && homeImage}<div class="bgx image" style="background-image: url({homeImage})" aria-hidden="true"></div>{/if}
  <div class="center" in:fly={{ y: 8, duration: 360, easing: cubicOut }}>
    <svg class="mark" width="76" height="76" viewBox="0 0 24 24" aria-hidden="true">
      <circle cx="12" cy="12" r="9" fill="none" stroke="currentColor" stroke-width="1.1" opacity="0.4" />
      <circle cx="12" cy="12" r="4.2" fill="currentColor" />
      <g class="orbit"><circle cx="19" cy="6.5" r="1.4" fill="var(--accent)" /></g>
    </svg>
    {#key app.mode}<h1 in:fly={{ y: 6, duration: 260, easing: cubicOut }}>{app.info.heading}</h1>{/key}

    <form class="box" onsubmit={(e) => (e.preventDefault(), start())}>
      <label class="visually-hidden" for="home-task">The task</label>
      <!-- svelte-ignore a11y_autofocus -->
      <textarea id="home-task" bind:this={area} bind:value={task} rows="2" placeholder={chosen?.placeholder ?? app.info.placeholder} autofocus onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && (e.preventDefault(), start())}></textarea>
      <div class="row">
        <button type="button" class="opt" title="With a name, goal, model and skills (Ctrl+Shift+N)" onclick={() => (app.newAgent = true)} disabled={!app.ws}><Icon name="plus" size={14} /></button>
        <span class="grow"></span>
        <ModelPicker bare />
        <button class="send" type="submit" aria-label="Start" disabled={!task.trim() || busy}><Icon name="arrow" size={14} /></button>
      </div>
    </form>

    {#if app.mode === 'general'}
      <div class="templates" role="group" aria-label="What it is for">
        {#each TEMPLATES as t (t.id)}
          <button class:on={template === t.id} aria-pressed={template === t.id} onclick={() => choose(t.id)}><Icon name={t.icon} size={13} /> {t.label}</button>
        {/each}
      </div>
      {#if chosen?.id === 'image' && !generator}
        <p class="hint" in:fly={{ y: -4, duration: 160, easing: cubicOut }}>No image generator is connected, so it can only draw diagrams and simple illustrations. <button class="link" onclick={() => app.openSettings('connectors')}>Connect one</button></p>
      {/if}
    {/if}

    {#if app.ws?.game === 'unreal' && !app.remote && !app.settings?.connectors.some((c) => isUnreal(c) && c.modes.includes('games'))}
      <p class="hint" in:fly={{ y: -4, duration: 160, easing: cubicOut }}>An Unreal project. <button class="link" onclick={connectUnreal}>Connect the editor</button></p>
    {/if}

    <div class="pickers">
      {#if inTauri()}
        <div class="pick">
          <button class="pbtn" onclick={() => (menu = menu === 'machine' ? null : 'machine')} aria-expanded={menu === 'machine'}>
            <Icon name="display" size={13} /> {machine} <Icon name="chevron-down" size={11} />
          </button>
          {#if menu === 'machine'}
            <div class="pop scroll" use:fit transition:fly={{ y: -4, duration: 120 }}>
              <button class:on={!app.remote} onclick={() => ((menu = null), app.remote && app.disconnectRemote())}><Icon name="display" size={13} /> Local <span class="faint">this machine</span></button>
              {#each app.remoteHosts as h (h)}
                <button class:on={app.remote === h} onclick={() => ((menu = null), app.remote !== h && app.connectRemote(h))}><Icon name="terminal" size={13} /> {h} <span class="faint">over SSH</span></button>
              {/each}
              <form class="hostform" onsubmit={(e) => (e.preventDefault(), (menu = null), app.connectRemote(host))}>
                <input bind:value={host} placeholder="Another host: name or user@host" aria-label="SSH host" autocomplete="off" spellcheck="false" />
                <button type="submit" disabled={!host.trim()}>Connect</button>
              </form>
            </div>
          {/if}
        </div>
      {/if}
      {#if app.mode !== 'general'}<div class="pick">
        <button class="pbtn" onclick={() => (menu = menu === 'folder' ? null : 'folder')} aria-expanded={menu === 'folder'} disabled={!!app.connecting}>
          <Icon name="folder" size={13} /> {app.connecting ? `Connecting to ${app.connecting}…` : (app.ws?.name ?? 'Choose a folder')} <Icon name="chevron-down" size={11} />
        </button>
        {#if menu === 'folder'}
          <div class="pop wide scroll" use:fit transition:fly={{ y: -4, duration: 120 }}>
            {#if recent.length}
              {#each recent as dir (dir)}
                <button class:on={dir === app.ws?.dir} onclick={() => openDir(dir)} title={dir}><Icon name="folder" size={13} /> {name(dir)} <span class="faint ellipsis">{dir}</span></button>
              {/each}
              <div class="sep"></div>
            {/if}
            {#if inTauri() && !app.remote}
              <button onclick={pickLocal}><Icon name="search" size={13} /> Browse…</button>
            {:else}
              <div class="browse"><FolderBrowser onopen={(d) => openDir(d, app.mode)} /></div>
            {/if}
          </div>
        {/if}
      </div>{/if}
    </div>

    {#if app.ws}
      {#if resumable?.length}
      <section class="resume" aria-label="Resume a session" in:fade={{ duration: 200 }}>
        <div class="rhead"><span>Resume a session</span><button class="link" onclick={() => (app.resumeOpen = true)}>All sessions…</button></div>
        {#each resumable as r (r.id)}
          <button class="rrow" onclick={() => app.resume(r.id)} title="Carry on with it as an agent">
            <Icon name="refresh" size={12} />
            <span class="ellipsis">{r.title || 'Untitled session'}</span>
            <span class="faint eng">{engineName(r.engine)}</span>
            <span class="faint when">{r.updated ? ago(r.updated) : ''}</span>
          </button>
        {/each}
      </section>
      {:else if resumable && app.mode !== 'general'}
        <button class="link quiet" onclick={() => (app.resumeOpen = true)}>Resume a session of another folder…</button>
      {/if}
    {/if}
  </div>
</div>

<svelte:window onclick={(e) => menu && !inside(e, 'pick') && (menu = null)} />

<style>
  .bgx {
    position: absolute;
    inset: 0;
    pointer-events: none;
  }
  .bgx.grid {
    background-image: linear-gradient(var(--line) 1px, transparent 1px), linear-gradient(90deg, var(--line) 1px, transparent 1px);
    background-size: 44px 44px;
    mask-image: radial-gradient(ellipse 70% 70% at 50% 45%, transparent 25%, black 80%);
    opacity: 0.6;
  }
  .bgx.glow {
    background: radial-gradient(ellipse 55% 45% at 50% 105%, color-mix(in srgb, var(--cta) 32%, transparent), transparent 70%),
      radial-gradient(ellipse 35% 30% at 85% 0%, color-mix(in srgb, var(--cta) 12%, transparent), transparent 70%);
  }
  .bgx.image {
    background-size: cover;
    background-position: center;
    opacity: 0.35;
  }
  .templates {
    display: flex;
    flex-wrap: wrap;
    justify-content: center;
    gap: 6px;
    margin-top: 12px;
  }
  .templates button {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    height: 30px;
    padding: 0 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--ground);
    color: var(--text-2);
    font-size: var(--text-sm);
    transition: background var(--dur-1) var(--ease), color var(--dur-1) var(--ease), border-color var(--dur-1) var(--ease);
  }
  .templates button:hover {
    background: var(--hover);
    color: var(--text);
  }
  .templates button.on {
    border-color: var(--text-3);
    background: var(--bg-4);
    color: var(--text);
  }
  .hint {
    margin: 10px 0 0;
    color: var(--text-3);
    font-size: var(--text-sm);
    text-align: center;
  }
  .home {
    position: relative;
    height: 100%;
    display: grid;
    place-items: center;
    overflow: hidden;
    background: var(--ground);
  }
  .center {
    position: relative;
    width: min(672px, calc(100% - 48px));
    display: flex;
    flex-direction: column;
    align-items: center;
    margin-top: -6vh;
  }
  .mark {
    color: var(--text-2);
    margin-bottom: 20px;
  }
  .orbit {
    transform-origin: 12px 12px;
    animation: orbit 14s linear infinite;
  }
  @keyframes orbit {
    to {
      transform: rotate(360deg);
    }
  }
  h1 {
    margin: 0 0 40px;
    font-size: 24px;
    font-weight: 500;
    letter-spacing: -0.01em;
  }
  .box {
    width: 100%;
    display: flex;
    flex-direction: column;
    gap: 8px;
    padding: 12px 10px 8px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--field);
    transition: border-color var(--dur-1) var(--ease);
  }
  .box:focus-within {
    border-color: var(--line-3);
  }
  textarea {
    min-height: 44px;
    max-height: 240px;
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
  .row {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  .grow {
    flex: 1;
  }
  .opt,
  .send {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .opt:hover:not(:disabled) {
    background: var(--hover);
    color: var(--text);
  }
  .send {
    background: var(--bg-4);
    color: var(--text-3);
    transform: rotate(-90deg);
  }
  .send:not(:disabled) {
    background: var(--text);
    color: var(--bg);
  }
  .resume {
    align-self: stretch;
    margin-top: 36px;
  }
  .quiet {
    height: 26px;
    margin-top: 20px;
    color: var(--text-3);
  }
  .rhead {
    display: flex;
    align-items: center;
    justify-content: space-between;
    margin-bottom: 4px;
    color: var(--text-3);
    font-size: var(--text-sm);
  }
  .link {
    border: 0;
    background: none;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .link:hover {
    color: var(--text);
  }
  .rrow {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 9px;
    height: 30px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: 12.5px;
    text-align: left;
  }
  .rrow:hover {
    background: var(--hover);
    color: var(--text);
  }
  .rrow .ellipsis {
    flex: 1;
  }
  .eng {
    font-size: var(--text-xs);
  }
  .when {
    font-size: var(--text-xs);
    white-space: nowrap;
  }
  .pickers {
    align-self: flex-start;
    display: flex;
    gap: 6px;
    margin-top: 8px;
  }
  .pick {
    position: relative;
  }
  .pbtn {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 26px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text);
    font-size: var(--text-sm);
  }
  .pbtn:hover:not(:disabled) {
    background: var(--hover);
  }
  .pop {
    position: absolute;
    top: 30px;
    left: 0;
    z-index: 30;
    min-width: 260px;
    padding: 5px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
  }
  .pop:global(.up) {
    top: auto;
    bottom: 30px;
  }
  /* what is low in the window takes from the list of folders, not from the button under it */
  .pop.wide {
    display: flex;
    flex-direction: column;
    width: 460px;
  }
  .pop.wide > * {
    flex: none;
  }
  .pop.wide > .browse {
    flex: 0 1 auto;
    min-height: 262px;
    display: flex;
    flex-direction: column;
  }
  .pop > button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 9px;
    height: 32px;
    padding: 0 10px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text);
    text-align: left;
    min-width: 0;
  }
  .pop > button:hover,
  .pop > button.on {
    background: var(--hover);
  }
  .pop .faint {
    font-size: var(--text-sm);
    min-width: 0;
  }
  .sep {
    height: 1px;
    margin: 5px 4px;
    background: var(--line);
  }
  .hostform {
    display: flex;
    gap: 6px;
    margin-top: 4px;
    padding: 4px;
    border-top: 1px solid var(--line);
  }
  .hostform input {
    flex: 1;
    min-width: 0;
    height: 28px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    font-family: var(--font-mono);
    font-size: 12px;
  }
  .hostform button {
    height: 28px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
  }
  /* the menu is its frame */
  .browse :global(.browser) {
    min-height: 0;
    background: none;
    box-shadow: none;
  }
</style>
