// The commands of this machine that nebula uses, each asked on its own: one that is slow (glab asks its servers) keeps
// no other waiting
import { app } from './app.svelte';

/** `late`: it is there, and did not answer in time */
export type ToolStatus = { installed: boolean; ok: boolean; late?: boolean; detail: string };

/** where each one is installed from */
export const TOOL_PAGE: Record<string, string> = {
  opencode: 'https://opencode.ai',
  claude: 'https://code.claude.com/docs/en/setup',
  antigravity: 'https://antigravity.google/docs/cli',
  gh: 'https://cli.github.com',
  glab: 'https://gitlab.com/gitlab-org/cli',
  ssh: 'https://www.openssh.com/portable.html',
};

export class Tools {
  /** nothing for one that is still being asked */
  of = $state<Record<string, ToolStatus | undefined>>({});
  private round = 0;

  async check(ids: string[]): Promise<void> {
    const n = ++this.round;
    this.of = {};
    await Promise.all(
      ids.map(async (id) => {
        const r = await app.run<Record<string, ToolStatus>>('connectors.status', { only: id });
        if (n === this.round) this.of[id] = r?.[id] ?? { installed: true, ok: false, late: true, detail: '' };
      }),
    );
  }
}
