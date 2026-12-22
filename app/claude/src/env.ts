/** Would make Claude Code bill an API account, or talk to another server, instead of using the person's own sign-in */
const BILLING = new Set(['ANTHROPIC_API_KEY', 'ANTHROPIC_AUTH_TOKEN', 'ANTHROPIC_BASE_URL']);

/** The environment Claude Code starts with: this process's, without the above, and without what a Claude Code that
 *  started nebula left there about itself (its session, its host's credentials) */
export function cleanEnv(env: Record<string, string | undefined>): Record<string, string | undefined> {
  const nested = !!env.CLAUDECODE;
  const out: Record<string, string | undefined> = {};
  for (const [k, v] of Object.entries(env)) {
    if (BILLING.has(k) || k === 'CLAUDECODE' || k.startsWith('NEBULA_')) continue;
    if (nested && /^CLAUDE_(?!CONFIG_DIR$)/.test(k)) continue;
    out[k] = v;
  }
  out.CLAUDE_AGENT_SDK_CLIENT_APP = `nebula/${env.NEBULA_VERSION ?? 'dev'}`;
  return out;
}

/** What to tell the person when the Claude Code installed is not of the kind this engine was made for; null when it is.
 *  A newer one of the same major speaks the same way, as far as Anthropic keeps it so. */
export function versionNote(installed: string, madeFor: string): string | null {
  const read = (v: string) => /^(\d+)\.(\d+)\.(\d+)/.exec(v)?.slice(1).map(Number);
  const [has, wants] = [read(installed), read(madeFor)];
  if (!wants) return null;
  if (!has) return 'It did not say its version: something may not work as it should.';
  const by = has.map((n, i) => n - wants[i]).find((d) => d) ?? 0;
  if (by < 0) return `Claude Code ${installed} is older than the ${madeFor} nebula was made for: update it with claude update.`;
  if (has[0] > wants[0]) return `Claude Code ${installed} is newer than the ${madeFor} nebula was made for: something may not work until nebula is updated.`;
  return null;
}
