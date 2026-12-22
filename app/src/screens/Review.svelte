<script lang="ts">
  import { fade } from 'svelte/transition';
  import { app } from '../lib/app.svelte';
  import type { DiffFile } from '../lib/types';
  import Icon from '../components/Icon.svelte';
  import AgentBadge from '../components/AgentBadge.svelte';
  import Button from '../components/Button.svelte';

  let loading = $state(false);
  let current = $state<{ session: string; file: string } | null>(null);

  async function load() {
    loading = true;
    await Promise.all(app.agents.map((a) => app.loadDiff(a.session)));
    loading = false;
  }
  $effect(() => {
    void load();
  });

  const groups = $derived(app.agents.map((a) => ({ agent: a, files: app.diffs[a.session] ?? [] })).filter((g) => g.files.length));
  const flat = $derived(groups.flatMap((g) => g.files.map((f) => ({ session: g.agent.session, f }))));
  const pending = $derived(flat.filter((x) => !x.f.reviewed).length);
  const sel = $derived(flat.find((x) => current && x.session === current.session && x.f.file === current.file) ?? null);
  const selAgent = $derived(sel ? app.agentBy(sel.session) : undefined);

  $effect(() => {
    if (!sel && flat.length) current = { session: flat[0].session, file: flat[0].f.file };
  });

  interface Line {
    kind: 'add' | 'del' | 'ctx' | 'hunk' | 'meta';
    text: string;
    a?: number;
    b?: number;
  }
  function parse(patch: string): Line[] {
    const out: Line[] = [];
    let a = 0,
      b = 0;
    for (const raw of patch.split('\n')) {
      if (raw.startsWith('@@')) {
        const m = /@@ -(\d+)(?:,\d+)? \+(\d+)/.exec(raw);
        if (m) {
          a = Number(m[1]);
          b = Number(m[2]);
        }
        out.push({ kind: 'hunk', text: raw });
      } else if (raw.startsWith('+++') || raw.startsWith('---') || raw.startsWith('diff ') || raw.startsWith('index ')) {
        out.push({ kind: 'meta', text: raw });
      } else if (raw.startsWith('+')) out.push({ kind: 'add', text: raw.slice(1), b: b++ });
      else if (raw.startsWith('-')) out.push({ kind: 'del', text: raw.slice(1), a: a++ });
      else if (raw.startsWith('\\')) out.push({ kind: 'meta', text: raw });
      else out.push({ kind: 'ctx', text: raw.slice(1), a: a++, b: b++ });
    }
    while (out.length && out[out.length - 1].kind === 'ctx' && !out[out.length - 1].text) out.pop();
    return out.filter((l) => l.kind !== 'meta' || l.text.startsWith('\\'));
  }
  const lines = $derived(sel ? parse(sel.f.patch) : []);
  // side by side (Appearance > Diff view): what was on the left, what is on the right; removed lines face the lines
  // that replaced them
  interface Row {
    i: number;
    full?: Line;
    left?: Line;
    right?: Line;
  }
  const rows = $derived.by(() => {
    const out: Row[] = [];
    for (let k = 0; k < lines.length; ) {
      const l = lines[k];
      if (l.kind === 'hunk' || l.kind === 'meta') {
        out.push({ i: k, full: l });
        k++;
      } else if (l.kind === 'ctx') {
        out.push({ i: k, left: l, right: l });
        k++;
      } else {
        const dels: Line[] = [];
        const adds: Line[] = [];
        const at = k;
        while (k < lines.length && lines[k].kind === 'del') dels.push(lines[k++]);
        while (k < lines.length && lines[k].kind === 'add') adds.push(lines[k++]);
        for (let j = 0; j < Math.max(dels.length, adds.length); j++) out.push({ i: at + j, left: dels[j], right: adds[j] });
      }
    }
    return out;
  });
  const split = $derived(app.look.diffView === 'split');

  async function mark(session: string, f: DiffFile, reviewed = !f.reviewed) {
    f.reviewed = reviewed;
    await app.run('review.mark', { session, file: f.file, hash: f.hash, reviewed });
    if (reviewed) next();
  }
  function next(step = 1) {
    if (!flat.length) return;
    const i = flat.findIndex((x) => current && x.session === current.session && x.f.file === current.file);
    const n = flat[(i + step + flat.length) % flat.length];
    current = { session: n.session, file: n.f.file };
  }
  function key(e: KeyboardEvent) {
    const t = e.target as HTMLElement;
    if (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || app.palette) return;
    if (e.key === 'j' || e.key === 'ArrowDown') (e.preventDefault(), next(1));
    else if (e.key === 'k' || e.key === 'ArrowUp') (e.preventDefault(), next(-1));
    else if (e.key === 'r' && sel) (e.preventDefault(), mark(sel.session, sel.f));
  }
  // the hunk under a header line, as a diff, into the agent's message
  function askHunk(i: number) {
    if (!sel) return;
    const out = [lines[i].text];
    for (let j = i + 1; j < lines.length && lines[j].kind !== 'hunk'; j++) {
      const l = lines[j];
      out.push(`${l.kind === 'add' ? '+' : l.kind === 'del' ? '-' : ' '}${l.text}`);
    }
    void app.ask(sel.session, `About this part of your change to ${sel.f.file}:\n\`\`\`diff\n${out.join('\n')}\n\`\`\`\n`);
  }
  function ask() {
    if (!sel) return;
    void app.ask(sel.session, `About your change to ${sel.f.file}: `);
  }
</script>

<svelte:window onkeydown={key} />

<div class="screen">
  <aside class="files">
    <header>
      <span class="label">Changes</span>
      <span class="faint n">{pending ? `${pending} to review` : flat.length ? 'all reviewed' : ''}</span>
      <button class="x" aria-label="Refresh" title="Refresh" onclick={load}><Icon name="refresh" size={14} class={loading ? 'spinning' : ''} /></button>
    </header>
    <div class="scroll list">
      {#each groups as g (g.agent.session)}
        <div class="agent">
          <AgentBadge letter={g.agent.letter} color={g.agent.color} size={18} />
          <span class="ellipsis">{g.agent.name}</span>
          <span class="faint n">{g.files.filter((f) => !f.reviewed).length}/{g.files.length}</span>
        </div>
        <ul>
          {#each g.files as f (f.file)}
            <li>
              <button class="file" class:on={current?.session === g.agent.session && current?.file === f.file} class:done={f.reviewed} onclick={() => (current = { session: g.agent.session, file: f.file })}>
                <input type="checkbox" checked={f.reviewed} onclick={(e) => (e.stopPropagation(), mark(g.agent.session, f, (e.target as HTMLInputElement).checked))} aria-label="Reviewed {f.file}" />
                <span class="fname mono ellipsis" title={f.file}>{f.file.split('/').pop()}<span class="dir faint">{f.file.includes('/') ? ` ${f.file.slice(0, f.file.lastIndexOf('/'))}` : ''}</span></span>
                <span class="add mono">+{f.additions}</span><span class="del mono">−{f.deletions}</span>
              </button>
            </li>
          {/each}
        </ul>
      {:else}
        <p class="empty faint" in:fade>{loading ? 'Reading the changes…' : 'No agent changed a file yet.'}</p>
      {/each}
    </div>
    <footer class="faint"><kbd>J</kbd> <kbd>K</kbd> move · <kbd>R</kbd> reviewed</footer>
  </aside>

  <section class="diff">
    {#if sel}
      <header class="dh">
        {#if selAgent}<AgentBadge letter={selAgent.letter} color={selAgent.color} size={20} />{/if}
        <span class="mono path selectable">{sel.f.file}</span>
        <span class="status s-{sel.f.status}">{sel.f.status}</span>
        <span class="add mono">+{sel.f.additions}</span><span class="del mono">−{sel.f.deletions}</span>
        <span class="grow"></span>
        <Button size="sm" variant="ghost" icon="send2" onclick={ask}>Ask {selAgent?.letter}</Button>
        <Button size="sm" variant={sel.f.reviewed ? 'quiet' : 'primary'} icon="check" kbd="R" onclick={() => mark(sel.session, sel.f)}>{sel.f.reviewed ? 'Reviewed' : 'Mark reviewed'}</Button>
      </header>
      <div class="code scroll selectable" role="table" aria-label="Changes to {sel.f.file}">
        {#if split}
          {#each rows as r (r.i)}
            {#if r.full}
              <div class="ln diff-row k-{r.full.kind}" role="row"><span class="t diff-line full" role="cell">{r.full.text}{#if r.full.kind === 'hunk'}<button class="ask-hunk" onclick={() => askHunk(r.i)}><Icon name="send2" size={11} /> Ask {selAgent?.letter} about this</button>{/if}</span></div>
            {:else}
              <div class="sl diff-row" role="row">
                <span class="num" role="cell">{r.left?.a ?? ''}</span>
                <span class="t diff-line half k-{r.left?.kind ?? 'none'}" class:diff-del-bg={r.left?.kind === 'del'} role="cell">{r.left?.text ?? ''}</span>
                <span class="num" role="cell">{r.right?.b ?? ''}</span>
                <span class="t diff-line half k-{r.right?.kind ?? 'none'}" class:diff-add-bg={r.right?.kind === 'add'} role="cell">{r.right?.text ?? ''}</span>
              </div>
            {/if}
          {/each}
        {:else}
        {#each lines as l, i (i)}
          <div class="ln diff-row k-{l.kind}" class:diff-add-bg={l.kind === 'add'} class:diff-del-bg={l.kind === 'del'} role="row">
            <span class="num" role="cell">{l.a ?? ''}</span><span class="num" role="cell">{l.b ?? ''}</span>
            <span class="sign diff-sign" role="cell">{l.kind === 'add' ? '+' : l.kind === 'del' ? '−' : ''}</span>
            <span class="t diff-line" role="cell">{l.text}{#if l.kind === 'hunk'}<button class="ask-hunk" onclick={() => askHunk(i)}><Icon name="send2" size={11} /> Ask {selAgent?.letter} about this</button>{/if}</span>
          </div>
        {/each}
        {/if}
        {#if sel.f.patch === ''}<p class="faint empty">No textual changes (a binary file, or only its mode changed).</p>{/if}
      </div>
    {:else}
      <div class="none faint">Nothing to show.</div>
    {/if}
  </section>
</div>

<style>
  .screen {
    height: 100%;
    display: grid;
    grid-template-columns: var(--sidebar) minmax(0, 1fr);
  }
  .files {
    display: flex;
    flex-direction: column;
    min-height: 0;
    border-right: 1px solid var(--line);
    background: var(--bg);
  }
  header {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 12px 12px 8px 16px;
  }
  .n {
    font-size: var(--text-xs);
  }
  .x {
    margin-left: auto;
    display: grid;
    place-items: center;
    width: 26px;
    height: 26px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .x:hover {
    background: var(--bg-3);
    color: var(--text);
  }
  :global(.spinning) {
    animation: spin 0.8s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  .list {
    flex: 1;
    min-height: 0;
    padding: 0 8px 8px;
  }
  .agent {
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 10px 8px 4px;
    font-weight: 600;
    font-size: var(--text-sm);
  }
  .agent .ellipsis {
    flex: 1;
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 0;
  }
  .file {
    width: 100%;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 5px 8px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    text-align: left;
  }
  .file:hover {
    background: var(--bg-2);
  }
  .file.on {
    background: var(--bg-3);
  }
  .file.done .fname {
    color: var(--text-3);
  }
  .file input {
    margin: 0;
    accent-color: var(--ok);
  }
  .fname {
    flex: 1;
    min-width: 0;
    font-size: 12px;
  }
  .dir {
    font-size: 11px;
  }
  .add {
    color: var(--ok);
    font-size: 11px;
  }
  .del {
    color: var(--bad);
    font-size: 11px;
  }
  footer {
    padding: 8px 16px 12px;
    font-size: var(--text-xs);
    display: flex;
    gap: 5px;
    align-items: center;
    border-top: 1px solid var(--line);
  }
  .empty {
    padding: 12px 8px;
    font-size: var(--text-sm);
  }
  .diff {
    display: flex;
    flex-direction: column;
    min-width: 0;
    min-height: 0;
  }
  .dh {
    padding: 10px 20px;
    border-bottom: 1px solid var(--line);
  }
  .path {
    font-size: 12.5px;
    font-weight: 600;
    min-width: 0;
    overflow-wrap: anywhere;
  }
  .grow {
    flex: 1;
  }
  .status {
    font-size: 10.5px;
    font-weight: 600;
    padding: 0 6px;
    border-radius: 5px;
    line-height: 17px;
    background: var(--bg-4);
    color: var(--text-2);
  }
  .s-added {
    color: var(--ok);
    background: var(--ok-bg);
  }
  .s-deleted {
    color: var(--bad);
    background: var(--bad-bg);
  }
  .code {
    flex: 1;
    min-height: 0;
    font-family: var(--font-mono);
    font-size: var(--text-code);
    line-height: 1.6;
    padding: 6px 0 24px;
  }
  .ln {
    display: grid;
    grid-template-columns: 48px 48px 18px 1fr;
    min-width: max-content;
  }
  .sl {
    display: grid;
    grid-template-columns: 44px minmax(0, 1fr) 44px minmax(0, 1fr);
    min-width: max-content;
  }
  .t.half {
    min-width: 0;
    overflow: hidden;
  }
  .sl .k-del.t {
    background: var(--diff-del);
    color: var(--diff-del-text);
  }
  .sl .k-add.t {
    background: var(--diff-add);
    color: var(--diff-add-text);
  }
  .sl .k-none.t {
    background: color-mix(in srgb, var(--bg-2) 60%, transparent);
  }
  .t.full {
    grid-column: 1 / -1;
  }
  .num {
    padding-right: 10px;
    text-align: right;
    color: var(--text-3);
    font-size: 11px;
    user-select: none;
  }
  .sign {
    color: var(--text-3);
    user-select: none;
  }
  .t {
    white-space: pre;
    padding-right: 24px;
  }
  .k-add {
    background: var(--diff-add);
  }
  .k-add .t,
  .k-add .sign {
    color: var(--diff-add-text);
  }
  .k-del {
    background: var(--diff-del);
  }
  .k-del .t,
  .k-del .sign {
    color: var(--diff-del-text);
  }
  .k-hunk {
    color: var(--text-3);
    background: var(--bg-2);
    margin: 6px 0 2px;
  }
  .k-hunk .t {
    padding-left: 4px;
    display: flex;
    align-items: center;
    gap: 12px;
  }
  .ask-hunk {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 20px;
    padding: 0 8px;
    border: 0;
    border-radius: 5px;
    background: transparent;
    color: var(--text-3);
    font-family: var(--font-ui);
    font-size: 11px;
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  .ln:hover .ask-hunk,
  .ask-hunk:focus-visible {
    opacity: 1;
  }
  .ask-hunk:hover {
    background: var(--hover);
    color: var(--text);
  }
  .k-meta {
    color: var(--text-3);
  }
  .none {
    margin: auto;
  }
</style>
