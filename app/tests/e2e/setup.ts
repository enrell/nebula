// Starts the fake opencode and nebula-core (serving the built UI) in a throw-away workspace; the URL with its token
// goes to the tests through NEBULA_E2E_URL. Both stop when the tests end.
import { spawn, type ChildProcess } from 'node:child_process';
import { createWriteStream, mkdirSync, mkdtempSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { delimiter, join, resolve } from 'node:path';

const root = resolve(import.meta.dirname, '../..');

function waitLine(p: ChildProcess, re: RegExp, what: string): Promise<string> {
  return new Promise((ok, fail) => {
    let buf = '';
    const t = setTimeout(() => fail(new Error(`${what} did not start: ${buf}`)), 30_000);
    const on = (d: Buffer) => {
      buf += d.toString();
      const m = buf.match(re);
      if (m) {
        clearTimeout(t);
        ok(m[1] ?? m[0]);
      }
    };
    p.stdout?.on('data', on);
    p.stderr?.on('data', on);
    p.on('exit', (c) => fail(new Error(`${what} exited (${c}): ${buf}`)));
  });
}

export default async function setup() {
  const tmp = mkdtempSync(join(tmpdir(), 'nebula-e2e-'));
  const ws = join(tmp, 'lume');
  mkdirSync(ws);
  // a few files, for the Files tool
  mkdirSync(join(ws, 'src/auth'), { recursive: true });
  writeFileSync(join(ws, 'src/auth/refresh.ts'), "export async function refresh(session: string) {\n  return fetch('/auth/refresh', { method: 'POST', headers: { 'x-device-sig': sign(session) } });\n}\n");
  writeFileSync(join(ws, 'README.md'), '# lume\n\nThe app under investigation.\n');
  // OpenSSH, which the machine may not have: Settings only asks its version
  const bin = join(tmp, 'bin');
  mkdirSync(bin);
  writeFileSync(join(bin, 'ssh'), '#!/bin/sh\necho "OpenSSH_10.0p1 (stand-in)" >&2\n', { mode: 0o755 });
  const port = 4900 + Math.floor(Math.random() * 90);
  const fake = spawn('bun', [join(root, 'tests/fake-opencode.ts'), '--port', String(port), '--speed', process.env.FAKE_SPEED ?? '3'], { stdio: ['ignore', 'pipe', 'pipe'] });
  console.log(`e2e logs in ${tmp}`);
  fake.stdout?.pipe(createWriteStream(join(tmp, 'fake.log')));
  fake.stderr?.pipe(createWriteStream(join(tmp, 'fake.err.log')));
  await waitLine(fake, /listening on (http\S+)/, 'the fake opencode');
  const core = spawn(join(root, 'target/debug/nebula-core'), ['serve', '--ui', join(root, 'dist'), '--attach', `http://127.0.0.1:${port}`, '--workspace', ws, '--claude', join(root, 'tests/fake-claude.mjs'), '--antigravity', join(root, 'tests/fake-agy.mjs')], {
    stdio: ['ignore', 'pipe', 'pipe'],
    // a home of its own: the stand-in for Claude Code keeps its conversations there, and nobody's settings are read
    env: { ...process.env, PATH: `${bin}${delimiter}${process.env.PATH}`, HOME: tmp, XDG_CONFIG_HOME: join(tmp, '.config'), CLAUDE_CONFIG_DIR: join(tmp, '.claude'), NEBULA_CONFIG_DIR: join(tmp, 'config'), NEBULA_LOG: process.env.NEBULA_LOG ?? 'nebula_core=debug' },
  });
  core.stderr?.pipe(createWriteStream(join(tmp, 'core.log')));
  const url = await waitLine(core, /listening on (http\S+)/, 'nebula-core');
  process.env.NEBULA_E2E_URL = url;
  process.env.NEBULA_E2E_WS = ws;
  process.env.NEBULA_E2E_FAKE = `http://127.0.0.1:${port}`;
  return async () => {
    core.kill();
    fake.kill();
  };
}
