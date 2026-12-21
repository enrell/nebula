// How the UI reaches the core: Tauri's IPC in the desktop app, a WebSocket in a browser (development and the
// end-to-end tests: `nebula-core serve --ui dist` prints the URL with its token).

import type { CoreEvent } from './types';

type Listener = (ev: CoreEvent) => void;

export interface Transport {
  call<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T>;
  listen(fn: Listener): () => void;
  /** whether the transport is connected (a WebSocket can drop and come back) */
  connected(): boolean;
}

declare global {
  interface Window {
    __TAURI_INTERNALS__?: unknown;
  }
}

export const inTauri = () => typeof window !== 'undefined' && !!window.__TAURI_INTERNALS__;

class TauriTransport implements Transport {
  private listeners = new Set<Listener>();
  private ready: Promise<void>;

  constructor() {
    this.ready = (async () => {
      const { listen } = await import('@tauri-apps/api/event');
      await listen<CoreEvent>('core', (e) => this.listeners.forEach((l) => l(e.payload)));
    })();
  }

  async call<T>(method: string, params: Record<string, unknown> = {}): Promise<T> {
    await this.ready;
    const { invoke } = await import('@tauri-apps/api/core');
    return invoke<T>('call', { method, params });
  }

  listen(fn: Listener) {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  connected() {
    return true;
  }
}

class SocketTransport implements Transport {
  private ws: WebSocket | null = null;
  private seq = 0;
  private pending = new Map<number, { resolve: (v: unknown) => void; reject: (e: Error) => void }>();
  private listeners = new Set<Listener>();
  private open: Promise<void> = Promise.resolve();
  private up = false;

  constructor(private url: string) {
    this.connect();
  }

  private connect() {
    this.open = new Promise((resolve) => {
      const ws = new WebSocket(this.url);
      this.ws = ws;
      ws.onopen = () => {
        const wasDown = !this.up && this.seq > 0;
        this.up = true;
        resolve();
        if (wasDown) this.listeners.forEach((l) => l({ type: 'resync', missed: 0 }));
      };
      ws.onmessage = (m) => {
        const msg = JSON.parse(m.data);
        if (msg.event) {
          this.listeners.forEach((l) => l(msg.event));
          return;
        }
        const p = this.pending.get(msg.id);
        if (!p) return;
        this.pending.delete(msg.id);
        if ('error' in msg) p.reject(new Error(msg.error));
        else p.resolve(msg.result);
      };
      ws.onclose = () => {
        this.up = false;
        for (const p of this.pending.values()) p.reject(new Error('the connection to nebula closed'));
        this.pending.clear();
        setTimeout(() => this.connect(), 800);
      };
    });
  }

  async call<T>(method: string, params: Record<string, unknown> = {}): Promise<T> {
    await this.open;
    const id = ++this.seq;
    return new Promise<T>((resolve, reject) => {
      this.pending.set(id, { resolve: resolve as (v: unknown) => void, reject });
      this.ws!.send(JSON.stringify({ id, method, params }));
    });
  }

  listen(fn: Listener) {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  connected() {
    return this.up;
  }
}

function socketUrl(): string {
  const q = new URLSearchParams(location.search);
  const token = q.get('token') ?? '';
  const core = q.get('core') ?? location.host;
  return `${location.protocol === 'https:' ? 'wss' : 'ws'}://${core}/ui?token=${encodeURIComponent(token)}`;
}

let transport: Transport | null = null;

export function api(): Transport {
  transport ??= inTauri() ? new TauriTransport() : new SocketTransport(socketUrl());
  return transport;
}

/** for unit tests: a transport made of plain functions */
export function setTransport(t: Transport) {
  transport = t;
}
