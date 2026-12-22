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
