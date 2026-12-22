<script lang="ts">
  // Who does a role: a model of either engine and its effort ('' = what is chosen for everything else)
  import { app } from '../../lib/app.svelte';
  import { modelGroups } from '../../lib/engine';
  import type { Role } from '../../lib/types';
  let { value, label, fallback = 'The default model', onchange }: { value?: Role; label: string; fallback?: string; onchange: (r: Role) => void } = $props();
  const all = $derived(app.ws?.models ?? []);
  const ref = (m: { providerID: string; id: string }) => `${m.providerID}/${m.id}`;
  const model = $derived(value?.model ?? '');
  const variants = $derived(all.find((m) => ref(m) === model)?.variants ?? []);
</script>

<span class="role">
  <select aria-label="Model to {label}" value={model} onchange={(e) => onchange({ model: e.currentTarget.value, variant: '' })}>
    <option value="">{fallback}</option>
    {#if model && !all.some((m) => ref(m) === model)}<option value={model}>{model}</option>{/if}
    {#each modelGroups(all) as g (g.id)}
      <optgroup label={g.name}>{#each g.models as m (ref(m))}<option value={ref(m)}>{m.name}{g.id === 'claude' ? '' : ` — ${m.providerID}`}</option>{/each}</optgroup>
    {/each}
  </select>
  {#if variants.length}
    <select class="effort" aria-label="Effort to {label}" value={value?.variant ?? ''} onchange={(e) => onchange({ model, variant: e.currentTarget.value })}>
      <option value="">Its effort</option>
      {#each variants as v (v)}<option value={v}>{v}</option>{/each}
    </select>
  {/if}
</span>

<style>
  .role {
    display: flex;
    gap: 6px;
    min-width: 0;
  }
  select {
    flex: 1;
    min-width: 0;
    height: 28px;
    padding: 0 6px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    color: var(--text);
    font-size: var(--text-sm);
  }
  .effort {
    flex: 0 0 88px;
  }
</style>
