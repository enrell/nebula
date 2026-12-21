<script lang="ts">
  import { app } from '../lib/app.svelte';
  import type { Settings } from '../lib/types';
  import Dialog from './Dialog.svelte';
  import Button from './Button.svelte';

  let draft = $state<Settings | null>(null);
  let command = $state('');
  let url = $state('');
  let password = $state('');

  $effect(() => {
    if (app.settingsOpen && app.settings) {
      draft = structuredClone($state.snapshot(app.settings));
      command = (draft.opencode.command ?? ['opencode']).join(' ');
      url = draft.opencode.url ?? '';
      password = draft.opencode.password ?? '';
    }
  });

  async function save() {
    if (!draft) return;
    draft.opencode =
      draft.opencode.mode === 'attach'
        ? { mode: 'attach', url: url.trim(), password }
        : { mode: 'spawn', command: command.trim().split(/\s+/).filter(Boolean), env: draft.opencode.env ?? [] };
    await app.saveSettings(draft);
    app.settingsOpen = false;
    if (app.ws) app.toast('info', 'opencode settings apply the next time a workspace opens');
  }
</script>

<Dialog bind:open={app.settingsOpen} title="Settings" width={560}>
  {#if draft}
    <form class="form" onsubmit={(e) => (e.preventDefault(), save())}>
      <section>
        <h3>opencode</h3>
        <div class="seg" role="radiogroup" aria-label="How nebula reaches opencode">
          <label class:on={draft.opencode.mode !== 'attach'}><input type="radio" bind:group={draft.opencode.mode} value="spawn" /> Start it for each workspace</label>
          <label class:on={draft.opencode.mode === 'attach'}><input type="radio" bind:group={draft.opencode.mode} value="attach" /> Connect to a running server</label>
        </div>
        {#if draft.opencode.mode === 'attach'}
          <div class="field">
            <label for="s-url">Server URL</label>
            <input id="s-url" class="mono" bind:value={url} placeholder="http://127.0.0.1:4096" />
          </div>
          <div class="field">
            <label for="s-pw">Password <span class="faint">OPENCODE_SERVER_PASSWORD, if it has one</span></label>
            <input id="s-pw" type="password" bind:value={password} autocomplete="off" />
          </div>
        {:else}
          <div class="field">
            <label for="s-cmd">Command</label>
            <input id="s-cmd" class="mono" bind:value={command} placeholder="opencode" />
            <span class="help faint">nebula adds <span class="mono">serve</span> and its own password. On Windows, an opencode in WSL: <span class="mono">wsl.exe -e opencode</span></span>
          </div>
        {/if}
      </section>
      <section>
        <h3>Agents</h3>
        <label class="check"><input type="checkbox" bind:checked={draft.summaries} /> Keep each agent's summary current <span class="faint">(a short request to its model after it works)</span></label>
        <div class="field">
          <label for="s-model">Default model for new agents</label>
          <select id="s-model" bind:value={draft.defaultModel}>
            <option value="">opencode's default</option>
            {#each app.ws?.models ?? [] as m (m.providerID + '/' + m.id)}<option value="{m.providerID}/{m.id}">{m.name}{m.free ? ' · free' : ''}</option>{/each}
          </select>
        </div>
      </section>
      <section>
        <h3>Appearance</h3>
        <div class="seg" role="radiogroup" aria-label="Theme">
          {#each ['dark', 'light', 'system'] as t (t)}
            <label class:on={draft.theme === t}><input type="radio" bind:group={draft.theme} value={t} /> {t[0].toUpperCase() + t.slice(1)}</label>
          {/each}
        </div>
      </section>
      <div class="actions">
        <span class="faint">nebula {app.snap?.version}</span>
        <Button variant="ghost" onclick={() => (app.settingsOpen = false)}>Cancel</Button>
        <Button variant="primary" type="submit">Save</Button>
      </div>
    </form>
  {/if}
</Dialog>

<style>
  .form {
    display: flex;
    flex-direction: column;
    gap: 18px;
  }
  section {
    display: flex;
    flex-direction: column;
    gap: 10px;
  }
  h3 {
    margin: 0;
    font-size: var(--text-sm);
    font-weight: 600;
    color: var(--text-2);
  }
  .seg {
    display: flex;
    padding: 3px;
    gap: 3px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    border: 1px solid var(--line);
  }
  .seg label {
    flex: 1;
    text-align: center;
    padding: 5px 8px;
    border-radius: var(--radius);
    color: var(--text-2);
    cursor: pointer;
    font-size: var(--text-sm);
    transition: background var(--dur-1) var(--ease);
  }
  .seg label.on {
    background: var(--bg-4);
    color: var(--text);
  }
  .seg input {
    position: absolute;
    opacity: 0;
    pointer-events: none;
  }
  .seg label:focus-within {
    box-shadow: var(--focus);
  }
  .field {
    display: flex;
    flex-direction: column;
    gap: 5px;
  }
  .field label {
    font-size: var(--text-sm);
    color: var(--text-2);
  }
  input:not([type='checkbox']):not([type='radio']),
  select {
    padding: 7px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-2);
    outline: none;
  }
  input:focus,
  select:focus {
    border-color: var(--accent);
  }
  .help {
    font-size: var(--text-xs);
    line-height: 1.5;
  }
  .check {
    display: flex;
    align-items: center;
    gap: 8px;
  }
  .check input {
    accent-color: var(--accent);
  }
  .actions {
    display: flex;
    align-items: center;
    gap: 8px;
  }
  .actions .faint {
    flex: 1;
    font-size: var(--text-sm);
  }
</style>
