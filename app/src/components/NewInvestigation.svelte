<script lang="ts">
  // A new investigation: a template (web, Android, a blocked scraper, a load test, or your own), then where it lives
  // (this machine or one over SSH, a folder there) and what it is about. Creating it makes the folder, opens it, and
  // starts the template's agents, each with its part of the task.
  import { focusHere } from '../lib/focus';
  import { untrack } from 'svelte';
  import { fade, fly, scale } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { inTauri } from '../lib/api';
  import Icon from './Icon.svelte';
  import Button from './Button.svelte';
  import FolderBrowser from './FolderBrowser.svelte';

  type Tpl = { id: string; name: string; desc: string; task: string; agents: { name: string; part: string }[] };
  const TEMPLATES: Tpl[] = [
    { id: 'web', name: 'Web app and API', desc: 'Map the routes, the session and its tokens; find out what a client must send.', task: 'The web app at <url> and its API. Map how it logs in and keeps the session, and what each request needs.', agents: [
      { name: 'Flow and routes', part: 'Capture the flow through the proxy and record every route in order, with what it needs (kind route and request).' },
      { name: 'Session and tokens', part: 'Find how the session is made and refreshed: cookies, tokens (decode the JWTs), their expiry, and record them (kind credential and token).' },
    ] },
    { id: 'android', name: 'Android app', desc: 'Unpack the APK, read its native code and watch its traffic.', task: 'The Android app <package>. Find out how it talks to its API and what protects it.', agents: [
      { name: 'Static analysis', part: 'Decode the APK: manifest, permissions, endpoints in the code, and the protections (pinning, root and emulator checks). Record them (kind protection and route).' },
      { name: 'Traffic and API', part: 'Run the app in the emulator through the proxy and record its requests in order, with their headers and what each one needs (kind request).' },
      { name: 'Native library', part: 'Read the native libraries for what they compute (signatures, keys, checks) and record it (kind crypto).' },
    ] },
    { id: 'scraper', name: 'Blocked scraper', desc: 'Find out why a scraper is told apart from the real client.', task: 'Our scraper for <site> is blocked (or gets different data) while the real client works. Find out why.', agents: [
      { name: 'Compare requests', part: "Capture the real client's requests and the scraper's, side by side, and record what differs: headers, their order, TLS, cookies (kind request)." },
      { name: 'Protections', part: 'Find the anti-bot protections in play (their scripts, cookies, challenges) and how each one decides (kind protection).' },
    ] },
    { id: 'load', name: 'Load test', desc: 'Measure a change locally and through the proxy before it reaches production.', task: 'Measure <change> before it ships: success rate and latency, locally and through the proxy.', agents: [
      { name: 'Load test', part: 'Write and run the load test against staging only, through the proxy; record success rate and latency over time (kind measurement) before and after the change.' },
    ] },
    { id: 'custom', name: 'Custom', desc: 'Describe your own goal and set it up from scratch.', task: '', agents: [] },
  ];

  let step = $state<1 | 2>(1);
  let tpl = $state<Tpl>(TEMPLATES[0]);
  let name = $state('');
  let task = $state('');
  let parent = $state('');
  let busy = $state(false);
  let picking = $state(false);
  const machine = $derived(app.remote ?? 'this machine');

  // reset when it opens, and only then: a new snapshot while it is open must not undo the choice
  $effect(() => {
    if (app.investigationOpen)
      untrack(() => {
        step = 1;
        tpl = TEMPLATES[0];
        name = '';
        busy = false;
        picking = false;
        parent = app.ws?.dir ? app.ws.dir.replace(/[\\/][^\\/]+[\\/]?$/, '') : '';
      });
  });
  function next() {
    task = tpl.task;
    step = 2;
  }
  function close() {
    if (!busy) app.investigationOpen = false;
  }
  async function pickParent() {
    if (inTauri() && !app.remote) {
      const { open } = await import('@tauri-apps/plugin-dialog');
      const dir = await open({ directory: true, title: 'Where the investigation folder goes' });
      if (typeof dir === 'string') parent = dir;
    } else picking = true;
  }
  async function create() {
    if (!name.trim() || !parent || busy) return;
    busy = true;
    const made = await app.run<{ path: string }>('fs.mkdir', { dir: parent, name: name.trim() });
    if (!made) return void (busy = false);
    await app.openWorkspace(made.path);
    if (!app.ws) return void (busy = false);
    const t = task.trim();
    if (tpl.agents.length) {
      for (const a of tpl.agents) await app.quickAgent({ name: a.name, goal: a.part }, `${t}\n\nYour part: ${a.part}`);
    } else if (t) {
      await app.quickAgent(undefined, t);
    } else {
      app.showHome();
    }
    busy = false;
    app.investigationOpen = false;
  }
  // how many agents the drawing shows
  const count = $derived(Math.max(1, tpl.agents.length));
</script>

{#if app.investigationOpen}
  <div class="scrim" transition:fade={{ duration: 140 }} onclick={close} role="presentation"></div>
  <div class="dlg" role="dialog" tabindex="-1" aria-modal="true" aria-label="New investigation" transition:scale={{ start: 0.97, duration: 180, easing: cubicOut }}>
    <div class="art" aria-hidden="true">
      <svg viewBox="0 0 300 300" class="draw">
        <!-- the investigation as a line; its agents branch off and come back -->
        <line x1="20" y1="190" x2="280" y2="190" class="track" />
        {#key count}
          <g in:fade={{ duration: 250 }}>
            <path d="M 70 190 C 90 190, 90 {130 - count * 4}, 110 {130 - count * 4}" class="branch" />
            <path d="M 190 {130 - count * 4} C 210 {130 - count * 4}, 210 190, 230 190" class="branch" />
            <rect x="96" y={104 - count * 4} width="108" height={52} rx="2" class="box" />
            {#each Array(count) as _, i (i)}
              {@const cx = 150 + (i - (count - 1) / 2) * 32}
              <g class="agent" style="animation-delay: {i * 0.35}s">
                <circle cx={cx} cy={130 - count * 4} r="12" class="ball" />
                <text x={cx} y={134 - count * 4} class="letter">{String.fromCharCode(65 + i)}</text>
              </g>
            {/each}
          </g>
        {/key}
        <circle cx="40" cy="190" r="8" class="node" />
        <circle cx="70" cy="190" r="8" class="node" />
        <circle cx="230" cy="190" r="8" class="node" />
        <circle cx="262" cy="190" r="14" class="node end" />
        <rect x="144" y={78 - count * 4} width="10" height="10" class="signal" />
      </svg>
    </div>

    <div class="side">
      <header class="dh">
        <span class="mono faint">New investigation</span>
        <button class="x" aria-label="Close" onclick={close}><Icon name="x" size={14} /></button>
      </header>

      {#if step === 1}
        <div class="stepbody" in:fly={{ x: 10, duration: 180 }}>
          <h2>Start with a template</h2>
          <ul class="tpls" role="radiogroup" aria-label="Templates">
            {#each TEMPLATES as t (t.id)}
              <li><button role="radio" aria-checked={tpl.id === t.id} class:on={tpl.id === t.id} onclick={() => (tpl = t)} ondblclick={next} title={t.agents.length ? `Opens ${t.agents.map((a) => a.name).join(", ")}` : undefined}>
                <span class="tn">{t.name}</span>
                <span class="td faint">{t.desc}</span>
              </button></li>
            {/each}
          </ul>
          <div class="foot" data-act><Button variant="primary" onclick={next}>Continue</Button></div>
        </div>
      {:else}
        <div class="stepbody" in:fly={{ x: 10, duration: 180 }}>
          <h2>{tpl.name}</h2>
          <div class="field">
            <label for="ni-name">Name <span class="faint">the folder it lives in</span></label>
            <input id="ni-name" bind:value={name} placeholder="lume-refresh" autocomplete="off" spellcheck="false" use:focusHere />
          </div>
          <div class="field">
            <span class="lbl">Where <span class="faint">on {machine}</span></span>
            <button class="where mono" onclick={pickParent}><Icon name="folder" size={13} /> <span class="ellipsis">{parent || 'Choose a folder…'}</span>{#if parent && name.trim()}<span class="faint">/{name.trim()}</span>{/if}</button>
            {#if picking}
              <div class="picker"><FolderBrowser onopen={(d) => ((parent = d), (picking = false))} /></div>
            {/if}
          </div>
          <div class="field">
            <label for="ni-task">What it is about <span class="faint">{tpl.agents.length ? `${tpl.agents.length} agents start with it, each with its part` : 'the first agent starts with it'}</span></label>
            <textarea id="ni-task" rows="4" bind:value={task} placeholder="What should the agents find out?"></textarea>
          </div>
          <div class="foot" data-act>
            <Button variant="ghost" onclick={() => (step = 1)} disabled={busy}>Back</Button>
            <Button variant="primary" onclick={create} disabled={!name.trim() || !parent || busy}>{busy ? 'Creating…' : 'Create investigation'}</Button>
          </div>
        </div>
      {/if}
    </div>
  </div>
{/if}

<!-- Escape closes it wherever the focus is -->
<svelte:window onkeydown={(e) => app.investigationOpen && e.key === 'Escape' && (e.preventDefault(), close())} />

<style>
  .scrim {
    position: fixed;
    inset: 0;
    z-index: 60;
    background: var(--scrim);
    backdrop-filter: blur(2px);
  }
  .dlg {
    position: fixed;
    z-index: 61;
    left: 50%;
    top: 50%;
    translate: -50% -50%;
    width: min(720px, calc(100vw - 48px));
    height: min(580px, calc(100vh - 48px));
    display: grid;
    grid-template-columns: 1fr 1fr;
    border-radius: var(--radius-xl);
    background: var(--bg-1);
    overflow: hidden;
    box-shadow: var(--shadow-pop);
  }
  .art {
    display: grid;
    place-items: center;
    background-color: var(--bg-3);
    background-image: radial-gradient(var(--line-2) 1px, transparent 1px);
    background-size: 8px 8px;
    border-right: 1px solid var(--line-2);
  }
  .draw {
    width: 82%;
    color: var(--text);
  }
  .track {
    stroke: var(--text);
    stroke-width: 3;
  }
  .branch {
    fill: none;
    stroke: var(--text);
    stroke-width: 1.5;
  }
  .box {
    fill: none;
    stroke: var(--text-2);
    stroke-width: 1;
    stroke-dasharray: 3 3;
  }
  .node {
    fill: var(--text);
  }
  .node.end {
    fill: var(--text);
    stroke: var(--bg-1);
    stroke-width: 4;
  }
  .ball {
    fill: var(--bg-1);
    stroke: var(--text);
    stroke-width: 1.5;
  }
  .letter {
    fill: var(--text);
    font-family: var(--font-mono);
    font-size: 11px;
    text-anchor: middle;
  }
  .agent {
    animation: bob 2.4s ease-in-out infinite;
    transform-box: fill-box;
  }
  @keyframes bob {
    50% {
      transform: translateY(-3px);
    }
  }
  .signal {
    fill: var(--cta);
    animation: blink 1.6s steps(2, jump-none) infinite;
  }
  @keyframes blink {
    50% {
      opacity: 0.25;
    }
  }
  @media (prefers-reduced-motion: reduce) {
    .agent,
    .signal {
      animation: none;
    }
  }
  .side {
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
    padding: 18px 16px 16px;
  }
  .dh {
    display: flex;
    align-items: center;
    font-size: 11.5px;
  }
  .dh span {
    flex: 1;
  }
  .x {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-2);
  }
  .x:hover {
    background: var(--hover);
  }
  .stepbody {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
  }
  h2 {
    margin: 14px 0 14px;
    font-size: var(--text-xl);
    font-weight: 600;
    letter-spacing: -0.015em;
  }
  .tpls {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .tpls button {
    width: 100%;
    display: flex;
    flex-direction: column;
    gap: 2px;
    padding: 9px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: transparent;
    text-align: left;
  }
  .tpls button:hover {
    border-color: var(--line-3);
  }
  .tpls button.on {
    border-color: var(--text);
    box-shadow: inset 0 0 0 1px var(--text);
  }
  .tn {
    font-size: var(--text-sm);
    font-weight: 500;
  }
  .td {
    font-size: var(--text-xs);
  }
  .foot {
    display: flex;
    justify-content: flex-end;
    gap: 8px;
    padding-top: 14px;
    margin-top: auto;
  }
  .field {
    display: flex;
    flex-direction: column;
    gap: 6px;
    margin-bottom: 14px;
  }
  .field label,
  .lbl {
    font-weight: 500;
  }
  .field input,
  .field textarea {
    padding: 7px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    resize: none;
  }
  .where {
    display: flex;
    align-items: center;
    gap: 7px;
    min-width: 0;
    height: 32px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    font-size: 12px;
    text-align: left;
  }
  .picker {
    max-height: 240px;
    overflow: hidden;
  }
  .picker :global(.list) {
    height: 140px;
  }
</style>
