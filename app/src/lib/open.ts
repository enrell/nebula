// Opening a link outside nebula: the system's browser in the desktop app, a new tab in a browser
import { inTauri } from './api';

export async function openOutside(url: string) {
  if (inTauri()) {
    const { openUrl } = await import('@tauri-apps/plugin-opener');
    await openUrl(url);
  } else {
    window.open(url, '_blank', 'noopener');
  }
}
