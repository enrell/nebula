// The desktop transport: one Tauri command for every call, and the core's events on the "core" event
import { afterEach, describe, expect, it } from 'vitest';
import { clearMocks, mockIPC } from '@tauri-apps/api/mocks';

afterEach(() => clearMocks());

describe('the Tauri transport', () => {
  it('sends calls through the call command and receives core events', async () => {
    (globalThis as any).window = globalThis;
    (globalThis as any).window.__TAURI_INTERNALS__ ??= {};
    const calls: unknown[] = [];
    mockIPC(
      (cmd, payload) => {
        calls.push({ cmd, payload });
        if (cmd === 'call') return { echoed: (payload as any).method };
      },
      { shouldMockEvents: true },
    );
    const { api, inTauri } = await import('./api');
    expect(inTauri()).toBe(true);
    const t = api();
    expect(await t.call('app.snapshot', { x: 1 })).toEqual({ echoed: 'app.snapshot' });
    expect(calls.some((c: any) => c.cmd === 'call' && c.payload.method === 'app.snapshot' && c.payload.params.x === 1)).toBe(true);
    const got: unknown[] = [];
    t.listen((e) => got.push(e));
    const { emit } = await import('@tauri-apps/api/event');
    await new Promise((r) => setTimeout(r, 10));
    await emit('core', { type: 'toast', level: 'ok', text: 'hi' });
    await new Promise((r) => setTimeout(r, 10));
    expect(got).toEqual([{ type: 'toast', level: 'ok', text: 'hi' }]);
  });
});
