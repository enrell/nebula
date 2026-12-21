<script lang="ts">
  import { fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { inTauri } from '../lib/api';
  import Button from '../components/Button.svelte';
  import Icon from '../components/Icon.svelte';

  let path = $state('');
  let host = $state('');
  const launch = $derived(app.settings?.opencode);
  // the folder picker only knows this machine: on another one, a path
  const picker = $derived(inTauri() && !app.remote);

  async function pick() {
    if (picker) {
      const { open } = await import('@tauri-apps/plugin-dialog');
      const dir = await open({ directory: true, title: 'Open a workspace' });
      if (typeof dir === 'string') await app.openWorkspace(dir);
    } else if (path.trim()) {
      await app.openWorkspace(path.trim());
    }
  }
</script>

<div class="welcome">
  <div class="card" in:fly={{ y: 8, duration: 320, easing: cubicOut }}>
    <svg class="logo" width="44" height="44" viewBox="0 0 24 24" aria-hidden="true">
      <circle cx="12" cy="12" r="9" fill="none" stroke="currentColor" stroke-width="1.2" opacity="0.35" />
      <circle cx="12" cy="12" r="4.2" fill="currentColor" />
      <circle cx="19" cy="6.5" r="1.6" fill="var(--accent)" />
    </svg>
    <h1>Open a workspace{#if app.remote}{' '}<span class="on">on {app.remote}</span>{/if}</h1>
    <p class="muted">
      A folder for one investigation: the app, the scraper, the case. nebula starts opencode there, and every agent you open works in it.
      {#if app.remote}The folder, opencode and the agents are on {app.remote}; this window is their screen.{/if}
    </p>

    <form class="open" onsubmit={(e) => (e.preventDefault(), pick())}>
      {#if !picker}
        <label class="visually-hidden" for="ws-path">Folder{app.remote ? ` on ${app.remote}` : ''}</label>
        <!-- svelte-ignore a11y_autofocus -->
        <input id="ws-path" class="mono" bind:value={path} placeholder={app.remote ? `/home/you/cases/lume on ${app.remote}` : '/home/you/cases/lume'} autocomplete="off" spellcheck="false" autofocus={!!app.remote} />
      {/if}
      <Button variant="primary" type="submit" icon="folder" disabled={app.loading || (!picker && !path.trim())}>{picker ? 'Choose a folder…' : 'Open'}</Button>
    </form>

    {#if app.settings?.recent.length}
      <div class="recent">
        <div class="label">Recent</div>
        <ul>
          {#each app.settings.recent.slice(0, 6) as dir (dir)}
            <li>
              <button onclick={() => app.openWorkspace(dir)} disabled={app.loading}>
                <Icon name="folder" size={15} />
                <span class="ellipsis"><strong>{dir.split(/[\\/]/).filter(Boolean).pop()}</strong> <span class="faint mono">{dir}</span></span>
                <Icon name="arrow" size={14} />
              </button>
            </li>
          {/each}
        </ul>
      </div>
    {/if}

    {#if inTauri() && !app.remote}
      <form class="remote" onsubmit={(e) => (e.preventDefault(), app.connectRemote(host))}>
        <div class="label">On another machine, over SSH</div>
        <div class="open">
          <label class="visually-hidden" for="ssh-host">SSH host</label>
          <input id="ssh-host" class="mono" bind:value={host} list="ssh-hosts" placeholder="a host from your SSH config, or user@host" autocomplete="off" spellcheck="false" />
          <datalist id="ssh-hosts">{#each app.remoteHosts as h (h)}<option value={h}></option>{/each}</datalist>
          <Button type="submit" icon="link" disabled={!host.trim() || !!app.connecting}>{app.connecting ? `Connecting to ${app.connecting}…` : 'Connect'}</Button>
        </div>
        {#if app.remoteHosts.length}
          <div class="hosts">
            {#each app.remoteHosts as h (h)}<button type="button" class="host mono" disabled={!!app.connecting} onclick={() => app.connectRemote(h)}>{h}</button>{/each}
          </div>
        {/if}
        <p class="faint hint">nebula-core runs there with opencode and the agents; nothing but the screen stays here. Uses your SSH keys, no password.</p>
      </form>
    {/if}

    <footer class="faint">
      {#if app.remote}<span class="mono">{app.remote}</span> · <button class="link" onclick={() => app.disconnectRemote()}>Disconnect</button> · {/if}
      {#if launch?.mode === 'attach'}Connects to the opencode server at <span class="mono">{launch.url}</span>{:else}Starts <span class="mono">{(launch?.command ?? ['opencode']).join(' ')}</span> in the folder{/if}
      · <button class="link" onclick={() => (app.settingsOpen = true)}>Change</button>
    </footer>
  </div>
</div>

<style>
  .welcome {
    height: 100%;
    display: grid;
    place-items: center;
    padding: var(--space-6);
    background:
      radial-gradient(900px 500px at 50% -10%, color-mix(in srgb, var(--accent) 7%, transparent), transparent 70%),
      var(--bg-1);
  }
  .card {
    width: min(520px, 100%);
    display: flex;
    flex-direction: column;
    gap: var(--space-4);
  }
  .logo {
    color: var(--text);
  }
  h1 {
    margin: 0;
    font-size: var(--text-2xl);
    font-weight: 600;
    letter-spacing: -0.02em;
  }
  p {
    margin: -6px 0 0;
    max-width: 46ch;
  }
  .open {
    display: flex;
    gap: var(--space-2);
  }
  input {
    flex: 1;
    min-width: 0;
    height: 30px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-2);
  }
  input:focus {
    outline: none;
    border-color: var(--accent);
  }
  /* the hosts list opens as you type; no arrow of its own beside the field */
  input::-webkit-calendar-picker-indicator {
    display: none !important;
  }
  .recent ul {
    list-style: none;
    margin: 6px 0 0;
    padding: 0;
    border: 1px solid var(--line);
    border-radius: var(--radius-lg);
    overflow: hidden;
  }
  .recent li + li {
    border-top: 1px solid var(--line);
  }
  .recent button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 9px 12px;
    border: 0;
    background: transparent;
    text-align: left;
    color: var(--text-2);
  }
  .recent button:hover {
    background: var(--bg-2);
    color: var(--text);
  }
  .recent strong {
    color: var(--text);
    font-weight: 500;
    margin-right: 6px;
  }
  .recent span {
    flex: 1;
  }
  footer {
    font-size: var(--text-sm);
  }
  .on {
    color: var(--text-2);
    font-weight: 500;
  }
  .remote {
    display: flex;
    flex-direction: column;
    gap: 8px;
    padding-top: var(--space-4);
    border-top: 1px solid var(--line);
  }
  .hosts {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
  }
  .host {
    height: 24px;
    padding: 0 9px;
    border: 0;
    border-radius: 12px;
    background: var(--raised);
    color: var(--text-2);
    font-size: 12px;
    transition: background var(--dur-1) var(--ease), color var(--dur-1) var(--ease);
  }
  .host:hover {
    background: var(--raised-2);
    color: var(--text);
  }
  .hint {
    margin: 0;
    font-size: var(--text-xs);
  }
  .link {
    border: 0;
    background: none;
    padding: 0;
    color: var(--accent);
    cursor: pointer;
  }
</style>
