<script lang="ts">
  import { fly } from 'svelte/transition';
  import { cubicOut } from 'svelte/easing';
  import { app } from '../lib/app.svelte';
  import { inTauri } from '../lib/api';
  import Button from '../components/Button.svelte';
  import Icon from '../components/Icon.svelte';

  let path = $state('');
  const launch = $derived(app.settings?.opencode);

  async function pick() {
    if (inTauri()) {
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
    <h1>Open a workspace</h1>
    <p class="muted">A folder for one investigation: the app, the scraper, the case. nebula starts opencode there, and every agent you open works in it.</p>

    <form class="open" onsubmit={(e) => (e.preventDefault(), pick())}>
      {#if !inTauri()}
        <label class="visually-hidden" for="ws-path">Folder</label>
        <input id="ws-path" class="mono" bind:value={path} placeholder="/home/you/cases/lume" autocomplete="off" spellcheck="false" />
      {/if}
      <Button variant="primary" type="submit" icon="folder" disabled={app.loading}>{inTauri() ? 'Choose a folder…' : 'Open'}</Button>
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

    <footer class="faint">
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
  .link {
    border: 0;
    background: none;
    padding: 0;
    color: var(--accent);
    cursor: pointer;
  }
</style>
