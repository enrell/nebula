<script lang="ts">
  // What the board runs and who works on it: this project's checks (nebula's suggestions until the person saves them),
  // then the roles and limits, which are the same in every project
  import { app } from '../../lib/app.svelte';
  import type { BoardConfig, BoardSettings, Role, Settings } from '../../lib/types';
  import Button from '../../components/Button.svelte';
  import Dialog from '../../components/Dialog.svelte';
  import Icon from '../../components/Icon.svelte';
  import RolePicker from './RolePicker.svelte';
  let { open = $bindable(false), onsaved }: { open?: boolean; onsaved?: () => void } = $props();

  let c = $state<BoardConfig>({ confirmed: false, setup: '', gates: [], copy: [], base: '' });
  let copy = $state('');
  let branch = $state('');
  let error = $state('');
  let loading = $state(true);

  $effect(() => {
    if (!open) return;
    const kept = $state.snapshot(app.ws!.board.config);
    error = '';
    loading = true;
    void app.run<{ repo: { branch: string } | null; found: Pick<BoardConfig, 'setup' | 'gates' | 'copy'> }>('board.info').then((r) => {
      c = kept.confirmed || !r ? kept : { ...kept, ...r.found };
      copy = c.copy.join(', ');
      branch = r?.repo?.branch ?? '';
      loading = false;
    });
  });

  async function save() {
    error = '';
    try {
      await app.call('board.config', { config: { ...$state.snapshot(c), copy: copy.split(',').map((x) => x.trim()).filter(Boolean) } });
      open = false;
      onsaved?.();
    } catch (e) {
      error = (e as Error).message;
    }
  }
  const b = $derived(app.settings!.board);
  const set = (patch: Partial<BoardSettings>) => app.saveSettings({ ...$state.snapshot(app.settings!), board: { ...$state.snapshot(b), ...patch } } as Settings);
  const ROLES = [
    ['plan', 'Plan', 'Reads the code and writes the card with you'],
    ['implement', 'Implement', 'Writes the change, in a branch of its own'],
    ['review', 'Review', 'Reads the change with fresh eyes; another model sees other things'],
  ] as const;
  const role = (id: string, r: Role) => set({ roles: { ...$state.snapshot(b.roles), [id]: r } });
</script>

<Dialog bind:open title="Checks and roles" width={640}>
  <section>
    <h3>Checks <span class="faint">of {app.ws?.name}</span></h3>
    <p class="faint">nebula runs these on every change, in the task's own copy of the project, before anyone reviews it. They run on your machine, as you.</p>
    <div class="gates" class:loading>
      {#each c.gates as g, i (i)}
        <div class="gate">
          <input class="gname" bind:value={g.name} aria-label="Name of check {i + 1}" placeholder="Tests" spellcheck="false" />
          <input class="mono" bind:value={g.command} aria-label="Command of check {i + 1}" placeholder="npm test" spellcheck="false" />
          <button aria-label="Remove {g.name || `check ${i + 1}`}" title="Remove" onclick={() => c.gates.splice(i, 1)}><Icon name="x" size={13} /></button>
        </div>
      {:else}
        {#if !loading}<p class="none">Nothing found to run here. Without checks, only the reviewer stands between a change and you.</p>{/if}
      {/each}
      <Button size="sm" variant="ghost" icon="plus" onclick={() => c.gates.push({ name: '', command: '' })}>Add a check</Button>
    </div>
    <label class="field"><span>Prepare a fresh copy with</span><input class="mono" bind:value={c.setup} placeholder="npm ci" spellcheck="false" /></label>
    <label class="field"><span>Files to copy into it that git leaves out</span><input class="mono" bind:value={copy} placeholder=".env" spellcheck="false" /></label>
    <label class="field"><span>Branch tasks start from</span><input class="mono" bind:value={c.base} placeholder={branch ? `the one checked out (${branch})` : 'the one checked out'} spellcheck="false" /></label>
    {#if error}<p class="error" role="alert">{error}</p>{/if}
  </section>

  <section>
    <h3>Roles <span class="faint">in every project</span></h3>
    {#each ROLES as [id, name, what] (id)}
      <div class="who">
        <div><div class="rname">{name}</div><div class="faint">{what}</div></div>
        <RolePicker label={name.toLowerCase()} value={b.roles[id]} onchange={(r) => role(id, r)} />
      </div>
    {/each}
    <div class="who">
      <div><div class="rname">Tasks at once</div><div class="faint">More of them finish sooner and spend faster</div></div>
      <select aria-label="Tasks at once" value={b.parallel} onchange={(e) => set({ parallel: Number(e.currentTarget.value) })}>{#each [1, 2, 3, 4] as n (n)}<option value={n}>{n}</option>{/each}</select>
    </div>
    <div class="who">
      <div><div class="rname">Rounds</div><div class="faint">Times a task is tried before it stops and waits for you</div></div>
      <select aria-label="Rounds" value={b.rounds} onchange={(e) => set({ rounds: Number(e.currentTarget.value) })}>{#each [1, 2, 3, 4, 5] as n (n)}<option value={n}>{n}</option>{/each}</select>
    </div>
  </section>
  {#snippet footer()}
    <Button variant="ghost" onclick={() => (open = false)}>Cancel</Button>
    <Button variant="primary" onclick={save} disabled={loading}>{c.confirmed ? 'Save checks' : 'Use these checks'}</Button>
  {/snippet}
</Dialog>

<style>
  section + section {
    margin-top: 24px;
    padding-top: 18px;
    border-top: 1px solid var(--line);
  }
  h3 {
    margin: 0 0 4px;
    font-size: var(--text-md);
    font-weight: 600;
  }
  h3 .faint {
    font-weight: 400;
  }
  p {
    margin: 0 0 12px;
    font-size: var(--text-sm);
  }
  .gates {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 6px;
    margin-bottom: 14px;
    transition: opacity var(--dur-2) var(--ease);
  }
  .loading {
    opacity: 0.4;
  }
  .gate {
    display: flex;
    gap: 6px;
    width: 100%;
  }
  .none {
    margin: 0;
    color: var(--text-2);
  }
  input,
  select {
    height: 30px;
    padding: 0 9px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    color: var(--text);
    font-size: var(--text-sm);
  }
  input {
    flex: 1;
    min-width: 0;
  }
  .gname {
    flex: 0 0 110px;
  }
  .gate button {
    display: grid;
    place-items: center;
    width: 30px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .gate button:hover {
    background: var(--hover);
    color: var(--text);
  }
  .field {
    display: grid;
    grid-template-columns: 250px 1fr;
    align-items: center;
    gap: 10px;
    margin-top: 6px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .error {
    margin: 10px 0 0;
    color: var(--bad);
  }
  .who {
    display: grid;
    grid-template-columns: 1fr 290px;
    align-items: center;
    gap: 14px;
    padding: 8px 0;
    font-size: var(--text-sm);
  }
  .who > select {
    justify-self: end;
    width: 70px;
  }
  .rname {
    color: var(--text);
  }
</style>
