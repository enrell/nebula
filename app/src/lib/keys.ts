// The one-key shortcuts of a screen (Y, N, digits, arrows, Escape) belong to it only while it is in front: not under
// Settings or a dialog, and not while something is typed or chosen in a control
import { app } from './app.svelte';

export function elsewhere(e: KeyboardEvent): boolean {
  if (e.defaultPrevented || e.ctrlKey || e.metaKey || e.altKey) return true;
  // one that is closing is inert already
  const modal = [...document.querySelectorAll('[aria-modal="true"]')].some((d) => !d.closest('[inert]'));
  if (app.settingsPage || app.palette || modal) return true;
  return !!(e.target as HTMLElement | null)?.closest?.('input, textarea, select, [contenteditable="true"]');
}
