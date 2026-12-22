<script lang="ts">
  // Who does a role: a model of any engine and its effort ('' = what is chosen for everything else)
  import { app } from '../../lib/app.svelte';
  import { fromText, modelGroups } from '../../lib/engine';
  import type { Role } from '../../lib/types';
  // `reads`: a role that must not write files, which Antigravity's agents cannot be kept from
  let { value, label, fallback = 'The default model', reads = false, onchange }: { value?: Role; label: string; fallback?: string; reads?: boolean; onchange: (r: Role) => void } = $props();
  const all = $derived(app.ws?.models ?? []);
  const ref = (m: { providerID: string; id: string }) => `${m.providerID}/${m.id}`;
  const model = $derived(value?.model ?? '');
  const variants = $derived(all.find((m) => ref(m) === model)?.variants ?? []);
</script>

<span class="role">
  <select aria-label="Model to {label}" value={model} onchange={(e) => onchange({ model: e.currentTarget.value, variant: '' })}>
    <option value="">{fallback}</option>
    {#if model && !all.some((m) => ref(m) === model)}<option value={model}>{model}</option>{/if}
    {#each modelGroups(all, reads) as g (g.id)}
      <optgroup label={g.name}>{#each g.models as m (ref(m))}<option value={ref(m)}>{m.name}{fromText(m)}</option>{/each}</optgroup>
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
    height: 28px;
    font-size: var(--text-sm);
  }
  .effort {
    flex: 0 0 88px;
  }
</style>
