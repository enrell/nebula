// The terminals of the window: one shell a workspace. Its screen is kept here and not in the panel, so the shell and
// what it printed go on while another tool, screen or workspace is in view. It ends with its tab or its workspace.
import { Terminal } from '@xterm/xterm';
import { FitAddon } from '@xterm/addon-fit';
import '@xterm/xterm/css/xterm.css';
import { app } from './app.svelte';
import { api } from './api';

const css = (name: string) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();
const bytes = (b64: string) => Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));

export class Shell {
  term: Terminal;
  private fit = new FitAddon();
  private id: string | null = null;
  private gone = false;
  ended = false;
  /** told when the shell ends or starts again */
  changed: () => void = () => {};
  // What is typed goes one write at a time, and what comes meanwhile goes together in the next: calls sent at once may
  // arrive in another order, and "echo" would become "ceho"
  private typed = '';
  private writing = false;

  constructor() {
    this.term = new Terminal({ lineHeight: 1.25, cursorBlink: true, allowProposedApi: false, scrollback: 5000 });
    this.term.loadAddon(this.fit);
    this.term.onData((d) => void this.write(d));
    this.term.onResize(({ cols, rows }) => this.id && !this.ended && app.run('term.resize', { id: this.id, cols, rows }));
  }

  /** its screen in this element, as wide as it is */
  show(host: HTMLElement) {
    this.look();
    if (this.term.element) host.append(this.term.element);
    else this.term.open(host);
    this.size();
    if (!this.id && !this.ended) void this.start();
    this.term.focus();
  }
  size() {
    if (this.term.element?.isConnected) this.fit.fit();
  }
  /** its colors, size and font, as the settings have them */
  look() {
    this.term.options.fontSize = app.look.terminalSize;
    this.term.options.fontFamily = css('--font-mono') || 'monospace';
    this.term.options.theme = { background: css('--bg-1'), foreground: css('--text'), cursor: css('--text'), selectionBackground: '#3a4a7a88' };
  }

  async start() {
    this.ended = false;
    this.changed();
    this.term.reset();
    const r = await app.run<{ id: string }>('term.open', { cols: this.term.cols, rows: this.term.rows });
    if (!r) return;
    if (this.gone) return void api().call('term.close', { id: r.id }).catch(() => {});
    this.id = r.id;
    app.termListeners.set(r.id, (data, exit) => {
      if (data) this.term.write(bytes(data));
      if (!exit) return;
      this.ended = true;
      this.id = null;
      this.term.write('\r\n\x1b[2m[the shell ended]\x1b[0m\r\n');
      app.termListeners.delete(r.id);
      this.changed();
    });
  }
  private async write(data: string) {
    if (!this.id || this.ended) return;
    this.typed += data;
    if (this.writing) return;
    this.writing = true;
    while (this.typed && this.id && !this.ended) {
      const chunk = this.typed;
      this.typed = '';
      await app.run('term.write', { id: this.id, data: chunk });
    }
    this.typed = '';
    this.writing = false;
  }

  end() {
    this.gone = true;
    if (this.id) {
      app.termListeners.delete(this.id);
      // the machine it ran on may be gone already
      api().call('term.close', { id: this.id }).catch(() => {});
    }
    this.term.dispose();
  }
}

const open = new Map<string, Shell>();
/** the same folder on two machines is two places */
export const place = (dir: string) => `${app.remote ?? ''}:${dir}`;

export function shellOf(dir: string): Shell {
  let s = open.get(place(dir));
  if (!s) open.set(place(dir), (s = new Shell()));
  return s;
}
export function endShell(at: string) {
  open.get(at)?.end();
  open.delete(at);
}
/** the shells of workspaces that are no longer open end */
export function keepShells(places: string[]) {
  for (const at of [...open.keys()]) if (!places.includes(at)) endShell(at);
}
