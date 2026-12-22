<script lang="ts">
  // The repository's open pull requests (gh) or merge requests (glab): each opens to its diff here, goes to an agent to
  // review, or opens outside
  import { slide } from '../lib/motion';
  import { app } from '../lib/app.svelte';
  import { ago } from '../lib/format';
  import { openOutside } from '../lib/open';
  import Button from '../components/Button.svelte';
  import Empty from '../components/Empty.svelte';
  import Icon from '../components/Icon.svelte';

  interface Pr {
    number: number;
    title: string;
    author?: { login?: string };
    headRefName?: string;
    isDraft?: boolean;
    updatedAt?: string;
    url?: string;
    reviewDecision?: string | null;
    state?: string;
  }
  let data = $state<{ tool: 'gh' | 'glab' | null; items: Pr[]; error?: string } | null>(null);
  let loading = $state(false);
  let open = $state<number | null>(null);
  let diffs = $state<Record<number, string>>({});

  async function load() {
    loading = true;
    data = await app.run('prs.list');
    loading = false;
  }
  $effect(() => {
    if (app.ws && !data && !loading) void load();
  });
  async function toggle(pr: Pr) {
    open = open === pr.number ? null : pr.number;
    if (open && diffs[pr.number] === undefined && data?.tool) {
      const r = await app.run<{ text: string }>('prs.diff', { number: pr.number, tool: data.tool });
      diffs[pr.number] = r?.text ?? '';
    }
  }
  function review(pr: Pr) {
    if (app.agent) app.ask(app.agent.session, `Review ${data?.tool === 'glab' ? 'merge request !' : 'pull request #'}${pr.number} (${pr.title})${pr.url ? `: ${pr.url}` : ''}. Read its diff, say what it changes and what could break, and what you would ask its author.`);
  }
  const lineClass = (l: string) => (l.startsWith('+++') || l.startsWith('---') ? 'meta' : l.startsWith('+') ? 'add' : l.startsWith('-') ? 'del' : l.startsWith('@@') ? 'hunk' : l.startsWith('diff ') ? 'file' : '');
</script>

<div class="prs scroll">
  <header class="head" hidden={!data?.items.length}>
    <span class="faint">{data?.tool === 'glab' ? 'Merge requests' : 'Pull requests'}{data?.items.length ? ` · ${data.items.length} open` : ''}</span>
    <button class="b" aria-label="Refresh" title="Refresh" onclick={load} disabled={loading}><Icon name="refresh" size={13} /></button>
  </header>
  {#if loading && !data}
    <Empty icon="diff" title="Asking gh and glab…" />
  {:else if data && !data.tool}
    <Empty icon="diff" title="No repository to ask">
      This folder has no GitHub or GitLab remote, or neither command is signed in: run <span class="mono">gh auth login</span> or <span class="mono">glab auth login</span> on {app.remote ?? 'this machine'}.
      {#if data.error}<details><summary>What they said</summary><span class="mono said selectable">{data.error}</span></details>{/if}
      {#snippet actions()}<Button size="sm" icon="refresh" onclick={load} disabled={loading}>Try again</Button>{/snippet}
    </Empty>
  {:else if data && !data.items.length}
    <Empty icon="diff" title="No open {data.tool === 'glab' ? 'merge' : 'pull'} requests" />
  {:else if data}
    <ul>
      {#each data.items as pr (pr.number)}
        <li>
          <button class="row" class:on={open === pr.number} onclick={() => toggle(pr)}>
            <span class="num mono faint">{data.tool === 'glab' ? '!' : '#'}{pr.number}</span>
            <span class="title ellipsis">{pr.title}</span>
            {#if pr.isDraft}<span class="tag">draft</span>{/if}
            {#if pr.reviewDecision === 'APPROVED'}<span class="tag ok">approved</span>{:else if pr.reviewDecision === 'CHANGES_REQUESTED'}<span class="tag bad">changes</span>{/if}
          </button>
          <div class="meta faint">{pr.author?.login ?? ''}{pr.headRefName ? ` · ${pr.headRefName}` : ''}{pr.updatedAt ? ` · ${ago(Date.parse(pr.updatedAt))}` : ''}</div>
          {#if open === pr.number}
            <div class="detail" transition:slide={{ duration: 160 }}>
              <div class="acts">
                {#if app.agent}<button onclick={() => review(pr)}><Icon name="sparkle" size={12} /> Ask {app.agent.name} to review</button>{/if}
                {#if pr.url}<button onclick={() => openOutside(pr.url!)}><Icon name="link" size={12} /> Open</button>{/if}
              </div>
              {#if diffs[pr.number] === undefined}
                <p class="faint small">Loading the diff…</p>
              {:else}
                <pre class="diff mono selectable">{#each diffs[pr.number].split('\n').slice(0, 1500) as l, i (i)}<span class={lineClass(l)}>{l}
</span>{/each}</pre>
              {/if}
            </div>
          {/if}
        </li>
      {/each}
    </ul>
  {/if}
</div>

<style>
  .prs {
    height: 100%;
    overflow-y: auto;
    padding: 4px 8px 16px;
  }
  .head {
    display: flex;
    align-items: center;
    height: 36px;
    padding: 0 6px;
    font-size: var(--text-sm);
  }
  .head span {
    flex: 1;
  }
  .b {
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
  }
  .b:hover {
    background: var(--hover);
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  li {
    padding: 2px 0 6px;
    border-bottom: 1px solid var(--line);
  }
  .row {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 8px;
    min-width: 0;
    padding: 6px 6px 2px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
  }
  .row:hover,
  .row.on {
    background: var(--hover);
  }
  .title {
    flex: 1;
    min-width: 0;
  }
  .num {
    font-size: 11.5px;
  }
  .tag {
    padding: 0 6px;
    border-radius: var(--radius-sm);
    background: var(--bg-3);
    color: var(--text-2);
    font-size: 10.5px;
    line-height: 17px;
  }
  .tag.ok {
    background: var(--ok-bg);
    color: var(--ok);
  }
  .tag.bad {
    background: var(--bad-bg);
    color: var(--bad);
  }
  .meta {
    padding: 0 6px 0 44px;
    font-size: var(--text-xs);
  }
  .detail {
    padding: 8px 6px 4px;
  }
  .acts {
    display: flex;
    gap: 6px;
    margin-bottom: 8px;
  }
  .acts button {
    display: flex;
    align-items: center;
    gap: 5px;
    height: 24px;
    padding: 0 8px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius-sm);
    background: var(--bg);
    font-size: var(--text-sm);
  }
  .diff {
    max-height: 420px;
    overflow: auto;
    margin: 0;
    padding: 8px;
    border-radius: var(--radius);
    background: var(--bg);
    font-size: 11.5px;
    line-height: 1.5;
  }
  .add {
    color: var(--diff-add-text);
    background: var(--diff-add);
  }
  .del {
    color: var(--diff-del-text);
    background: var(--diff-del);
  }
  .hunk {
    color: var(--accent);
  }
  .file,
  .meta-l {
    color: var(--text);
    font-weight: 600;
  }
  .head[hidden] {
    display: none;
  }
  details {
    margin-top: 10px;
  }
  summary {
    cursor: default;
  }
  .said {
    display: block;
    margin-top: 6px;
    font-size: var(--text-xs);
    white-space: pre-wrap;
  }
  .small {
    font-size: var(--text-xs);
  }
</style>
