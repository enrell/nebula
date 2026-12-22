import { describe, expect, it } from 'vitest';
import { ago, commandLine, decodeJwt, duration, failure, mask, money, tokens, until } from './format';

const enc = (o: object) => btoa(String.fromCharCode(...new TextEncoder().encode(JSON.stringify(o)))).replace(/=+$/, '').replace(/\+/g, '-').replace(/\//g, '_');

describe('format', () => {
  it('times', () => {
    const now = 1_000_000_000;
    expect(ago(now - 2000, now)).toBe('now');
    expect(ago(now - 42_000, now)).toBe('42s ago');
    expect(ago(now - 5 * 60_000, now)).toBe('5m ago');
    expect(ago(now - 3 * 3600_000, now)).toBe('3h ago');
    expect(until(now + 4 * 60_000, now)).toBe('in 4m');
    expect(until(now - 60_000, now)).toBe('expired 1m ago');
    expect(duration(850)).toBe('850 ms');
    expect(duration(2500)).toBe('2.5 s');
    expect(duration(125_000)).toBe('2m 5s');
    expect(duration(358 * 60_000 + 25_000)).toBe('5h 58m');
  });

  it('commands in one line', () => {
    expect(commandLine('sleep 5;\n  echo x')).toBe('sleep 5; ⏎ echo x');
    // a script written and then run: what runs is what matters
    expect(commandLine("cat > /tmp/a.py <<'PY'\nimport os\nprint(1)\nPY\npython3 /tmp/a.py | tee a.log")).toBe('python3 /tmp/a.py | tee a.log');
    expect(commandLine("cat > /tmp/a.py <<'PY'\nimport os\nPY")).toBe("cat > /tmp/a.py <<'PY'");
    expect(commandLine("python3 - <<EOF\nprint(1)\nEOF")).toBe('python3 - <<EOF');
  });

  it('numbers', () => {
    expect(tokens(950)).toBe('950');
    expect(tokens(1500)).toBe('1.5k');
    expect(tokens(25_000)).toBe('25k');
    expect(money(0)).toBe('$0');
    expect(money(0.004)).toBe('<$0.01');
    expect(money(1.234)).toBe('$1.23');
  });

  it('jwt', () => {
    const t = `${enc({ alg: 'HS256', typ: 'JWT' })}.${enc({ sub: 'u_1', exp: 2000, iat: 1000, name: 'Ána' })}.sig`;
    const j = decodeJwt(`Bearer ${t}`)!;
    expect(j.header.alg).toBe('HS256');
    expect(j.payload.name).toBe('Ána');
    expect(j.expires).toBe(2_000_000);
    expect(decodeJwt('not.a.jwt')).toBeNull();
    expect(decodeJwt('eyJhbGc.x.y')).toBeNull();
  });

  it('failure: a core on another machine that is older than the window', () => {
    expect(failure('unknown method agent.background', 'box')).toContain('box runs an older nebula-core');
    expect(failure('unknown method agent.background', null)).toBe('unknown method agent.background');
    expect(failure('no such agent', 'box')).toBe('no such agent');
  });

  it('mask', () => {
    expect(mask('short')).toBe('•••••');
    expect(mask('abcdefghijklmnopqrstuvwxyz')).toBe('abcdef…wxyz (26 chars)');
  });
});
