<script lang="ts">
  // A page beside the agent: the app under investigation's local server, a dashboard, the docs. Many sites refuse to be
  // shown inside another app (X-Frame-Options, frame-ancestors): those open outside, in the system's browser.
  import { app } from '../lib/app.svelte';
  import { openOutside } from '../lib/open';
  import Empty from '../components/Empty.svelte';
  import Icon from '../components/Icon.svelte';

  let url = $state('');
  let shown = $state('');
  let frame: HTMLIFrameElement | undefined = $state();

  function go(u: string) {
    let v = u.trim();
    if (!v) return;
    if (!/^[a-z]+:\/\//i.test(v)) v = /^(localhost|127\.|\[::1\])/.test(v) ? `http://${v}` : `https://${v}`;
    url = v;
    shown = v;
  }
  $effect(() => {
    const u = app.browserUrl;
    if (!u) return;
    app.browserUrl = null;
    go(u);
  });
</script>

<div class="browser-tool">
  <form class="bar" onsubmit={(e) => (e.preventDefault(), go(url))}>
    <button type="button" class="b" aria-label="Reload" title="Reload" disabled={!shown} onclick={() => frame && (frame.src = shown)}><Icon name="refresh" size={13} /></button>
    <input bind:value={url} placeholder="localhost:5173" aria-label="Address" autocomplete="off" spellcheck="false" />
    <button type="button" class="b" aria-label="Open in the system's browser" title="Open in the system's browser" disabled={!url.trim()} onclick={() => openOutside(shown || url)}><Icon name="link" size={13} /></button>
  </form>
  {#if shown}
    {#key shown}
      <iframe bind:this={frame} src={shown} title="Page" sandbox="allow-scripts allow-same-origin allow-forms allow-popups allow-downloads" referrerpolicy="no-referrer"></iframe>
    {/key}
    <p class="note faint">A blank page here usually means the site refuses to be embedded: open it outside with the link button.</p>
  {:else}
    <Empty icon="link" title="No page open">Type an address above. Local servers show here (a dev server, a proxy's page, Grafana); most public sites only open outside.</Empty>
  {/if}
</div>

<style>
  .browser-tool {
    display: flex;
    flex-direction: column;
    height: 100%;
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 8px;
    border-bottom: 1px solid var(--line);
  }
  .bar input {
    flex: 1;
    min-width: 0;
    height: 28px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg);
    font-family: var(--font-mono);
    font-size: 12px;
  }
  .b {
    display: grid;
    place-items: center;
    width: 28px;
    height: 28px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-2);
  }
  .b:hover:not(:disabled) {
    background: var(--hover);
    color: var(--text);
  }
  iframe {
    flex: 1;
    width: 100%;
    border: 0;
    background: white;
  }
  .note {
    margin: 0;
    padding: 4px 10px;
    font-size: var(--text-xs);
    border-top: 1px solid var(--line);
  }
</style>
