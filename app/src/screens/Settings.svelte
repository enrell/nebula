<script lang="ts">
  // Settings, as a page of its own: how nebula reaches opencode, the look, defaults, the tools it can use (gh, glab,
  // ssh), the machines reached over SSH, archived agents, playbooks, skills, keys. The larger sections are in settings/. Changes save as they are made,
  // except the opencode command, which has its own Save.
  import { onMount } from 'svelte';
  import { fly } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app, TOOLS } from '../lib/app.svelte';
  import { ago } from '../lib/format';
  import { copy } from '../lib/export';
  import { inTauri } from '../lib/api';
  import type { SessionRow, Settings, EngineSettings } from '../lib/types';
  import { BRIDGED, engineName, engineOf, modesOf } from '../lib/engine';
  import { MODE_INFO } from '../lib/modes';
  import type { Look } from '../lib/look';
  import { setHomeImage } from '../lib/homeImage';
  import Icon from '../components/Icon.svelte';
  import Button from '../components/Button.svelte';
  import Models from './settings/Models.svelte';
  import Providers from './settings/Providers.svelte';
  import Variables from './settings/Variables.svelte';
  import Connectors from './settings/Connectors.svelte';
  import { watch } from '../lib/watch.svelte';

  type Section = 'general' | 'appearance' | 'models' | 'providers' | 'variables' | 'connectors' | 'machines' | 'history' | 'playbooks' | 'skills' | 'keyboard' | 'about';
  const SECTIONS: { group: string; items: { id: Section; label: string; icon: string; words: string }[] }[] = [
    { group: 'Personal', items: [
      { id: 'general', label: 'General', icon: 'settings', words: 'opencode claude antigravity gemini google server command attach permission' },
      { id: 'appearance', label: 'Appearance', icon: 'eye', words: 'theme dark light system color accent font size contrast density tool calls diff motion background zoom' },
      { id: 'history', label: 'Session history', icon: 'archive', words: 'sessions opencode archived agents restore resume' },
    ] },
    { group: 'Models', items: [
      { id: 'models', label: 'Models', icon: 'sparkle', words: 'default model effort reasoning variant new agent context price cost favorite star tokens' },
      { id: 'providers', label: 'Providers', icon: 'key', words: 'api key deepseek openai anthropic google openrouter local custom sign in opencode' },
    ] },
    { group: 'Connections', items: [
      { id: 'connectors', label: 'Connectors', icon: 'link', words: 'mcp higgsfield tripo github gitlab gh glab ssh opencode sign in' },
      { id: 'variables', label: 'Variables', icon: 'terminal', words: 'environment env api key token secret' },
      { id: 'machines', label: 'Machines', icon: 'display', words: 'ssh hosts remote vostro' },
    ] },
    { group: 'Investigation', items: [
      { id: 'playbooks', label: 'Playbooks', icon: 'book', words: 'deploy review load test steps' },
      { id: 'skills', label: 'Skills', icon: 'bolt', words: 'opencode skills' },
      { id: 'keyboard', label: 'Keyboard', icon: 'command', words: 'shortcuts keys' },
    ] },
    { group: 'nebula', items: [{ id: 'about', label: 'About', icon: 'note', words: 'version license' }] },
  ];

  // the window behind is out of reach meanwhile: the focus comes here, and goes back where it was
  let nav: HTMLElement | undefined = $state();
  onMount(() => {
    const before = document.activeElement;
    nav?.querySelector<HTMLElement>('[aria-current]')?.focus({ preventScroll: true });
    return () => setTimeout(() => before instanceof HTMLElement && before.isConnected && document.activeElement === document.body && before.focus());
  });

  const section = $derived(app.settingsSection as Section);
  let q = $state('');
  const shown = $derived(
    SECTIONS.map((g) => ({ ...g, items: g.items.filter((i) => !q.trim() || `${i.label} ${i.words}`.toLowerCase().includes(q.trim().toLowerCase())) })).filter((g) => g.items.length),
  );
  const s = $derived(app.settings);

  async function save(patch: Partial<Settings>) {
    if (!s) return;
    await app.saveSettings({ ...$state.snapshot(s), ...patch } as Settings);
  }

  // General: how nebula reaches opencode
  let mode = $state<'spawn' | 'attach'>('spawn');
  let command = $state('');
  let url = $state('');
  let password = $state('');
  // filled from what is saved, and again only when that changes: another setting saved below must not undo what is typed
  const saved = $derived(JSON.stringify(s?.opencode ?? null));
  $effect(() => {
    const o = JSON.parse(saved) as Settings['opencode'] | null;
    if (!o) return;
    mode = o.mode === 'attach' ? 'attach' : 'spawn';
    command = (o.command ?? ['opencode']).join(' ');
    url = o.url ?? '';
    password = o.password ?? '';
  });
  async function saveOpencode() {
    await save({ opencode: mode === 'attach' ? { mode: 'attach', url: url.trim(), password } : { mode: 'spawn', command: command.trim().split(/\s+/).filter(Boolean), env: s?.opencode.env ?? [] } });
    app.toast('ok', app.ws ? 'Saved: it applies the next time a workspace opens' : 'Saved');
  }

  // Claude Code and Antigravity: what each runs, how many at once, and what a new agent may do
  const saveEngine = (id: 'claude' | 'antigravity', patch: Partial<EngineSettings>) => save({ [id]: { ...$state.snapshot(s![id]), ...patch } });

  // Machines
  let newHost = $state('');
  function forget(h: string) {
    app.remoteHosts = app.remoteHosts.filter((x) => x !== h);
    localStorage.setItem('nebula.remote.hosts', JSON.stringify(app.remoteHosts));
  }

  // Appearance
  const look = $derived(app.look);
  const setLook = (patch: Partial<Look>) => app.saveLook(patch);
  const ACCENTS = [
    ['', 'Default'],
    ['#ff6a13', 'Orange'],
    ['#4c8dff', 'Blue'],
    ['#22c55e', 'Green'],
    ['#a855f7', 'Violet'],
    ['#f43f5e', 'Rose'],
    ['#eab308', 'Amber'],
  ];
  // a color typed by hand takes effect once it is a whole #rrggbb
  function hex(field: 'accent' | 'background' | 'foreground' | 'bubble', v: string) {
    v = v.trim();
    if (v === '' || /^#[0-9a-f]{6}$/i.test(v)) void setLook({ [field]: v.toLowerCase() } as Partial<Look>);
  }
  let advanced = $state(false);
  const DEFAULT_COLORS = { accent: '#ff6a13', background: '#121212', foreground: '#ededed', bubble: '#202020' };
  async function uploadHome(e: Event) {
    const f = (e.currentTarget as HTMLInputElement).files?.[0];
    if (!f) return;
    const data = await new Promise<string>((res) => {
      const r = new FileReader();
      r.onload = () => res(r.result as string);
      r.readAsDataURL(f);
    });
    if (!setHomeImage(data)) return app.toast('error', 'That image is too large to keep: pick a smaller one');
    await setLook({ home: 'image' });
  }

  // Session history: opencode's sessions, this folder's or every folder's, active or archived in opencode
  let histTab = $state<'active' | 'archived'>('active');
  let histAll = $state(false);
  let histQuery = $state('');
  let hist = $state<SessionRow[] | null>(null);
  let histMenu = $state<string | null>(null);
  let histSeq = 0;
  async function loadHistory() {
    if (!app.ws) return void (hist = []);
    const n = ++histSeq;
    const r = await app.run<SessionRow[]>('sessions.browse', { all: histAll, query: histQuery, archived: histTab === 'archived', limit: 300 });
    if (n === histSeq) hist = r ?? [];
  }
  watch(() => [section === 'history', histTab, histAll, app.ws?.dir, app.ws?.server.status, app.agents.map((a) => a.session)], () => {
    if (section === 'history') void loadHistory();
  });
  let histTimer: ReturnType<typeof setTimeout> | undefined;
  function histTyped() {
    clearTimeout(histTimer);
    histTimer = setTimeout(loadHistory, 180);
  }
  const folderName = (dir: string) => dir.split(/[\\/]/).filter(Boolean).pop() ?? dir;
  async function resumeRow(r: SessionRow, inFolder?: string) {
    histMenu = null;
    if (await app.resume(r.id, inFolder)) app.settingsPage = false;
  }
  async function archiveRow(r: SessionRow, archived: boolean) {
    histMenu = null;
    if ((await app.run('sessions.archive', { session: r.id, archived })) === null) return;
    app.toast('ok', archived ? `Archived: ${r.title || 'the session'}` : `Unarchived: ${r.title || 'the session'}`);
    void loadHistory();
  }

  const KEYS: { group: string; keys: [string, string][] }[] = $derived([
    { group: 'Anywhere', keys: [
      ['Ctrl K', 'Search and run anything'],
      ['Ctrl N', `New ${app.info.agent}: type its task on the start screen`],
      ['Ctrl Shift N', 'New agent with a name, goal, model and skills'],
      ['Ctrl J', 'The next agent waiting for you'],
      ['Alt 1 … 8', 'An agent by its place'],
      ['Ctrl Shift 1 … 4', MODE_INFO.map((m) => m.label).join(', ')],
      ['Ctrl ,', 'Settings'],
      ['Ctrl + / Ctrl −', 'Zoom in, zoom out'],
      ['Ctrl 0', 'Zoom back to 100%'],
    ] },
    { group: 'The panel', keys: [
      ['Ctrl 1', 'The agent in view'],
      ...MODE_INFO.map((m): [string, string] => ['Ctrl 2 … 5', `In ${m.label}: ${m.keys.slice(1).map((k) => (k === 'board' ? 'Board' : TOOLS.find((t) => t.id === k)?.label)).join(', ')}`]),
      ['Ctrl \\', 'Show or hide it'],
      ['Ctrl Shift \\', 'Show or hide the navigation'],
      ['Ctrl P', 'Go to a file of the workspace'],
      ['Ctrl `', 'A terminal in the workspace'],
      ['Ctrl Shift B', 'A page beside the agent'],
      ['Ctrl Alt S', 'Side chat about the agent'],
    ] },
    { group: 'The conversation', keys: [
      ['/', 'Write to the agent'],
      ['Ctrl .', 'Stop the agent'],
      ['Ctrl B', 'Move the command it waits for to the background'],
      ['Y / N', 'Answer a permission'],
      ['↑', 'In an empty message: what you sent before, the latest first'],
      ['@', 'In a message: a file of the workspace, or another agent'],
      ['/', "At the start of a message: one of its engine's commands"],
      ['Esc', 'Back from a subagent'],
    ] },
  ]);
</script>

<div class="settings" in:fly={{ y: 6, duration: 200, easing: cubicOut }}>
  <nav class="snav" aria-label="Settings" bind:this={nav}>
    <button class="back" onclick={() => (app.settingsPage = false)}><Icon name="chevron-right" size={13} /> Back to nebula</button>
    <label class="finder">
      <Icon name="search" size={13} />
      <span class="visually-hidden">Search settings</span>
      <input bind:value={q} placeholder="Search settings" />
    </label>
    {#each shown as g (g.group)}
      <div class="glabel">{g.group}</div>
      {#each g.items as i (i.id)}
        <button class="sitem" class:on={section === i.id} aria-current={section === i.id ? 'page' : undefined} onclick={() => (app.settingsSection = i.id)}><Icon name={i.icon} size={14} /> {i.label}</button>
      {/each}
    {:else}
      <p class="nomatch faint small">No setting matches “{q.trim()}”.</p>
    {/each}
  </nav>

  <main class="content scroll">
    <div class="page">
      {#if section === 'general'}
        <h1>General</h1>
        <p class="lead">The engines agents run on, and what nebula asks of each agent's model.</p>
        <h2>opencode</h2>
        <div class="seg" role="radiogroup" aria-label="How nebula reaches opencode">
          <button role="radio" aria-checked={mode === 'spawn'} class:on={mode === 'spawn'} onclick={() => (mode = 'spawn')}>Start it in each workspace</button>
          <button role="radio" aria-checked={mode === 'attach'} class:on={mode === 'attach'} onclick={() => (mode = 'attach')}>Connect to a running server</button>
        </div>
        {#if mode === 'attach'}
          <div class="field"><label for="s-url">Server URL</label><input id="s-url" class="mono" bind:value={url} placeholder="http://127.0.0.1:4096" /></div>
          <div class="field"><label for="s-pw">Password <span class="faint">its OPENCODE_SERVER_PASSWORD, if any</span></label><input id="s-pw" type="password" bind:value={password} autocomplete="off" /></div>
        {:else}
          <div class="field">
            <label for="s-cmd">Command</label>
            <input id="s-cmd" class="mono" bind:value={command} placeholder="opencode" />
            <span class="help faint">nebula adds <span class="mono">serve</span> and a password of its own. On Windows, an opencode in WSL: <span class="mono">wsl.exe -e opencode</span>.</span>
          </div>
        {/if}
        <div class="actions"><Button variant="quiet" onclick={saveOpencode}>Save</Button></div>

        {#each BRIDGED as e (e.id)}
          {@const st = app.snap?.[e.id]}
          {@const own = s?.[e.id]}
          <h2>{e.name}</h2>
          <p class="note faint">
            {#if e.id === 'claude'}The Claude Code installed on {app.remote ?? 'this machine'}, unmodified, with your own sign-in, settings, skills and hooks. nebula never sees the sign-in.
            {:else}The Antigravity CLI installed on {app.remote ?? 'this machine'}, unmodified, through the interface Google made for other apps. nebula never sees the sign-in. Its agents write files without asking, so they do not plan or review the board's tasks. Google may use what is said to improve its products, unless you turned that off in Antigravity.{/if}
          </p>
          <div class="rows">
            <div class="row">
              <div class="rl">
                <div class="rn">{e.name} agents</div>
                <div class="rd">
                  {#if st?.status === 'ready'}Ready{st.plan ? `, on ${st.plan}` : ''}.{#if st.note}<br /><span class="told">{st.note}</span>{/if}
                  {:else if st?.status === 'starting'}Starting…
                  {:else if st?.status === 'signed-out'}Signed out. Run <span class="mono">{e.signIn}</span> in a terminal{app.remote ? ` on ${app.remote}` : ''}{e.id === 'antigravity' ? ' and sign in' : ''}, then check again.
                  {:else if st?.status === 'failed'}{st.error || 'It did not start.'}
                  {:else}Off.{/if}
                </div>
              </div>
              {#if own?.enabled}<button class="mini" onclick={() => app.run('engine.refresh', { engine: e.id })} aria-label="Check {e.name} again" title="Check again"><Icon name="refresh" size={12} /></button>{/if}
              <button class="switch" role="switch" aria-checked={!!own?.enabled} aria-label="{e.name} agents" onclick={() => saveEngine(e.id, { enabled: !own?.enabled })}><span></span></button>
            </div>
            {#if own?.enabled}
              <div class="row">
                <div class="rl"><div class="rn">Command</div><div class="rd">Found on PATH and where its installers put it, or a full path.</div></div>
                <input class="mono" aria-label="{e.name} command" value={own.command} onchange={(ev) => saveEngine(e.id, { command: ev.currentTarget.value.trim() || e.command })} spellcheck="false" autocomplete="off" />
              </div>
              <div class="row">
                <div class="rl"><div class="rn">At the same time</div><div class="rd">How many {e.name} agents work at once. The others wait their turn, which spares your plan's limits.</div></div>
                <select aria-label="{e.name} agents at the same time" value={String(own.agents)} onchange={(ev) => saveEngine(e.id, { agents: Number(ev.currentTarget.value) })}>
                  {#each [1, 2, 3, 4, 6, 8] as n (n)}<option value={String(n)}>{n}</option>{/each}
                </select>
              </div>
              <div class="row">
                <div class="rl"><div class="rn">New agents may</div><div class="rd">{(modesOf(e.id).find((m) => m.id === own.mode) ?? modesOf(e.id)[0]).what}. Each agent can change its own.</div></div>
                <select aria-label="What new {e.name} agents may do" value={modesOf(e.id).some((m) => m.id === own.mode) ? own.mode : 'default'} onchange={(ev) => saveEngine(e.id, { mode: ev.currentTarget.value as EngineSettings['mode'] })}>
                  {#each modesOf(e.id) as m (m.id)}<option value={m.id}>{m.label}</option>{/each}
                </select>
              </div>
            {/if}
          </div>
        {/each}
      {:else if section === 'appearance'}
        <h1>Appearance</h1>
        <p class="lead">How nebula looks: the theme, colors, type, how much of each tool call shows, and how diffs read. <span class="mono">Ctrl +</span> and <span class="mono">Ctrl −</span> zoom the whole window ({Math.round(app.zoom * 100)}% now).</p>
        <div class="rows">
          <div class="row">
            <div class="rl"><div class="rn">Theme</div><div class="rd">Light or dark colors, or the system's setting.</div></div>
            <div class="themes small-themes">
              {#each [['system', 'System'], ['light', 'Light'], ['dark', 'Dark']] as [id, label] (id)}
                <button class="theme t-{id}" class:on={s?.theme === id} onclick={() => save({ theme: id as Settings['theme'] })} aria-pressed={s?.theme === id} title={label} aria-label={label}>
                  <span class="preview" aria-hidden="true"><span class="pn"></span><span class="pm"><span></span><span></span><span class="cta"></span></span></span>
                </button>
              {/each}
            </div>
          </div>
          <div class="row">
            <div class="rl"><div class="rn">Tool calls</div><div class="rd">Every call on its own row, or a run of them folded into one.</div></div>
            <select aria-label="Tool calls" value={look.density} onchange={(e) => setLook({ density: e.currentTarget.value as Look['density'] })}>
              <option value="detailed">Detailed</option>
              <option value="compact">Compact</option>
            </select>
          </div>
        </div>

        <h2>Visual style <span class="faint small">· colors apply to the dark theme</span></h2>
        <div class="rows">
          <div class="row">
            <div class="rl"><div class="rn">Accent</div><div class="rd">The call to action and what is switched on.</div></div>
            <div class="ctl">
              <select aria-label="Accent preset" value={ACCENTS.some(([v]) => v === look.accent) ? look.accent : 'custom'} onchange={(e) => e.currentTarget.value !== 'custom' && setLook({ accent: e.currentTarget.value })}>
                {#each ACCENTS as [v, label] (v)}<option value={v}>{label}</option>{/each}
                {#if !ACCENTS.some(([v]) => v === look.accent)}<option value="custom">Custom</option>{/if}
              </select>
              <label class="color"><input type="color" value={look.accent || DEFAULT_COLORS.accent} onchange={(e) => setLook({ accent: e.currentTarget.value })} aria-label="Accent color" /><input class="mono" value={look.accent || DEFAULT_COLORS.accent} onchange={(e) => hex('accent', e.currentTarget.value)} aria-label="Accent hex" /></label>
            </div>
          </div>
          {#each [['background', 'Background', 'The color behind the conversation.'], ['foreground', 'Foreground', 'The main text color.'], ['bubble', 'Your messages', 'The fill behind what you send.']] as [field, label, desc] (field)}
            {@const f = field as 'background' | 'foreground' | 'bubble'}
            <div class="row">
              <div class="rl"><div class="rn">{label}</div><div class="rd">{desc}</div></div>
              <div class="ctl">
                {#if look[f]}<button class="mini" onclick={() => setLook({ [f]: '' })}>Reset</button>{/if}
                <label class="color"><input type="color" value={look[f] || DEFAULT_COLORS[f]} onchange={(e) => setLook({ [f]: e.currentTarget.value })} aria-label="{label} color" /><input class="mono" value={look[f] || DEFAULT_COLORS[f]} onchange={(e) => hex(f, e.currentTarget.value)} aria-label="{label} hex" /></label>
              </div>
            </div>
          {/each}
          <div class="row">
            <div class="rl"><div class="rn">Font</div><div class="rd">Menus and controls.</div></div>
            <select aria-label="Font" value={look.uiFont} onchange={(e) => setLook({ uiFont: e.currentTarget.value as Look['uiFont'] })}>
              <option value="inter">Inter</option>
              <option value="system">The system's</option>
            </select>
          </div>
          <div class="row">
            <div class="rl"><div class="rn">UI font size</div><div class="rd">Interface text, in pixels.</div></div>
            <label class="range"><input type="range" min="11" max="17" step="0.5" value={look.uiSize} onchange={(e) => setLook({ uiSize: Number(e.currentTarget.value) })} aria-label="UI font size" /><span class="mono">{look.uiSize}</span></label>
          </div>
          <button class="adv" onclick={() => (advanced = !advanced)} aria-expanded={advanced}>Advanced <Icon name={advanced ? 'chevron-down' : 'chevron-right'} size={12} /></button>
          {#if advanced}
            <div class="row">
              <div class="rl"><div class="rn">Contrast</div><div class="rd">How strongly borders, panels and secondary text stand out from the background.</div></div>
              <label class="range"><input type="range" min="0" max="100" step="5" value={look.contrast} onchange={(e) => setLook({ contrast: Number(e.currentTarget.value) })} aria-label="Contrast" /><span class="mono">{look.contrast}</span></label>
            </div>
            <div class="row">
              <div class="rl"><div class="rn">Content font</div><div class="rd">The agents' answers and your messages.</div></div>
              <select aria-label="Content font" value={look.contentFont} onchange={(e) => setLook({ contentFont: e.currentTarget.value as Look['contentFont'] })}>
                <option value="ui">Same as the UI font</option>
                <option value="inter">Inter</option>
                <option value="system">The system's</option>
                <option value="serif">Serif</option>
              </select>
            </div>
            <div class="row">
              <div class="rl"><div class="rn">Code font</div><div class="rd">Code, tool output, diffs and the terminal.</div></div>
              <select aria-label="Code font" value={look.codeFont} onchange={(e) => setLook({ codeFont: e.currentTarget.value as Look['codeFont'] })}>
                <option value="jetbrains">JetBrains Mono</option>
                <option value="system">The system's monospace</option>
              </select>
            </div>
            <div class="row">
              <div class="rl"><div class="rn">Code font size</div><div class="rd">Code blocks, tool output and diffs, in pixels.</div></div>
              <label class="range"><input type="range" min="10" max="16" step="0.5" value={look.codeSize} onchange={(e) => setLook({ codeSize: Number(e.currentTarget.value) })} aria-label="Code font size" /><span class="mono">{look.codeSize}</span></label>
            </div>
            <div class="row">
              <div class="rl"><div class="rn">Terminal font size</div><div class="rd">The Terminal tool, in pixels.</div></div>
              <label class="range"><input type="range" min="10" max="20" step="0.5" value={look.terminalSize} onchange={(e) => setLook({ terminalSize: Number(e.currentTarget.value) })} aria-label="Terminal font size" /><span class="mono">{look.terminalSize}</span></label>
            </div>
            <div class="row">
              <div class="rl"><div class="rn">Reduce motion</div><div class="rd">Fewer animations. System follows your OS.</div></div>
              <select aria-label="Reduce motion" value={look.motion} onchange={(e) => setLook({ motion: e.currentTarget.value as Look['motion'] })}>
                <option value="system">System</option>
                <option value="reduce">Reduce</option>
                <option value="full">Full motion</option>
              </select>
            </div>
          {/if}
        </div>

        <h2>Diffs</h2>
        <div class="rows">
          <div class="row">
            <div class="rl"><div class="rn">Diff view</div><div class="rd">One column, or before and after side by side (Review).</div></div>
            <select aria-label="Diff view" value={look.diffView} onchange={(e) => setLook({ diffView: e.currentTarget.value as Look['diffView'] })}>
              <option value="unified">Unified</option>
              <option value="split">Side by side</option>
            </select>
          </div>
          <div class="row">
            <div class="rl"><div class="rn">Wrap long lines</div><div class="rd">In Review, pull requests and code review.</div></div>
            <button class="switch" role="switch" aria-checked={look.diffWrap} aria-label="Wrap long lines in diffs" onclick={() => setLook({ diffWrap: !look.diffWrap })}><span></span></button>
          </div>
          <div class="row">
            <div class="rl"><div class="rn">Diff markers</div><div class="rd">Mark changed lines with color, with + and −, or both.</div></div>
            <select aria-label="Diff markers" value={look.diffMarkers} onchange={(e) => setLook({ diffMarkers: e.currentTarget.value as Look['diffMarkers'] })}>
              <option value="both">Color and symbols</option>
              <option value="color">Color</option>
              <option value="symbols">Symbols</option>
            </select>
          </div>
          <div class="diffprev mono" aria-hidden="true">
            <div class="dl diff-row diff-del-bg"><span class="dn">2</span><span class="diff-sign">−</span><span class="diff-line">  surface: 'sidebar',</span></div>
            <div class="dl diff-row diff-add-bg add"><span class="dn">2</span><span class="diff-sign">+</span><span class="diff-line">  surface: 'sidebar-elevated', accent: 'orange', contrast: 68, wrapped: 'when the line is longer than the pane is wide'</span></div>
          </div>
        </div>

        <h2>Home</h2>
        <div class="rows">
          <div class="row">
            <div class="rl"><div class="rn">Background</div><div class="rd">Behind the task box on the start screen.</div></div>
            <div class="ctl">
              <label class="mini upload">Upload image<input type="file" accept="image/*" class="visually-hidden" onchange={uploadHome} /></label>
            </div>
          </div>
          <div class="bgs">
            {#each [['dots', 'Dots'], ['grid', 'Grid'], ['glow', 'Glow'], ['none', 'None'], ['image', 'Your image']] as [id, label] (id)}
              <button class="bg b-{id}" class:on={look.home === id} onclick={() => setLook({ home: id as Look['home'] })} aria-pressed={look.home === id}><span class="bgp" aria-hidden="true"></span>{label}</button>
            {/each}
          </div>
        </div>
      {:else if section === 'models'}
        <Models />
      {:else if section === 'providers'}
        <Providers />
      {:else if section === 'variables'}
        <Variables />
      {:else if section === 'connectors'}
        <Connectors />
      {:else if section === 'machines'}
        <h1>Machines</h1>
        <p class="lead">Machines this window opened workspaces on, over SSH, with your keys. nebula-core runs there (<span class="mono">just app-remote-install HOST</span> puts it in place).</p>
        <div class="table">
          <div class="th mono"><span class="grow">Host</span><span class="w-cat">State</span><span class="w-act"></span></div>
          <div class="tr"><span class="grow tname"><Icon name="display" size={14} /> This machine</span><span class="w-cat faint small">{app.remote ? '' : 'In use'}</span><span class="w-act">{#if app.remote}<button class="mini" onclick={() => app.disconnectRemote()}>Use</button>{/if}</span></div>
          {#each app.remoteHosts as h (h)}
            <div class="tr">
              <span class="grow tname mono"><Icon name="terminal" size={14} /> {h}</span>
              <span class="w-cat faint small">{app.remote === h ? 'Connected' : ''}</span>
              <span class="w-act">
                {#if app.remote !== h && inTauri()}<button class="mini" onclick={() => app.connectRemote(h)} disabled={!!app.connecting}>Connect</button>{/if}
                <button class="mini" onclick={() => forget(h)} aria-label="Forget {h}" title="Forget"><Icon name="x" size={11} /></button>
              </span>
            </div>
          {/each}
        </div>
        {#if inTauri()}
          <form class="addhost" onsubmit={(e) => (e.preventDefault(), app.connectRemote(newHost), (newHost = ''))}>
            <input class="mono" bind:value={newHost} placeholder="A host from your SSH config, or user@host" aria-label="New SSH host" />
            <Button variant="quiet" type="submit" disabled={!newHost.trim()}>Connect</Button>
          </form>
        {:else}
          <p class="note faint below">Another machine is added from nebula's own window. This is its page in a browser, which cannot open an SSH connection.</p>
        {/if}
      {:else if section === 'history'}
        <h1>Session history</h1>
        <p class="lead">The sessions of opencode, Claude Code and Antigravity, the ones started in a terminal too. Resume one as an agent, or archive it.</p>
        {#if !app.ws}
          <p class="faint">Open a workspace: its opencode lists the sessions.</p>
        {:else}
          <div class="tabs" role="tablist">
            <button role="tab" aria-selected={histTab === 'active'} class:on={histTab === 'active'} onclick={() => (histTab = 'active')}>Active</button>
            <button role="tab" aria-selected={histTab === 'archived'} class:on={histTab === 'archived'} onclick={() => (histTab = 'archived')}>Archived</button>
          </div>
          <div class="hbar">
            <label class="finder grow"><Icon name="search" size={13} /><span class="visually-hidden">Search sessions</span><input bind:value={histQuery} oninput={histTyped} placeholder="Search sessions by title" /></label>
            <div class="seg" role="radiogroup" aria-label="Where">
              <button role="radio" aria-checked={!histAll} class:on={!histAll} onclick={() => (histAll = false)}>{app.ws.name}</button>
              <button role="radio" aria-checked={histAll} class:on={histAll} onclick={() => (histAll = true)}>Every folder</button>
            </div>
          </div>
          <div class="table htable">
            <div class="th mono"><span class="grow">Title</span><span class="w-cat">Updated</span><span class="w-act"></span></div>
            {#if hist === null}
              <div class="tr faint small">Asking opencode…</div>
            {:else}
              {#each hist as r (r.id)}
                <div class="tr">
                  <span class="grow">
                    <span class="tname ellipsis">{r.title || 'Untitled session'}</span>
                    <span class="faint small ellipsis block2">{engineName(r.engine)} · {r.here ? app.ws.name : folderName(r.directory)}{#if !r.here} · <span class="mono">{r.directory}</span>{/if}</span>
                  </span>
                  <span class="w-cat faint small">{r.updated ? ago(r.updated) : ''}</span>
                  <span class="w-act hmore">
                    {#if r.agent && !r.archived}<button class="mini" onclick={() => ((app.settingsPage = false), app.select(r.id))}>Open</button>
                    {:else if histTab === 'active'}<button class="mini" onclick={() => resumeRow(r, engineOf(r.engine) !== 'opencode' && !r.here ? r.directory : undefined)}>{r.archived ? 'Restore' : r.here || engineOf(r.engine) !== 'opencode' ? 'Resume' : 'Move here'}</button>{/if}
                    <button class="mini icon" aria-label="More for {r.title}" aria-expanded={histMenu === r.id} onclick={() => (histMenu = histMenu === r.id ? null : r.id)}><Icon name="more" size={13} /></button>
                    {#if histMenu === r.id}
                      <div class="hmenu" role="menu">
                        {#if !r.here && r.directory}<button role="menuitem" onclick={() => resumeRow(r, r.directory)}><Icon name="folder" size={13} /> Resume in {folderName(r.directory)}</button>{/if}
                        <button role="menuitem" onclick={() => archiveRow(r, histTab === 'active')}><Icon name="archive" size={13} /> {histTab === 'active' ? 'Archive' : 'Unarchive'}</button>
                        <button role="menuitem" onclick={async () => ((histMenu = null), app.toast((await copy(r.id)) ? 'ok' : 'error', 'Session ID copied'))}><Icon name="copy" size={13} /> Copy session ID</button>
                      </div>
                    {/if}
                  </span>
                </div>
              {:else}
                <div class="tr faint small">{histQuery ? 'No session has that in its title.' : histTab === 'archived' ? 'No archived sessions.' : 'No sessions here: look in every folder.'}</div>
              {/each}
            {/if}
          </div>
        {/if}
      {:else if section === 'playbooks'}
        <h1>Playbooks</h1>
        <p class="lead">Procedures an agent follows step by step. Add your own as Markdown in <span class="mono">~/.config/nebula/playbooks</span> or in the workspace's <span class="mono">.nebula/playbooks</span>.</p>
        <div class="table">
          <div class="th mono"><span class="grow">Playbook</span><span class="w-desc">Description</span><span class="w-cat">Steps</span></div>
          {#each app.ws?.playbooks ?? [] as p (p.id)}
            <div class="tr"><span class="grow tname">{p.name}{#if p.danger}<span class="prod">prod</span>{/if}</span><span class="w-desc faint small">{p.description}</span><span class="w-cat mono small">{p.steps.length}</span></div>
          {:else}
            <div class="tr faint small">Open a workspace to see its playbooks.</div>
          {/each}
        </div>
      {:else if section === 'skills'}
        <h1>Skills</h1>
        <p class="lead">opencode's skills, at hand for every agent; the composer's + loads one into an agent at once.</p>
        <div class="table">
          <div class="th mono"><span class="grow">Skill</span><span class="w-desc wide">Description</span></div>
          {#each app.ws?.skills ?? [] as k (k.id)}
            <div class="tr"><span class="grow tname">{k.name}</span><span class="w-desc wide faint small">{k.description}</span></div>
          {:else}
            <div class="tr faint small">{app.ws ? 'opencode reported no skills.' : 'Open a workspace to see its skills.'}</div>
          {/each}
        </div>
      {:else if section === 'keyboard'}
        <h1>Keyboard</h1>
        <p class="lead">Every shortcut. They work from anywhere in the window, the terminal included.</p>
        {#each KEYS as g (g.group)}
          <h2>{g.group}</h2>
          <div class="table keys">
            {#each g.keys as [k, what] (what)}
              <div class="tr"><span class="grow">{what}</span><kbd>{k}</kbd></div>
            {/each}
          </div>
        {/each}
      {:else}
        <h1>About</h1>
        <p class="lead">nebula {app.snap?.version}: a workspace for agents running on opencode, Claude Code and Antigravity. It is not made or endorsed by Anthropic or Google.</p>
        <div class="table">
          <div class="tr"><span class="grow">Core</span><span class="mono small">{app.snap?.version}</span></div>
          <div class="tr"><span class="grow">opencode</span><span class="mono small">{app.ws?.server.version ?? '—'}</span></div>
          <div class="tr"><span class="grow">Running on</span><span class="mono small">{app.remote ?? 'this machine'}</span></div>
          <div class="tr"><span class="grow">License</span><span class="small">MIT</span></div>
        </div>
      {/if}
    </div>
  </main>
</div>

<svelte:window onkeydown={(e) => e.key === 'Escape' && !(e.target as HTMLElement).closest('input, textarea, select') && (e.preventDefault(), (app.settingsPage = false))} />

<style>
  .settings {
    position: fixed;
    inset: 0;
    z-index: 50;
    display: grid;
    grid-template-columns: var(--nav) minmax(0, 1fr);
    background: var(--bg-1);
  }
  .snav {
    display: flex;
    flex-direction: column;
    gap: 1px;
    padding: 12px 8px;
    background: var(--nav-bg);
    border-right: 1px solid var(--line);
    overflow-y: auto;
  }
  .back {
    display: flex;
    align-items: center;
    gap: 6px;
    height: 28px;
    padding: 0 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    text-align: left;
  }
  .back :global(.icon) {
    transform: rotate(180deg);
  }
  .back:hover {
    background: var(--hover);
    color: var(--text);
  }
  .snav .finder {
    margin: 8px 0 14px;
  }
  .glabel {
    padding: 10px 10px 4px;
    color: var(--text-3);
    font-size: 11px;
    text-transform: uppercase;
    letter-spacing: 0.06em;
  }
  .sitem {
    display: flex;
    align-items: center;
    gap: 9px;
    height: 30px;
    padding: 0 10px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    text-align: left;
  }
  .sitem:hover {
    background: var(--hover);
    color: var(--text);
  }
  .sitem.on {
    background: var(--raised-2);
    color: var(--text);
  }
  .content {
    overflow-y: auto;
  }
  .page {
    width: min(1024px, calc(100% - 96px));
    margin: 0 auto;
    padding: 56px 0 80px;
  }
  /* what every section is made of: the ones in screens/settings use it too */
  .settings :global {
    .note {
      margin: -4px 0 10px;
      font-size: var(--text-sm);
      line-height: 1.5;
    }
    .page > h1 {
      margin: 0;
      font-size: 28px;
      font-weight: 400;
      letter-spacing: -0.015em;
    }
    .lead {
      margin: 6px 0 28px;
      color: var(--text-2);
    }
    .page > h2 {
      margin: 28px 0 10px;
      font-size: var(--text-md);
      font-weight: 600;
    }
    .table {
      background: var(--bg-2);
      overflow: hidden;
    }
    .th,
    .tr {
      display: flex;
      align-items: center;
      gap: 16px;
      min-height: 48px;
      padding: 8px 14px;
    }
    .th {
      min-height: 36px;
      background: var(--raised);
      color: var(--text-3);
      font-size: 11px;
      text-transform: uppercase;
      letter-spacing: 0.04em;
    }
    .tr + .tr,
    .th + .tr {
      border-top: 1px solid var(--line-2);
    }
    .grow {
      flex: 1;
      min-width: 0;
    }
    .tname {
      display: flex;
      align-items: center;
      gap: 9px;
      font-weight: 500;
    }
    /* one line that ends in dots: a flex row would cut it */
    .tname.ellipsis {
      display: block;
    }
    .w-desc {
      width: 40%;
    }
    .w-desc.wide {
      width: 64%;
    }
    .w-cat {
      width: 130px;
    }
    .w-act {
      width: 130px;
      display: flex;
      justify-content: flex-end;
      gap: 6px;
    }
    @media (max-width: 900px) {
      .row select,
      .row > input,
      .color {
        width: 200px;
      }
      .w-cat {
        width: 76px;
      }
      .w-act {
        width: 110px;
      }
    }
    .cat {
      padding: 2px 7px;
      border: 1px solid var(--line-2);
      border-radius: var(--radius-sm);
      color: var(--text-2);
      font-size: 11px;
    }
    .small {
      font-size: var(--text-sm);
    }
    .block {
      display: block;
    }
    .mini {
      display: grid;
      place-items: center;
      min-width: 26px;
      height: 26px;
      padding: 0 8px;
      border: 1px solid var(--line-2);
      border-radius: var(--radius-sm);
      background: var(--bg);
      font-size: var(--text-sm);
    }
    .mini:hover:not(:disabled) {
      border-color: var(--line-3);
    }
    .mini.wide {
      padding: 0 12px;
    }
    .state.ok {
      display: flex;
      align-items: center;
      gap: 5px;
      color: var(--text-2);
      font-size: var(--text-sm);
    }
    .state.ok :global(.icon) {
      color: var(--ok);
    }
    .prod {
      padding: 0 5px;
      border-radius: var(--radius);
      background: var(--bad-bg);
      color: var(--bad);
      font-size: 10.5px;
      font-weight: 600;
    }
    .field {
      display: flex;
      flex-direction: column;
      gap: 6px;
      max-width: 560px;
      margin-bottom: 14px;
    }
    .field label {
      font-weight: 500;
    }
    .field input,
    .addhost input {
      height: 32px;
      padding: 0 10px;
      border: 1px solid var(--line-2);
      border-radius: var(--radius);
      background: var(--bg);
    }
    .help {
      font-size: var(--text-sm);
    }
    .actions {
      margin-bottom: 8px;
    }
    .page > .seg {
      margin-bottom: 14px;
    }
    .note.below {
      margin: 12px 0 0;
    }
    .rows {
      display: flex;
      flex-direction: column;
    }
    .row {
      display: flex;
      flex-wrap: wrap;
      align-items: center;
      gap: 8px 24px;
      min-height: 56px;
      padding: 10px 0;
      border-bottom: 1px solid var(--line);
    }
    .rl {
      flex: 1 1 180px;
      min-width: 0;
    }
    .rn {
      font-weight: 500;
    }
    .rd {
      margin-top: 2px;
      color: var(--text-3);
      font-size: var(--text-sm);
    }
    .told {
      color: var(--warn);
    }
    .row select {
      width: 250px;
    }
    .row > input,
    .color {
      height: 30px;
      width: 250px;
      padding: 0 10px;
      border: 1px solid var(--line-2);
      border-radius: var(--radius);
      background: var(--bg);
      color: var(--text);
    }
    .ctl {
      display: flex;
      align-items: center;
      gap: 8px;
    }
    .ctl select {
      width: 120px;
    }
  }
  .color {
    display: flex;
    align-items: center;
    gap: 8px;
    width: 170px;
  }
  .color input[type='color'] {
    width: 16px;
    height: 16px;
    padding: 0;
    border: 0;
    background: none;
  }
  .color input[type='color']::-webkit-color-swatch-wrapper {
    padding: 0;
  }
  .color input[type='color']::-webkit-color-swatch {
    border: 1px solid var(--line-3);
    border-radius: 2px;
  }
  .color input.mono {
    flex: 1;
    min-width: 0;
    border: 0;
    outline: none;
    background: transparent;
    color: var(--text);
  }
  .range {
    display: flex;
    align-items: center;
    gap: 12px;
    width: 250px;
  }
  .range input {
    flex: 1;
    accent-color: var(--cta);
  }
  .range span {
    width: 30px;
    text-align: right;
    color: var(--text-3);
  }
  .adv {
    align-self: flex-start;
    display: flex;
    align-items: center;
    gap: 6px;
    margin: 12px 0 4px;
    border: 0;
    background: none;
    color: var(--text-2);
  }
  .diffprev {
    margin: 12px 0 4px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    overflow: hidden;
    line-height: 1.6;
  }
  .dl {
    display: grid;
    grid-template-columns: 32px 16px 1fr;
    white-space: pre;
    overflow: hidden;
    background: var(--diff-del);
    color: var(--diff-del-text);
  }
  .dl.add {
    background: var(--diff-add);
    color: var(--diff-add-text);
  }
  .dn {
    padding-right: 8px;
    text-align: right;
    color: var(--text-3);
  }
  .bgs {
    display: grid;
    grid-template-columns: repeat(5, 1fr);
    gap: 12px;
    padding: 12px 0;
  }
  .bg {
    display: flex;
    flex-direction: column;
    gap: 6px;
    padding: 0;
    border: 0;
    background: none;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .bg.on {
    color: var(--text);
  }
  .bgp {
    height: 72px;
    border-radius: var(--radius);
    background-color: var(--bg);
    box-shadow: 0 0 0 1px var(--line-2);
  }
  .bg.on .bgp {
    box-shadow: 0 0 0 2px var(--cta);
  }
  .b-dots .bgp {
    background-image: radial-gradient(var(--line-3) 1px, transparent 1px);
    background-size: 4px 4px;
  }
  .b-grid .bgp {
    background-image: linear-gradient(var(--line-2) 1px, transparent 1px), linear-gradient(90deg, var(--line-2) 1px, transparent 1px);
    background-size: 12px 12px;
  }
  .b-glow .bgp {
    background-image: radial-gradient(ellipse 70% 60% at 50% 110%, color-mix(in srgb, var(--cta) 45%, transparent), transparent 70%);
  }
  .b-image .bgp {
    background-image: linear-gradient(135deg, var(--raised-2) 25%, transparent 25%, transparent 50%, var(--raised-2) 50%, var(--raised-2) 75%, transparent 75%);
    background-size: 12px 12px;
  }
  .upload {
    cursor: pointer;
  }
  .small-themes .preview {
    width: 84px;
    height: 54px;
  }
  .small-themes .pm {
    padding: 8px;
    gap: 4px;
  }
  .small-themes .pm span {
    height: 4px;
  }
  .pm .cta {
    width: 30%;
    background: var(--cta) !important;
  }
  .tabs {
    display: flex;
    gap: 18px;
    margin-bottom: 14px;
    border-bottom: 1px solid var(--line);
  }
  .tabs button {
    position: relative;
    height: 32px;
    padding: 0 2px;
    border: 0;
    background: none;
    color: var(--text-2);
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
  .nomatch {
    margin: 4px 10px;
  }
  .keys .tr {
    min-height: 40px;
  }
  .hbar {
    display: flex;
    align-items: center;
    gap: 10px;
    margin-bottom: 10px;
  }
  .htable .tr {
    min-height: 52px;
  }
  .block2 {
    display: block;
    margin-top: 2px;
  }
  .hmore {
    position: relative;
  }
  .mini.icon {
    width: 26px;
    padding: 0;
    display: grid;
    place-items: center;
  }
  .hmenu {
    position: absolute;
    right: 0;
    top: 30px;
    z-index: 20;
    min-width: 210px;
    padding: 4px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    display: flex;
    flex-direction: column;
  }
  .hmenu button {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 30px;
    padding: 0 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
  }
  .hmenu button:hover {
    background: var(--hover);
  }
  .themes {
    display: flex;
    gap: 14px;
  }
  .theme {
    display: flex;
    flex-direction: column;
    gap: 8px;
    padding: 0;
    border: 0;
    background: transparent;
    color: var(--text-2);
  }
  .theme.on {
    color: var(--text);
  }
  .preview {
    display: flex;
    width: 168px;
    height: 104px;
    border-radius: var(--radius-lg);
    overflow: hidden;
    box-shadow: 0 0 0 1px var(--line-2);
  }
  .theme.on .preview {
    box-shadow: 0 0 0 2px var(--cta);
  }
  .pn {
    width: 30%;
  }
  .pm {
    flex: 1;
    display: flex;
    flex-direction: column;
    gap: 6px;
    padding: 12px;
  }
  .pm span {
    height: 8px;
    border-radius: 2px;
  }
  .pm span:nth-child(2) {
    width: 70%;
  }
  .pm span:nth-child(3) {
    width: 50%;
  }
  .t-dark .preview {
    background: #121212;
  }
  .t-dark .pn {
    background: #181818;
  }
  .t-dark .pm span {
    background: #2a2a2a;
  }
  .t-light .preview {
    background: #fff;
  }
  .t-light .pn {
    background: #f1f1f1;
  }
  .t-light .pm span {
    background: #e2e2e2;
  }
  .t-system .preview {
    background: linear-gradient(135deg, #121212 50%, #fff 50%);
  }
  .t-system .pn {
    background: linear-gradient(135deg, #181818 50%, #f1f1f1 50%);
  }
  .t-system .pm span {
    background: #7a7a7a;
  }
  .addhost {
    display: flex;
    gap: 8px;
    max-width: 560px;
    margin-top: 12px;
  }
  .addhost input {
    flex: 1;
  }
</style>
