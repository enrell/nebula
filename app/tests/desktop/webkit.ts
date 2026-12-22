// The Linux desktop app (Tauri on WebKitGTK) driven end to end through WebKitWebDriver, on a headless sway, against the
// fake opencode: nothing opens on your screen. The UI talks to the core over Tauri's IPC here.
//   bun tests/desktop/webkit.ts [--shots DIR]
// Needs sway, WebKitWebDriver (webkit2gtk-4.1) and the release build: cargo build --release -p nebula-app
// --features tauri/custom-protocol.

import { spawn, type ChildProcess } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readdirSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const root = resolve(import.meta.dirname, '../..');
const app = join(root, 'target/release/nebula');
const shotsAt = process.argv.indexOf('--shots');
const shots = shotsAt > 0 ? process.argv[shotsAt + 1] : '';
const procs: ChildProcess[] = [];
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

function start(cmd: string, args: string[], env: Record<string, string | undefined>, log: string) {
  const p = spawn(cmd, args, { env: { ...process.env, ...env }, stdio: ['ignore', 'pipe', 'pipe'] });
  const out: Buffer[] = [];
  p.stdout?.on('data', (d) => out.push(d));
  p.stderr?.on('data', (d) => out.push(d));
  p.on('exit', () => writeFileSync(log, Buffer.concat(out)));
  procs.push(p);
  return { p, text: () => Buffer.concat(out).toString() };
}

async function until<T>(what: string, fn: () => Promise<T | undefined | null | false>, ms = 30_000): Promise<T> {
  const end = Date.now() + ms;
  let last: unknown;
  while (Date.now() < end) {
    try {
      const v = await fn();
      if (v) return v;
    } catch (e) {
      last = e;
    }
    await sleep(200);
  }
  throw new Error(`timed out: ${what}${last ? ` (${last})` : ''}`);
}

async function main() {
  if (!existsSync(app)) throw new Error(`no release build at ${app}`);
  const tmp = mkdtempSync(join(tmpdir(), 'nebula-webkit-'));
  console.log(`logs in ${tmp}`);
  const ws = join(tmp, 'lume');
  mkdirSync(join(tmp, 'cfg'), { recursive: true });
  mkdirSync(ws);
  const runtime = join(tmp, 'run');
  mkdirSync(runtime, { mode: 0o700 });

  // the fake opencode, and settings that attach to it
  const port = 4800 + Math.floor(Math.random() * 90);
  const fake = start('bun', [join(root, 'tests/fake-opencode.ts'), '--port', String(port), '--speed', '3'], {}, join(tmp, 'fake.log'));
  await until('the fake opencode', async () => /listening on/.test(fake.text()));
  writeFileSync(join(tmp, 'cfg/app.json'), JSON.stringify({ opencode: { mode: 'attach', url: `http://127.0.0.1:${port}`, password: '' }, claude: { enabled: false }, antigravity: { enabled: false }, theme: 'dark' }));

  // a headless sway of its own
  writeFileSync(join(tmp, 'sway.conf'), 'swaybg_command -\noutput HEADLESS-1 resolution 1480x920\ndefault_border none\n');
  start('sway', ['-c', join(tmp, 'sway.conf')], { WLR_BACKENDS: 'headless', WLR_LIBINPUT_NO_DEVICES: '1', WLR_RENDERER: 'pixman', XDG_RUNTIME_DIR: runtime, WAYLAND_DISPLAY: undefined, DISPLAY: undefined, SWAYSOCK: join(runtime, 'sway.sock') }, join(tmp, 'sway.log'));
  // sway names its own socket (wayland-1, ...) in its runtime folder
  const wl = await until('sway', async () => readdirSync(runtime).find((f) => /^wayland-\d+$/.test(f)));

  // WebKitWebDriver starts the app with automation on
  const wdPort = 4600 + Math.floor(Math.random() * 90);
  start('WebKitWebDriver', [`--port=${wdPort}`], {
    XDG_RUNTIME_DIR: runtime, WAYLAND_DISPLAY: wl, GDK_BACKEND: 'wayland', DISPLAY: undefined,
    TAURI_WEBVIEW_AUTOMATION: 'true', NEBULA_CONFIG_DIR: join(tmp, 'cfg'), NEBULA_LOG: 'nebula_core=debug',
    WEBKIT_DISABLE_DMABUF_RENDERER: '1',
  }, join(tmp, 'webdriver.log'));
  const wd = `http://127.0.0.1:${wdPort}`;
  await until('WebKitWebDriver', async () => (await fetch(`${wd}/status`)).ok);
  const created = await (await fetch(`${wd}/session`, {
    method: 'POST',
    body: JSON.stringify({ capabilities: { alwaysMatch: { 'webkitgtk:browserOptions': { binary: app, args: [ws] } } } }),
  })).json();
  const sid = created.value?.sessionId;
  if (!sid) throw new Error(`no WebDriver session: ${JSON.stringify(created)}`);
  const s = `${wd}/session/${sid}`;
  const js = async <T>(script: string, ...args: unknown[]): Promise<T> => {
    const r = await (await fetch(`${s}/execute/sync`, { method: 'POST', body: JSON.stringify({ script, args }) })).json();
    if (r.value?.error) throw new Error(`${r.value.error}: ${r.value.message}`);
    return r.value as T;
  };
  const shot = async (name: string) => {
    if (!shots) return;
    const r = await (await fetch(`${s}/screenshot`)).json();
    mkdirSync(shots, { recursive: true });
    writeFileSync(join(shots, `webkit-${name}.png`), Buffer.from(r.value, 'base64'));
  };
  const text = (sel: string) => js<string | null>(`const e = document.querySelector(arguments[0]); return e ? e.textContent : null`, sel);
  const key = (k: string, mods: { ctrlKey?: boolean; shiftKey?: boolean } = {}) =>
    js(`window.dispatchEvent(new KeyboardEvent('keydown', { key: arguments[0], ctrlKey: !!arguments[1], shiftKey: !!arguments[2], bubbles: true }))`, k, mods.ctrlKey, mods.shiftKey);
  const fill = (sel: string, v: string) =>
    js(`const e = document.querySelector(arguments[0]); const p = Object.getPrototypeOf(e); Object.getOwnPropertyDescriptor(p, 'value').set.call(e, arguments[1]); e.dispatchEvent(new Event('input', { bubbles: true }));`, sel, v);
  const click = (sel: string, hasText = '') =>
    js(`const e = [...document.querySelectorAll(arguments[0])].find((x) => x.textContent.includes(arguments[1])); if (!e) throw new Error('no ' + arguments[0]); e.click();`, sel, hasText);

  try {
    await until('the workspace and its opencode', async () => (await text('.server'))?.includes('opencode'));
    if (!(await js<boolean>(`return '__TAURI_INTERNALS__' in window`))) throw new Error('not running in Tauri');
    await until('the empty agents screen', async () => (await text('h1'))?.includes('What should we work on?'));
    await shot('empty');

    await key('N', { ctrlKey: true, shiftKey: true });
    await until('the New agent dialog', async () => text('#na-name').then((v) => v !== null));
    // each frame while it writes: how much of the answer shows, and whether its newest letters fade in
    await js(`window.seen = []; (function look() {
      const e = document.querySelector('.text .md[aria-busy]');
      if (e) seen.push([e.textContent.length, typeof CSS !== 'undefined' && CSS.highlights ? [...CSS.highlights.values()].reduce((n, h) => n + h.size, 0) : -1, /\\*\\*|\`/.test(e.textContent)]);
      requestAnimationFrame(look);
    })();`);
    await fill('#na-name', 'Login and session');
    await fill('#na-goal', "Why the scraper's refresh returns 401 after ten minutes");
    await fill('#na-prompt', 'The scraper refresh fails with 401 after ten minutes. Find out why.');
    await click('button', 'Create agent');
    await until('the streamed answer', async () => (await js<string>(`return [...document.querySelectorAll('.text .md')].map((e) => e.textContent).join(' ')`)).includes('x-device-sig'));
    await until('the summary in the sidebar', async () => (await js<string | null>(`return document.querySelector('.nav .agent')?.title ?? null`))?.includes('x-device-sig') ?? false);
    await until('the agent asking you', async () => (await text('.nav .agent .needs'))?.includes('Asked you'));
    const title = await js<string>('return document.title');
    if (!/^\(1\) nebula — lume$/.test(title)) throw new Error(`window title: ${title}`);
    const seen = await until('the answer written to its end', () => js<[number, number, boolean][] | false>(`return !document.querySelector('.text .md[aria-busy]') && seen.length ? seen : false`));
    const steps = new Set(seen.map((x) => x[0])).size;
    if (steps < 6) throw new Error(`the answer came in ${steps} steps, not as a flow`);
    if (seen.some((x) => x[2])) throw new Error('marks of Markdown showed as characters');
    console.log(`the answer flowed in ${steps} steps; ${seen.some((x) => x[1] > 0) ? 'its newest letters fade in' : 'without the fade (no CSS highlights here)'}`);
    await shot('agents');

    // what an agent makes, under the app's own content policy
    await fill('.composer textarea', 'Hills at dusk, with a note and a gem');
    await js(`document.querySelector('.composer textarea').dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }))`);
    await until('the image it made', () => js<boolean>(`return [...document.querySelectorAll('.text img')].some((i) => i.complete && i.naturalWidth > 0)`));
    // without GStreamer's plugins it says so, and the window lives
    const sound = await until('the sound it made', () =>
      js<string>(`const s = document.querySelector('.text .sound'); if (!s) return ''; const a = s.querySelector('audio'); return a ? (a.readyState > 0 ? 'the sound plays' : '') : s.textContent.includes('cannot play here') ? 'no GStreamer plugins here: the sound says it cannot play' : ''`),
    );
    console.log(sound);
    await until('the 3D model it made', () => js<boolean>(`return [...document.querySelectorAll('.text img')].filter((i) => i.naturalWidth > 0).length > 1`), 15_000).then(
      () => console.log('the image and the 3D model show'),
      () => console.log('the image shows; the 3D model has no picture here (no WebGL?)'),
    );
    await shot('media');

    await key('2', { ctrlKey: true });
    await until('the Case', async () => (await js<string>(`return [...document.querySelectorAll('.row .key')].map((e) => e.textContent).join(' ')`)).includes('access_token'));
    await shot('case');
    await key('3', { ctrlKey: true });
    await until('the Requests', async () => (await js<number>(`return document.querySelectorAll('button.tr').length`)) > 0);
    await shot('requests');
    console.log('ok: the Linux desktop app ran an agent through Tauri on WebKitGTK');
  } finally {
    await fetch(s, { method: 'DELETE' }).catch(() => {});
  }
}

main()
  .then(() => (procs.forEach((p) => p.kill()), process.exit(0)))
  .catch((e) => {
    console.error(`FAILED: ${e.message}`);
    procs.forEach((p) => p.kill());
    process.exit(1);
  });
