import { untrack } from 'svelte';

/**
 * Runs `fn` when what `of` answers is another value. The core sends the whole workspace at every step of its agents,
 * so an effect that reads it directly runs again with nothing changed: what it shows is asked for again, and blinks.
 */
export function watch(of: () => unknown[], fn: () => void | (() => void)): void {
  const now = $derived(JSON.stringify(of()));
  $effect(() => {
    void now;
    return untrack(fn);
  });
}
