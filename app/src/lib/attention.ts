// Getting the examiner's attention when they are elsewhere (Grafana, the emulator, a browser): a system notification
// when an agent starts waiting for them, the window's taskbar entry flashing, and the count in the window's title.

import { called } from './format';
import { inTauri } from './api';
import type { Agent } from './types';

let allowed: boolean | null = null;

async function permitted(): Promise<boolean> {
  if (allowed !== null) return allowed;
  try {
    if (inTauri()) {
      const n = await import('@tauri-apps/plugin-notification');
      allowed = (await n.isPermissionGranted()) || (await n.requestPermission()) === 'granted';
    } else if ('Notification' in window) {
      allowed = Notification.permission === 'granted' || (await Notification.requestPermission()) === 'granted';
    } else {
      allowed = false;
    }
  } catch {
    allowed = false;
  }
  return allowed;
}

/** what the agent wants, in a line: "wants to run git push", "asked you something" */
export function want(a: Agent): string {
  const p = a.activity.permission;
  if (p) {
    const what = p.resources?.[0] ?? p.action;
    return ['bash', 'shell', 'exec'].includes(p.action) ? `wants to run ${what}` : `wants to use ${what}`;
  }
  return a.activity.question ? 'asked you something' : 'needs you';
}

/** an agent started waiting: tell the examiner if the window is not in front of them */
export async function notifyWaiting(a: Agent, onOpen: () => void) {
  await notify(`${called(a)} ${want(a)}`, a.summary ? a.summary.slice(0, 160) : (a.goal ?? ''), a.session, onOpen);
}

export async function notify(title: string, body: string, tag: string, onOpen: () => void) {
  if (document.hasFocus()) return;
  if (inTauri()) {
    try {
      const { getCurrentWindow, UserAttentionType } = await import('@tauri-apps/api/window');
      await getCurrentWindow().requestUserAttention(UserAttentionType.Informational);
    } catch {
      // the taskbar flash is a bonus
    }
  }
  if (!(await permitted())) return;
  if (inTauri()) {
    const { sendNotification } = await import('@tauri-apps/plugin-notification');
    sendNotification({ title, body });
    // the notification has no click handler on every desktop: coming back to the window opens the agent
    const back = () => (onOpen(), window.removeEventListener('focus', back));
    window.addEventListener('focus', back);
  } else {
    const n = new Notification(title, { body, tag });
    n.onclick = () => (window.focus(), onOpen(), n.close());
  }
}

/** "(2) nebula — lume": how many agents wait, in the title the taskbar and the window switcher show */
export async function setTitle(waiting: number, workspace?: string) {
  const title = `${waiting ? `(${waiting}) ` : ''}nebula${workspace ? ` — ${workspace}` : ''}`;
  if (document.title === title) return;
  document.title = title;
  if (inTauri()) {
    try {
      const { getCurrentWindow } = await import('@tauri-apps/api/window');
      await getCurrentWindow().setTitle(title);
    } catch {
      // the document title is still right
    }
  }
}
