<script lang="ts">
  // One file's changes, line by line or side by side (Appearance > Diff view); `onask`: what a hunk's button does with it
  import { app } from '../lib/app.svelte';
  import { kindOf } from '../lib/media';
  import Icon from './Icon.svelte';
  import Media from './media/Media.svelte';
  let { file, patch, onask, asklabel = 'Ask about this', session, task, rev }: { file: string; patch: string; onask?: (hunk: string) => void; asklabel?: string; session?: string; task?: number; rev?: number | string } = $props();
  // an image or a model it changed is seen, not read
  let seen = $state(0);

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
    // git's own lines about the file come before its first hunk
    let head = /^(diff |index |---|\+\+\+)/.test(patch);
    for (const raw of patch.split('\n')) {
      if (raw.startsWith('@@')) {
        head = false;
        const m = /@@ -(\d+)(?:,\d+)? \+(\d+)/.exec(raw);
        if (m) {
          a = Number(m[1]);
          b = Number(m[2]);
        }
        out.push({ kind: 'hunk', text: raw });
      } else if (head) {
        out.push({ kind: 'meta', text: raw });
      } else if (raw.startsWith('+')) out.push({ kind: 'add', text: raw.slice(1), b: b++ });
      else if (raw.startsWith('-')) out.push({ kind: 'del', text: raw.slice(1), a: a++ });
      else if (raw.startsWith('\\')) out.push({ kind: 'meta', text: raw });
      else out.push({ kind: 'ctx', text: raw.slice(1), a: a++, b: b++ });
    }
    while (out.length && out[out.length - 1].kind === 'ctx' && !out[out.length - 1].text) out.pop();
    return out.filter((l) => l.kind !== 'meta' || l.text.startsWith('\\'));
  }
  const lines = $derived(parse(patch));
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

  // the hunk under a header line, as a diff, for whoever is asked about it
  function askHunk(i: number) {
    const out = [lines[i].text];
    for (let j = i + 1; j < lines.length && lines[j].kind !== 'hunk'; j++) {
      const l = lines[j];
      out.push(`${l.kind === 'add' ? '+' : l.kind === 'del' ? '-' : ' '}${l.text}`);
    }
    onask?.(out.join('\n'));
  }
</script>

<div class="code scroll selectable" role="table" aria-label="Changes to {file}">
  {#if kindOf(file)}<div class="look"><Media paths={[file]} {session} {task} {rev} onfound={(n) => (seen = n)} /></div>{/if}
  {#if split}
    {#each rows as r (r.i)}
      {#if r.full}
        <div class="ln diff-row k-{r.full.kind}" role="row"><span class="t diff-line full" role="cell">{r.full.text}{#if onask && r.full.kind === 'hunk'}<button class="ask-hunk" onclick={() => askHunk(r.i)}><Icon name="send2" size={11} /> {asklabel}</button>{/if}</span></div>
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
        <span class="t diff-line" role="cell">{l.text}{#if onask && l.kind === 'hunk'}<button class="ask-hunk" onclick={() => askHunk(i)}><Icon name="send2" size={11} /> {asklabel}</button>{/if}</span>
      </div>
    {/each}
  {/if}
  {#if !lines.length && !seen}<p class="faint empty">No textual changes (a binary file, or only its name or mode changed).</p>{/if}
</div>

<style>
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
    border-radius: var(--radius);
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
  .look {
    padding: 4px 16px;
    font-family: var(--font-ui);
  }
  .empty {
    padding: 12px 16px;
    font-family: var(--font-ui);
    font-size: var(--text-sm);
  }
</style>
