<script lang="ts">
  import { focusHere } from '../../lib/focus';
  import { fly } from '../../lib/motion';
  import { app } from '../../lib/app.svelte';
  import type { Agent, Model } from '../../lib/types';
  import { engineName, modelGroups } from '../../lib/engine';
  import { tokens } from '../../lib/format';
  import Icon from '../../components/Icon.svelte';

  // with an agent: the model it uses; without one: the model new agents start with (nebula's default)
  let { agent, bare = false }: { agent?: Agent; bare?: boolean } = $props();
  let open = $state(false);
  let q = $state('');
  const claude = $derived(app.snap?.claude ?? null);
  // an agent stays on the engine its conversation is in, so it chooses among that engine's models
  const groups = $derived.by(() => {
    const all = (app.ws?.models ?? []).filter((m) => !q || `${m.name} ${m.providerID}/${m.id}`.toLowerCase().includes(q.toLowerCase()));
    const found = modelGroups(all);
    // the starred ones first, on their own
    const fav = new Set(app.settings?.favorites ?? []);
    const starred = all.filter((m) => fav.has(`${m.providerID}/${m.id}`) && (!agent || (m.providerID === 'claude') === (agent.engine === 'claude')));
    const first = starred.length ? [{ id: 'starred' as const, name: 'Starred', models: starred }] : [];
    if (agent) return [...first, found.find((g) => g.id === agent.engine) ?? { id: agent.engine, name: engineName(agent.engine), models: [] }];
    // Claude Code without models says why
    return [...first, ...(!q && claudeNote && !found.some((g) => g.id === 'claude') ? [{ id: 'claude' as const, name: 'Claude', models: [] }] : []), ...found];
  });
  const claudeNote = $derived(
    claude?.status === 'starting' ? 'Asking Claude Code for its models…'
    : claude?.status === 'signed-out' ? 'Signed out: run “claude auth login” in a terminal'
    : claude?.status === 'failed' ? `Not available: ${claude.error ?? 'it did not start'}`
    : '',
  );
  const chosen = $derived.by(() => {
    const [providerID, ...rest] = (app.settings?.modes?.[app.mode]?.model || app.settings?.defaultModel || '').split('/');
    return providerID && rest.length ? { providerID, id: rest.join('/') } : null;
  });
  const current = $derived((agent ? agent.model : chosen) ?? app.ws?.defaultModel ?? null);
  const label = $derived.by(() => {
    if (!current) return 'Default model';
    const m = app.ws?.models.find((x) => x.id === current.id && x.providerID === current.providerID);
    return m?.name ?? current.id;
  });

  async function pick(m: Model) {
    open = false;
    q = '';
    if (agent) await app.run('agent.model', { session: agent.session, model: { id: m.id, providerID: m.providerID } });
    else if (app.settings) await app.saveSettings({ ...$state.snapshot(app.settings), modes: { ...$state.snapshot(app.settings).modes, [app.mode]: { model: `${m.providerID}/${m.id}`, variant: '' } } });
  }
</script>

<div class="picker" class:bare>
  <button class="trigger" onclick={() => (open = !open)} aria-expanded={open} title={agent ? 'The model this agent uses' : `The model a new ${app.info.agent} starts with in ${app.info.label}`} disabled={!app.ws}>
    {#if !bare}<Icon name="sparkle" size={13} />{/if}
    <span class="ellipsis">{label}</span>
    <Icon name="chevron-down" size={12} />
  </button>
  {#if open}
    <div class="pop" transition:fly={{ y: -4, duration: 140 }}>
      <input placeholder="Search models" bind:value={q} use:focusHere aria-label="Search models" onkeydown={(e) => e.key === 'Escape' && (open = false)} />
      <ul class="scroll">
        {#each groups as g (g.id)}
          {#if !agent || groups.length > 1}<li class="group faint">{g.name}{#if g.id === 'claude' && claude?.plan}<span class="plan">{claude.plan}</span>{/if}</li>{/if}
          {#each g.models as m (m.providerID + '/' + m.id)}
            <li>
              <button class:on={current?.id === m.id && current?.providerID === m.providerID} class:older={m.older} onclick={() => pick(m)} title={m.description ?? ''}>
                <span class="ellipsis">{m.name}</span>
                {#if m.free}<span class="free">free</span>{/if}
                <span class="prov faint mono">{m.context ? tokens(m.context) : ''}{m.providerID === 'claude' ? '' : `${m.context ? ' · ' : ''}${m.providerID}`}</span>
              </button>
            </li>
          {:else}
            {#if g.id === 'claude' && claudeNote}<li class="faint none">{claudeNote}</li>{:else}<li class="faint none">No model matches</li>{/if}
          {/each}
        {:else}
          <li class="faint none">No model matches</li>
        {/each}
      </ul>
    </div>
  {/if}
</div>

<!-- the path as it was when the click began: what the click replaced still counts as inside -->
<svelte:window onclick={(e) => open && !e.composedPath().some((n) => n instanceof HTMLElement && n.classList.contains('picker')) && (open = false)} />

<style>
  .picker {
    position: relative;
    min-width: 0;
  }
  .trigger {
    display: flex;
    align-items: center;
    gap: 6px;
    max-width: min(220px, 100%);
    height: 28px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .trigger:hover {
    color: var(--text);
    background: var(--bg-2);
  }
  .bare .trigger {
    height: 24px;
    padding: 0 6px;
    border: 0;
    color: var(--text);
    font-weight: 500;
    font-size: var(--text-sm);
  }
  .bare .trigger:hover {
    background: var(--hover);
  }
  .bare .pop {
    top: auto;
    bottom: 30px;
  }
  .pop {
    position: absolute;
    right: 0;
    top: 32px;
    z-index: 25;
    width: 320px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: var(--shadow-pop);
    overflow: hidden;
  }
  input {
    width: 100%;
    height: 34px;
    padding: 0 11px;
    border: 0;
    border-bottom: 1px solid var(--line-2);
    background: transparent;
    outline: none;
  }
  input:focus-visible {
    box-shadow: none;
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 4px;
    max-height: 320px;
  }
  li button {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 6px 9px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
  }
  li button:hover {
    background: var(--bg-4);
  }
  li button.on {
    background: var(--accent-bg);
  }
  .group {
    display: flex;
    justify-content: space-between;
    padding: 8px 9px 4px;
    font-size: var(--text-xs);
  }
  .plan {
    text-transform: capitalize;
  }
  li button.older {
    color: var(--text-2);
  }
  .prov {
    white-space: nowrap;
  }
  .on .prov {
    color: var(--text-2);
  }
  .free {
    font-size: 10px;
    font-weight: 600;
    padding: 0 5px;
    border-radius: var(--radius);
    color: var(--ok);
    background: var(--ok-bg);
  }
  .prov {
    margin-left: auto;
    font-size: 10.5px;
  }
  .none {
    padding: 10px;
    font-size: var(--text-sm);
  }
  @container composer (max-width: 600px) {
    .picker {
      position: static;
    }
    .pop {
      right: 8px;
      max-width: calc(100% - 16px);
    }
    .bare .pop {
      bottom: 40px;
    }
  }
</style>
