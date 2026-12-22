<script lang="ts">
  import { untrack } from 'svelte';
  import { app } from '../lib/app.svelte';
  import { engineOf, fromText, modelGroups, programName } from '../lib/engine';
  import Dialog from './Dialog.svelte';
  import Button from './Button.svelte';

  let name = $state('');
  let goal = $state('');
  let prompt = $state('');
  let model = $state('');
  let skills = $state<string[]>([]);
  let busy = $state(false);

  let skillQuery = $state('');
  const shownSkills = $derived((app.ws?.skills ?? []).filter((x) => !skillQuery.trim() || `${x.name} ${x.description ?? ''}`.toLowerCase().includes(skillQuery.trim().toLowerCase())));
  const groups = $derived(modelGroups(app.ws?.models ?? []));

  // filled when it opens, and only then: a new snapshot while it is open must not undo what is typed
  $effect(() => {
    if (app.newAgent)
      untrack(() => {
        const p = app.newAgentPreset;
        name = p?.name ?? '';
        goal = p?.goal ?? '';
        prompt = '';
        skills = p?.skills ?? [];
        skillQuery = '';
        model = app.settings?.modes?.[app.mode]?.model || app.settings?.defaultModel || '';
        app.newAgentPreset = null;
      });
  });

  async function create() {
    if (busy) return;
    busy = true;
    const [providerID, ...rest] = model.split('/');
    const r = await app.run<{ session: string }>('agent.create', {
      name: name.trim(),
      goal: goal.trim(),
      prompt: prompt.trim(),
      skills,
      model: model ? { providerID, id: rest.join('/') } : null,
    });
    busy = false;
    if (r) {
      app.newAgent = false;
      if (!prompt.trim()) app.focusComposer = r.session;
      app.select(r.session);
    }
  }

  function key(e: KeyboardEvent) {
    if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') {
      e.preventDefault();
      void create();
    }
  }
  const program = $derived(programName(engineOf(model.split('/')[0])));
</script>

<Dialog bind:open={app.newAgent} title="New agent with options" width={560}>
  <!-- svelte-ignore a11y_no_noninteractive_element_interactions -->
  <form class="form" onsubmit={(e) => (e.preventDefault(), create())} onkeydown={key}>
    <div class="field">
      <label for="na-name">Name <span class="faint">optional: its model names it from its task</span></label>
      <!-- svelte-ignore a11y_autofocus -->
      <input id="na-name" bind:value={name} placeholder="Native library" autofocus autocomplete="off" />
    </div>
    <div class="field">
      <label for="na-goal">Goal <span class="faint">optional: its first task, if you leave it empty</span></label>
      <textarea id="na-goal" bind:value={goal} rows="2" placeholder="Why the scraper's token refresh returns 401 after ten minutes"></textarea>
    </div>
    <div class="row">
      <div class="field grow">
        <label for="na-model">Model</label>
        <select id="na-model" bind:value={model}>
          <option value="">opencode's default{app.ws?.defaultModel?.name ? ` (${app.ws.defaultModel.name})` : ''}</option>
          {#each groups as g (g.name)}
            <optgroup label={g.name}>
              {#each g.models as m (m.providerID + '/' + m.id)}<option value="{m.providerID}/{m.id}">{m.name}{m.free ? ' · free' : ''}{fromText(m)}</option>{/each}
            </optgroup>
          {/each}
        </select>
      </div>
    </div>
    {#if app.ws?.skills.length}
      <fieldset class="field">
        <legend>Skills to load now <span class="faint">optional: every skill stays at hand for it{skills.length ? ` · ${skills.length} chosen` : ''}</span></legend>
        <input class="skill-filter" bind:value={skillQuery} placeholder="Filter {app.ws.skills.length} skills" aria-label="Filter skills" autocomplete="off" spellcheck="false" />
        <div class="skills scroll">
          {#each shownSkills as s (s.id)}
            <label class="skill" class:on={skills.includes(s.id)} title={s.description ?? ''}>
              <input type="checkbox" bind:group={skills} value={s.id} class="visually-hidden" />
              {#if skills.includes(s.id)}<svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" aria-hidden="true"><path d="M5 12.5l4.5 4.5L19 7.5" /></svg>{:else}<svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" aria-hidden="true"><path d="M12 6v12M6 12h12" /></svg>{/if}
              {s.name}
            </label>
          {:else}
            <span class="faint none">No skill matches.</span>
          {/each}
        </div>
      </fieldset>
    {/if}
    <div class="field">
      <label for="na-prompt">First message <span class="faint">optional</span></label>
      <textarea id="na-prompt" bind:value={prompt} rows="3" placeholder="Start by capturing the login flow through the proxy"></textarea>
    </div>
  </form>
  {#snippet footer()}
    <span class="where faint ellipsis">{program === 'Claude Code' ? 'A' : 'An'} {program} session in {app.ws?.name}</span>
    <Button variant="ghost" onclick={() => (app.newAgent = false)}>Cancel</Button>
    <Button variant="primary" kbd="Ctrl ⏎" disabled={busy} onclick={create}>{busy ? 'Creating…' : 'Create agent'}</Button>
  {/snippet}
</Dialog>

<style>
  .where {
    flex: 1;
    align-self: center;
    font-size: var(--text-sm);
  }
  .skill-filter {
    width: 100%;
    margin-bottom: 8px;
  }
  .skills.scroll {
    max-height: 132px;
    overflow-y: auto;
  }
  .none {
    font-size: var(--text-sm);
  }
  .form {
    display: flex;
    flex-direction: column;
    gap: 14px;
  }
  .row {
    display: flex;
    gap: 12px;
  }
  .grow {
    flex: 1;
  }
  .field {
    display: flex;
    flex-direction: column;
    gap: 5px;
    border: 0;
    margin: 0;
    padding: 0;
    min-width: 0;
  }
  label,
  legend {
    font-size: var(--text-sm);
    font-weight: 500;
    color: var(--text-2);
    padding: 0;
  }
  input:not([type='checkbox']),
  textarea {
    width: 100%;
    padding: 7px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    outline: none;
    resize: none;
    line-height: 1.45;
  }
  select {
    width: 100%;
    height: 34px;
  }
  input:focus,
  textarea:focus {
    border-color: var(--accent);
  }
  .skills {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
  }
  .skill {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 26px;
    padding: 0 11px;
    border-radius: var(--radius);
    font-weight: 500;
    color: var(--text-2);
    background: var(--raised);
    cursor: pointer;
    transition: background var(--dur-1) var(--ease), color var(--dur-1) var(--ease);
  }
  .skill:hover {
    color: var(--text);
    background: var(--raised-2);
  }
  .skill.on {
    color: var(--accent);
    background: var(--accent-bg);
  }
  .skill:focus-within {
    box-shadow: var(--focus);
  }
</style>
