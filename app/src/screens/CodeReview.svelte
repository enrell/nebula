<script lang="ts">
  // Code Review: the pull requests that wait for the examiner's review (gh), each opened to its diff, and handed to an
  // agent to review first. Without gh signed in, the hosts to connect.
  import { fly, slide } from '../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { untrack } from 'svelte';
  import { app } from '../lib/app.svelte';
  import { ago } from '../lib/format';
  import { copy } from '../lib/export';
  import { openOutside } from '../lib/open';
  import { Tools, TOOL_PAGE } from '../lib/tools.svelte';
  import Icon from '../components/Icon.svelte';
  import Button from '../components/Button.svelte';

  interface Pr {
    number: number;
    title: string;
    repository?: { nameWithOwner?: string; name?: string };
    author?: { login?: string };
    url?: string;
    updatedAt?: string;
    isDraft?: boolean;
  }
  const tools = new Tools();
  const signedIn = $derived(!!tools.of.gh?.ok);
  let prs = $state<{ items: Pr[]; error?: string } | null>(null);
  let open = $state<string | null>(null);
  let diffs = $state<Record<string, string>>({});
  const key = (p: Pr) => `${p.repository?.nameWithOwner}#${p.number}`;

  async function load() {
    prs = null;
    prs = await app.run('review.requested');
  }
  $effect(() => untrack(() => void tools.check(HOSTS.map((h) => h.id))));
  // GitHub's are asked for as soon as gh answers
  $effect(() => {
    if (signedIn) untrack(() => void load());
  });

  async function toggle(p: Pr) {
    const k = key(p);
    open = open === k ? null : k;
    if (open && diffs[k] === undefined) {
      const r = await app.run<{ text: string }>('prs.diff', { number: p.number, repo: p.repository?.nameWithOwner ?? '' });
      diffs[k] = r?.text ?? '';
    }
  }
  async function review(p: Pr) {
    if (!app.ws) {
      app.toast('info', 'Open a workspace first: the agent reviews there');
      return;
    }
    app.view = 'agents';
    await app.quickAgent(undefined, `Review pull request ${p.repository?.nameWithOwner}#${p.number} (${p.title}): ${p.url}. Read its diff with gh, say what it changes, what could break and what is not tested, and list what you would ask its author. Do not post anything on it.`);
  }
  const lineClass = (l: string) => (l.startsWith('+++') || l.startsWith('---') ? 'file' : l.startsWith('+') ? 'add' : l.startsWith('-') ? 'del' : l.startsWith('@@') ? 'hunk' : l.startsWith('diff ') ? 'file' : '');
  const HOSTS = [
    { id: 'gh', name: 'GitHub', what: 'Review requests, through the gh command', how: 'gh auth login' },
    { id: 'glab', name: 'GitLab', what: 'Merge requests, through the glab command', how: 'glab auth login' },
  ];
</script>

<div class="cr scroll" in:fly={{ y: 6, duration: 200, easing: cubicOut }}>
  <div class="hero">
    <div class="grid" aria-hidden="true"></div>
    <div class="eyebrow mono">Code review</div>
    <h1>Review pull requests<br />with your agents</h1>
    <p class="sub">See the pull requests that wait for you, and have an agent read each one before you read a line of the diff.</p>
  </div>

  <div class="body">
    <div class="label mono">Your code hosts</div>
    <div class="hosts">
      {#each HOSTS as h (h.id)}
        {@const st = tools.of[h.id]}
        <div class="host">
          <Icon name={h.id === 'gh' ? 'github' : 'gitlab'} size={16} />
          <div class="hmain"><div class="hname">{h.name}</div><div class="faint small ellipsis" title={h.what}>{h.what}</div></div>
          {#if !st}<span class="faint small">Checking…</span>
          {:else if st.ok}<span class="state"><span class="okc"><Icon name="check" size={12} /></span> Connected</span>
          {:else if st.late}<span class="faint small" title={st.detail}>No answer</span>
          {:else if !st.installed}<Button size="sm" variant="quiet" onclick={() => openOutside(TOOL_PAGE[h.id])}>Install</Button>
          {:else}<Button size="sm" variant="quiet" onclick={async () => app.toast((await copy(h.how)) ? 'ok' : 'error', `Copied: ${h.how}. Run it in a terminal${app.remote ? ` on ${app.remote}` : ''}, then come back.`)}>Connect</Button>{/if}
        </div>
      {/each}
    </div>

    {#if signedIn}
      <div class="label mono head">Waiting for your review <button class="re" onclick={load} aria-label="Reload"><Icon name="refresh" size={12} /></button></div>
      {#if !prs}
        <p class="faint small">Asking GitHub…</p>
      {:else if prs.error}
        <p class="faint small mono">{prs.error}</p>
      {:else if !prs.items.length}
        <p class="faint">Nothing waits for your review.</p>
      {:else}
        <ul class="prs">
          {#each prs.items as p (key(p))}
            <li>
              <button class="pr" class:on={open === key(p)} onclick={() => toggle(p)}>
                <span class="repo mono faint">{p.repository?.nameWithOwner}#{p.number}</span>
                <span class="title ellipsis">{p.title}</span>
                {#if p.isDraft}<span class="tag">draft</span>{/if}
                <span class="faint small when">{p.author?.login}{p.updatedAt ? ` · ${ago(Date.parse(p.updatedAt))}` : ''}</span>
              </button>
              {#if open === key(p)}
                <div class="detail" transition:slide={{ duration: 160 }}>
                  <div class="acts">
                    <Button size="sm" variant="cta" icon="sparkle" onclick={() => review(p)}>Review with an agent</Button>
                    {#if p.url}<Button size="sm" variant="quiet" icon="link" onclick={() => openOutside(p.url!)}>Open</Button>{/if}
                  </div>
                  {#if diffs[key(p)] === undefined}<p class="faint small">Loading the diff…</p>
                  {:else}<pre class="diff mono selectable">{#each diffs[key(p)].split('\n').slice(0, 2000) as l, i (i)}<span class={lineClass(l)}>{l}
</span>{/each}</pre>{/if}
                </div>
              {/if}
            </li>
          {/each}
        </ul>
      {/if}
    {/if}
  </div>
</div>

<style>
  .cr {
    height: 100%;
    overflow-y: auto;
  }
  .hero {
    position: relative;
    display: flex;
    flex-direction: column;
    align-items: center;
    padding: 260px 24px 36px;
    text-align: center;
  }
  /* a grid that fades out toward the edges and the text */
  .grid {
    position: absolute;
    inset: 40px 0 auto 0;
    height: 340px;
    background-image: linear-gradient(var(--line) 1px, transparent 1px), linear-gradient(90deg, var(--line) 1px, transparent 1px);
    background-size: 48px 48px;
    background-position: center top;
    mask-image: radial-gradient(ellipse 60% 85% at 50% 0%, black 30%, transparent 75%);
    opacity: 0.9;
  }
  .eyebrow {
    position: relative;
    color: color-mix(in srgb, var(--cta) 75%, var(--text-2));
    font-size: 10.5px;
    letter-spacing: 0.08em;
    text-transform: uppercase;
  }
  h1 {
    position: relative;
    margin: 10px 0 12px;
    font-size: 30px;
    font-weight: 400;
    line-height: 1.2;
    letter-spacing: -0.02em;
  }
  .sub {
    position: relative;
    max-width: 380px;
    margin: 0;
    color: var(--text-2);
  }
  .body {
    width: min(440px, calc(100% - 48px));
    margin: 0 auto 60px;
  }
  .body:has(.prs) {
    width: min(880px, calc(100% - 48px));
  }
  .label {
    display: flex;
    align-items: center;
    gap: 8px;
    margin: 8px 0 10px;
    color: var(--text-2);
    font-size: 12px;
    text-transform: uppercase;
    letter-spacing: 0.04em;
  }
  .label.head {
    margin-top: 32px;
  }
  .re {
    display: grid;
    place-items: center;
    width: 22px;
    height: 22px;
    border: 0;
    border-radius: var(--radius-sm);
    background: transparent;
    color: var(--text-3);
  }
  .hosts {
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-2);
  }
  .host {
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 10px 14px;
    text-align: left;
  }
  .host + .host {
    border-top: 1px solid var(--line-2);
  }
  .hmain {
    flex: 1;
    min-width: 0;
  }
  .hname {
    font-size: 12.5px;
    font-weight: 500;
  }
  .small {
    font-size: var(--text-sm);
  }
  .hmain .small {
    font-size: var(--text-xs);
  }
  .state {
    display: flex;
    align-items: center;
    gap: 5px;
    color: var(--text-2);
    font-size: var(--text-sm);
  }
  .okc {
    display: inline-flex;
    color: var(--ok);
  }
  .prs {
    list-style: none;
    margin: 0;
    padding: 0;
    border: 1px solid var(--line);
    border-radius: var(--radius);
  }
  .prs li + li {
    border-top: 1px solid var(--line);
  }
  .pr {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 11px 14px;
    border: 0;
    background: transparent;
    color: var(--text);
    text-align: left;
  }
  .pr:hover,
  .pr.on {
    background: var(--hover);
  }
  .repo {
    font-size: 11.5px;
    white-space: nowrap;
  }
  .title {
    flex: 1;
    min-width: 0;
  }
  .when {
    white-space: nowrap;
  }
  .tag {
    padding: 0 6px;
    border-radius: var(--radius-sm);
    background: var(--bg-3);
    color: var(--text-2);
    font-size: 10.5px;
  }
  .detail {
    padding: 4px 14px 14px;
  }
  .acts {
    display: flex;
    gap: 8px;
    margin-bottom: 10px;
  }
  .diff {
    max-height: 520px;
    overflow: auto;
    margin: 0;
    padding: 10px;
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
  .file {
    color: var(--text);
    font-weight: 600;
  }
</style>
