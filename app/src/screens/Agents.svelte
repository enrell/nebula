<script lang="ts">
  import { app } from '../lib/app.svelte';
  import Sidebar from './agents/Sidebar.svelte';
  import Session from './agents/Session.svelte';
  import Aside from './agents/Aside.svelte';
  import Button from '../components/Button.svelte';
  import Icon from '../components/Icon.svelte';

  const TEMPLATES = [
    { name: 'Login and session', goal: 'How the app logs in, refreshes its session, and what each request needs', icon: 'key' },
    { name: 'Native library', goal: 'What the native libraries compute: signatures, keys, checks', icon: 'terminal' },
    { name: 'Load and production', goal: 'Success rate and latency, locally through the proxy and in production', icon: 'chart' },
  ];

  let aside = $state(true);
  // a playbook chosen in the palette opens in the panel's preview
  $effect(() => {
    if (app.playbookPreview) aside = true;
  });
  function keys(e: KeyboardEvent) {
    if ((e.ctrlKey || e.metaKey) && e.key === '\\') {
      e.preventDefault();
      aside = !aside;
    }
  }
</script>

<svelte:window onkeydown={keys} />

<div class="agents" class:no-aside={!aside || !app.agent}>
  <Sidebar />
  {#if app.agent}
    {#key app.agent.session}
      <Session agent={app.agent} />
    {/key}
    {#if aside}<Aside agent={app.agent} onclose={() => (aside = false)} />{/if}
  {:else}
    <div class="empty-wrap">
      <div class="empty">
        <h2>Open your first agent</h2>
        <p class="muted">An agent is an opencode session, with every skill at hand. Open one and give it its task: it names itself from it. Open one for each line of the investigation; they work side by side and keep you posted on what they try.</p>
        <div class="templates">
          {#each TEMPLATES as t (t.name)}
            <button class="tpl" onclick={() => app.quickAgent(t)}>
              <Icon name={t.icon} size={15} />
              <span class="tt"><strong>{t.name}</strong><span class="faint">{t.goal}</span></span>
              <Icon name="arrow" size={13} />
            </button>
          {/each}
        </div>
        <div class="start">
          <Button variant="primary" icon="plus" kbd="Ctrl N" onclick={() => app.quickAgent()}>New agent</Button>
          <Button variant="ghost" kbd="Ctrl Shift N" onclick={() => (app.newAgent = true)}>With options…</Button>
        </div>
      </div>
    </div>
  {/if}
</div>

<style>
  .agents {
    display: grid;
    grid-template-columns: var(--sidebar) minmax(0, 1fr) var(--aside);
    height: 100%;
  }
  .agents.no-aside {
    grid-template-columns: var(--sidebar) minmax(0, 1fr);
  }
  .empty-wrap {
    grid-column: 2 / -1;
    display: grid;
    place-items: center;
    padding: var(--space-8);
  }
  .empty {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: var(--space-3);
    width: min(480px, 100%);
  }
  .start {
    display: flex;
    gap: 8px;
  }
  .templates {
    width: 100%;
    display: flex;
    flex-direction: column;
    gap: 2px;
    margin-bottom: var(--space-2);
  }
  .tpl {
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 10px 12px;
    border: 0;
    border-radius: var(--radius-lg);
    background: var(--raised);
    text-align: left;
    color: var(--text-2);
    transition: background var(--dur-1) var(--ease), transform var(--dur-1) var(--ease);
  }
  .tpl:hover {
    background: var(--raised-2);
    color: var(--text);
  }
  .tpl:active {
    transform: scale(0.99);
  }
  .tt {
    flex: 1;
    display: flex;
    flex-direction: column;
    gap: 1px;
    min-width: 0;
  }
  .tt strong {
    color: var(--text);
    font-weight: 500;
  }
  .tt .faint {
    font-size: var(--text-sm);
  }
  .empty h2 {
    margin: 0;
    font-size: var(--text-xl);
    font-weight: 600;
    letter-spacing: -0.01em;
  }
  .empty p {
    margin: 0 0 var(--space-2);
  }
  @media (max-width: 1180px) {
    .agents {
      grid-template-columns: 260px minmax(0, 1fr);
    }
    .agents :global(.aside) {
      display: none;
    }
  }
</style>
