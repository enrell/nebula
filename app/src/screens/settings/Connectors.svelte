<script lang="ts">
  // MCP servers set up once for every engine, on in the modes chosen; and the commands of this machine nebula uses
  import { app } from '../../lib/app.svelte';
  import type { ConnectMethod, Connector, Settings, WorkMode } from '../../lib/types';
  import { claudeSignIn, KNOWN, WORK_MODES } from '../../lib/connect';
  import { copy } from '../../lib/export';
  import Icon from '../../components/Icon.svelte';
  import Button from '../../components/Button.svelte';
  import Dialog from '../../components/Dialog.svelte';
  import ConnectDialog from '../../components/ConnectDialog.svelte';
  import { watch } from '../../lib/watch.svelte';
  import { Tools, TOOL_PAGE } from '../../lib/tools.svelte';
  import { openOutside } from '../../lib/open';
  import { untrack } from 'svelte';

  const s = $derived(app.settings);
  const list = $derived(s?.connectors ?? []);
  const save = (connectors: Connector[]) => app.saveSettings({ ...$state.snapshot(s!), connectors: $state.snapshot(connectors) } as Settings);
  const put = (c: Connector) => save(list.some((x) => x.id === c.id) ? list.map((x) => (x.id === c.id ? c : x)) : [...list, c]);

  type State = { status?: string; error?: string; integration?: string; methods?: ConnectMethod[] };
  let states = $state<{ opencode: Record<string, State>; claude: Record<string, State> | null; on: string[] } | null>(null);
  let seq = 0;
  async function look() {
    if (!app.ws || !list.length) return void (states = null);
    const n = ++seq;
    try {
      const r = await app.call<typeof states>('mcp.status');
      if (n === seq) states = r;
    } catch {
      // opencode is starting: asked again when the connectors change or the page opens
    }
  }
  watch(() => [app.connectorsRev, app.ws?.dir, app.ws?.server.status, list.map((c) => c.id)], () => {
    void look();
    // a server takes a moment to answer, and a sign-in may end in the browser
    const t = setInterval(look, 4000);
    return () => clearInterval(t);
  });
  const WORDS: Record<string, string> = { connected: 'connected', needs_auth: 'not signed in', 'needs-auth': 'not signed in', needs_client_registration: 'not signed in', failed: 'failed', pending: 'connecting…', disabled: 'off' };
  const tone = (st?: string) => (st === 'connected' ? 'ok' : st === 'failed' ? 'bad' : st?.startsWith('needs') ? 'warn' : '');

  let target = $state<{ id: string; name: string; methods: ConnectMethod[] } | null>(null);
  let editing = $state(false);
  let draft = $state<{ was: string; name: string; url: string; command: string; env: string; kind: 'url' | 'command'; modes: WorkMode[]; ask: boolean }>({ was: '', name: '', url: '', command: '', env: '', kind: 'url', modes: [], ask: true });
  let asked = $state('');
  function edit(c?: Connector) {
    draft = { was: c?.id ?? '', name: c?.name ?? '', url: c?.url ?? '', command: (c?.command ?? []).join(' '), env: (c?.env ?? []).join(' '), kind: c?.command?.length ? 'command' : 'url', modes: [...(c?.modes ?? WORK_MODES.map((m) => m.id))], ask: c?.ask ?? true };
    editing = true;
  }
  async function saveDraft() {
    const d = $state.snapshot(draft);
    const id = d.was || d.name.toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-|-$/g, '');
    if (!d.was && list.some((x) => x.id === id)) return app.toast('error', `There is a connector called ${list.find((x) => x.id === id)!.name} already: change that one, or give this another name`);
    const words = (t: string) => t.trim().split(/[\s,]+/).filter(Boolean);
    // refused: the reason is a toast, and what was typed stays
    if (await put({ id, name: d.name.trim(), modes: d.modes, ask: d.ask, ...(d.kind === 'url' ? { url: d.url.trim() } : { command: words(d.command), env: words(d.env) }) })) editing = false;
  }
  const flip = (c: Connector, m: WorkMode) => put({ ...$state.snapshot(c), modes: c.modes.includes(m) ? c.modes.filter((x) => x !== m) : [...c.modes, m] });
  async function remove(c: Connector) {
    if (asked !== c.id) return void (asked = c.id);
    asked = '';
    await save(list.filter((x) => x.id !== c.id));
  }
  const known = $derived(KNOWN.filter((k) => !list.some((c) => c.id === k.connector.id)));

  // the commands of this machine
  const tools = new Tools();
  let checking = $state(false);
  async function check() {
    checking = true;
    await tools.check(TOOLS.map((c) => c.id));
    checking = false;
  }
  $effect(() => untrack(() => void check()));
  const TOOLS = [
    { id: 'opencode', name: 'opencode', icon: 'sparkle', what: 'Runs the agents. Found on PATH or where its installers put it.', how: '', cat: 'Agents' },
    { id: 'claude', name: 'Claude Code', icon: 'sparkle', what: 'Runs the Claude agents, with the sign-in you made in a terminal.', how: 'claude auth login', cat: 'Agents' },
    { id: 'antigravity', name: 'Antigravity', icon: 'sparkle', what: 'Runs the Antigravity agents, with the sign-in you made in a terminal.', how: 'agy', cat: 'Agents' },
    { id: 'gh', name: 'GitHub', icon: 'github', what: 'Pull requests, reviews and repositories, through the gh command.', how: 'gh auth login', cat: 'Source control' },
    { id: 'glab', name: 'GitLab', icon: 'gitlab', what: 'Merge requests and projects, through the glab command.', how: 'glab auth login', cat: 'Source control' },
    { id: 'ssh', name: 'OpenSSH', icon: 'terminal', what: 'Workspaces on other machines, with your keys.', how: '', cat: 'Machines' },
  ];
  const copied = async (text: string) => app.toast((await copy(text)) ? 'ok' : 'error', `Copied: ${text}`);
</script>

<h1>Connectors</h1>
<p class="lead">Services your agents can use, through their MCP servers. Set up once, they work in every engine, in the modes you turn them on for.</p>

{#each list as c (c.id)}
  {@const oc = states?.opencode[c.id]}
  {@const cc = states?.claude?.[c.id]}
  {@const on = states?.on.includes(c.id)}
  <section class="conn" aria-label={c.name}>
    <div class="top">
      <span class="grow">
        <span class="tname">{c.name}</span>
        <span class="mono faint small addr selectable">{c.url || c.command?.join(' ')}</span>
      </span>
      <button class="mini" aria-label="Change {c.name}" title="Change" onclick={() => edit(c)}><Icon name="pencil" size={12} /></button>
      <button class="mini" class:sure={asked === c.id} aria-label={asked === c.id ? `Remove ${c.name} for good` : `Remove ${c.name}`} title="Remove" onclick={() => remove(c)} onblur={() => (asked = '')}>{#if asked === c.id}Remove?{:else}<Icon name="trash" size={12} />{/if}</button>
    </div>
    <div class="line">
      <span class="lab faint">On in</span>
      {#each WORK_MODES as m (m.id)}<button class="chip" class:on={c.modes.includes(m.id)} aria-pressed={c.modes.includes(m.id)} onclick={() => flip(c, m.id)}>{m.label}</button>{/each}
      <span class="grow"></span>
      <span class="small" id="ask-{c.id}">Ask before each use</span>
      <button class="switch" role="switch" aria-checked={c.ask} aria-labelledby="ask-{c.id}" onclick={() => put({ ...$state.snapshot(c), ask: !c.ask })}><span></span></button>
    </div>
    {#if on}
      <div class="line eng">
        <span class="lab faint">opencode</span>
        <span class="st {tone(oc?.status)}" title={oc?.error ?? ''}>{WORDS[oc?.status ?? 'pending'] ?? oc?.status}</span>
        {#if oc?.status?.startsWith('needs') && oc.integration}<button class="mini wide" onclick={() => (target = { id: oc.integration!, name: c.name, methods: oc.methods ?? [] })}>Sign in</button>{/if}
        {#if oc?.status === 'failed' && oc.error}<span class="faint small ellipsis why" title={oc.error}>{oc.error}</span>{/if}
      </div>
      <div class="line eng">
        <span class="lab faint">Claude</span>
        {#if cc}<span class="st {tone(cc.status)}" title={cc.error ?? ''}>{WORDS[cc.status ?? ''] ?? cc.status}</span>{:else}<span class="faint small">ready for the next Claude agent{c.url ? ', once you signed in' : ''}</span>{/if}
        {#if c.url && cc?.status !== 'connected'}<button class="mini wide" title="Claude Code signs in by itself, in a terminal: {claudeSignIn(c)}" onclick={() => copied(claudeSignIn(c))}>Copy its sign-in command</button>{/if}
      </div>
      {#if app.snap && app.snap.antigravity.status !== 'off'}
        <div class="line eng">
          <span class="lab faint">Antigravity</span>
          <span class="faint small">its next agents get it{c.ask ? ', except the ones in Auto, which would not ask' : ''}</span>
        </div>
      {/if}
    {:else if app.ws && states}
      <div class="line eng faint small">Off in this workspace's mode.</div>
    {/if}
  </section>
{:else}
  <p class="faint none">None yet. Pick one below, or add your own.</p>
{/each}

<div class="grid">
  {#each known as k (k.connector.id)}
    <button class="card" onclick={() => put($state.snapshot(k.connector))}>
      <span class="tname"><Icon name="plus" size={13} /> {k.connector.name}</span>
      <span class="faint small">{k.what}</span>
    </button>
  {/each}
  <button class="card own" onclick={() => edit()}>
    <span class="tname"><Icon name="plus" size={13} /> Another</span>
    <span class="faint small">Any MCP server, by its address or the command that runs it.</span>
  </button>
</div>

<h2>On {app.remote ?? 'this machine'}</h2>
<p class="faint small sub">The commands nebula uses, and whether they are ready. Nothing is installed or signed in for you.</p>
<div class="table">
  <div class="th mono tools"><span class="grow">Command</span><span class="w-desc">Description</span><span class="w-cat">Category</span><span class="w-act"><button class="mini" onclick={check} disabled={checking} aria-label="Check again"><Icon name="refresh" size={12} /></button></span></div>
  {#each TOOLS as c (c.id)}
    {@const st = tools.of[c.id]}
    <div class="tr tools">
      <span class="grow tname"><Icon name={c.icon} size={14} /> {c.name}</span>
      <span class="w-desc faint small" title={st?.detail}>{c.what}</span>
      <span class="w-cat"><span class="cat mono">{c.cat}</span></span>
      <span class="w-act">
        {#if !st}<span class="faint small">Checking…</span>
        {:else if st.ok}<span class="state ok"><Icon name="check" size={12} /> Ready</span>
        {:else if st.late}<span class="faint small" title={st.detail}>No answer</span>
        {:else if !st.installed}<button class="mini wide" onclick={() => openOutside(TOOL_PAGE[c.id])} title="Open the page it is installed from">Install</button>
        {:else}<button class="mini wide" onclick={() => copied(c.how)} title="Copy the command that signs you in">Sign in</button>{/if}
      </span>
    </div>
  {/each}
</div>

<ConnectDialog bind:target onconnected={look} />
<Dialog bind:open={editing} title={draft.was ? `Change ${draft.name}` : 'New connector'} width={480}>
  <form id="conn" class="form" onsubmit={(e) => (e.preventDefault(), saveDraft())}>
    <label for="k-name">Name</label>
    <input id="k-name" bind:value={draft.name} autocomplete="off" />
    <div class="seg" role="radiogroup" aria-label="How it is reached">
      <button type="button" role="radio" aria-checked={draft.kind === 'url'} class:on={draft.kind === 'url'} onclick={() => (draft.kind = 'url')}>By address</button>
      <button type="button" role="radio" aria-checked={draft.kind === 'command'} class:on={draft.kind === 'command'} onclick={() => (draft.kind = 'command')}>By command</button>
    </div>
    {#if draft.kind === 'url'}
      <label for="k-url">Address</label>
      <input id="k-url" class="mono" bind:value={draft.url} placeholder="https://mcp.example.com/mcp" autocomplete="off" spellcheck="false" />
    {:else}
      <label for="k-cmd">Command</label>
      <input id="k-cmd" class="mono" bind:value={draft.command} placeholder="npx -y some-mcp-server" autocomplete="off" spellcheck="false" />
      <label for="k-env">Variables it gets <span class="faint">by name; their values are in Settings, Variables</span></label>
      <input id="k-env" class="mono" bind:value={draft.env} placeholder="SOME_API_KEY" autocomplete="off" spellcheck="false" />
      <p class="faint small">It runs on {app.remote ?? 'this machine'} as you. Only add one you trust.</p>
    {/if}
  </form>
  {#snippet footer()}<Button variant="primary" onclick={saveDraft} disabled={!draft.name.trim() || !(draft.kind === 'url' ? draft.url : draft.command).trim()}>Save</Button>{/snippet}
</Dialog>

<style>
  .conn {
    margin-bottom: 10px;
    padding: 12px 14px;
    border: 1px solid var(--line);
    border-radius: var(--radius);
    background: var(--bg-2);
  }
  .top,
  .line {
    display: flex;
    align-items: center;
    gap: 8px;
  }
  .line {
    margin-top: 10px;
    min-height: 24px;
  }
  .eng {
    margin-top: 4px;
  }
  .lab {
    width: 66px;
    flex: none;
    font-size: var(--text-sm);
  }
  .addr {
    display: block;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .chip {
    height: 24px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
    font-size: var(--text-sm);
    transition: background var(--dur-1) var(--ease), color var(--dur-1) var(--ease);
  }
  .chip:hover {
    color: var(--text);
  }
  .chip.on {
    border-color: transparent;
    background: var(--bg-4);
    color: var(--text);
  }
  .st {
    display: flex;
    align-items: center;
    gap: 6px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .st::before {
    content: '';
    width: 6px;
    height: 6px;
    border-radius: 50%;
    background: var(--text-3);
  }
  .st.ok::before {
    background: var(--ok);
  }
  .st.warn::before {
    background: var(--warn);
  }
  .st.bad::before {
    background: var(--bad);
  }
  .why {
    flex: 1;
    min-width: 0;
  }
  .sure {
    border-color: var(--bad);
    color: var(--bad);
  }
  .none {
    margin: 0 0 12px;
  }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(260px, 1fr));
    gap: 8px;
  }
  .card {
    display: flex;
    flex-direction: column;
    gap: 4px;
    padding: 11px 13px;
    border: 1px solid var(--line);
    border-radius: var(--radius);
    background: var(--bg-2);
    text-align: left;
    line-height: 1.45;
    transition: border-color var(--dur-1) var(--ease), background var(--dur-1) var(--ease);
  }
  .card:hover {
    border-color: var(--line-3);
    background: var(--raised-2);
  }
  .card.own {
    border-style: dashed;
    background: transparent;
  }
  .sub {
    margin: -4px 0 10px;
  }
  form {
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  form label {
    margin-top: 8px;
    font-weight: 500;
  }
  form input {
    height: 32px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
  }
  form.form .seg {
    align-self: flex-start;
    margin: 12px 0 0;
  }
  /* the name and whether it is ready need the room more than what kind of command it is */
  @media (max-width: 1100px) {
    .tools .w-cat {
      display: none;
    }
  }
</style>
