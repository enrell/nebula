<script lang="ts">
  // Going back to before a message, when files go back too: which ones, and the choice to keep them as they are
  import { app } from '../lib/app.svelte';
  import type { BackFile } from '../lib/types';
  import Button from './Button.svelte';
  import Dialog from './Dialog.svelte';

  const r = $derived(app.rewinding);
  const mine = $derived(r?.plan.files.filter((f) => !f.other) ?? []);
  const others = $derived(r?.plan.files.filter((f) => f.other) ?? []);
  const working = $derived(!!r && app.agentBy(r.session)?.activity.state === 'working');
  let open = $state(false);
  let all = $state(false);
  let busy = $state(false);
  $effect(() => {
    open = !!app.rewinding;
    all = false;
  });
  const HOW: Record<BackFile['how'], string> = { restore: 'restored', remove: 'removed', 'bring back': 'brought back' };
  const count = (n: number) => `${n} ${n === 1 ? 'file' : 'files'}`;

  async function go(files: boolean) {
    if (!r || busy) return;
    busy = true;
    const ok = await app.rewind(r.session, r.item, files, all);
    busy = false;
    if (ok) app.rewinding = null;
  }
</script>

{#snippet list(files: BackFile[])}
  <ul class="files scroll">
    {#each files as f (f.path)}
      <li><span class="path mono ellipsis" title={f.path}>{f.path}</span><span class="how faint">{HOW[f.how]}</span></li>
    {/each}
  </ul>
{/snippet}

<Dialog bind:open title="Go back to before this message" width={500} onclose={() => (app.rewinding = null)}>
  {#if r}
    {#if mine.length}
      <p>{count(mine.length)} this conversation changed since:</p>
      {@render list(mine)}
    {/if}
    {#if others.length}
      <label class="also"><input type="checkbox" bind:checked={all} /> <span>Also {count(others.length)} someone else may have changed</span></label>
      {@render list(others)}
    {/if}
    {#if r.plan.aside.length}<p class="faint">Not kept, so left as {r.plan.aside.length === 1 ? 'it is' : 'they are'}: <span class="mono">{r.plan.aside.slice(0, 4).join(', ')}{r.plan.aside.length > 4 ? ` and ${r.plan.aside.length - 4} more` : ''}</span></p>{/if}
    {#if r.plan.late || !r.plan.known}<p class="faint">Some of what this message changed was not kept.</p>{/if}
    {#if working}<p class="faint">The agent stops first.</p>{/if}
  {/if}
  {#snippet footer()}
    {#if r?.plan.files.length}<Button disabled={busy} onclick={() => go(false)}>Conversation only</Button>{/if}
    <Button variant="primary" disabled={busy} onclick={() => go(true)}>Go back</Button>
  {/snippet}
</Dialog>

<style>
  p {
    margin: 0 0 6px;
    color: var(--text-2);
    font-size: var(--text-sm);
    line-height: 1.5;
    overflow-wrap: anywhere;
  }
  .files {
    max-height: 220px;
    margin: 0 0 12px;
    padding: 4px 10px;
    overflow-y: auto;
    list-style: none;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
  }
  li {
    display: flex;
    align-items: center;
    gap: 12px;
    height: 24px;
    font-size: var(--text-sm);
  }
  .path {
    flex: 1;
    min-width: 0;
  }
  .how {
    flex: none;
  }
  .also {
    display: flex;
    align-items: center;
    gap: 8px;
    margin-bottom: 6px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
</style>
