<script lang="ts">
  // A side chat about the agent in view: questions to a separate opencode session, each with the agent's current
  // context (goal, summary, attempts, last answer), so the agent itself is left alone
  import { app } from '../lib/app.svelte';
  import Icon from '../components/Icon.svelte';
  import TimelineItem from '../screens/agents/TimelineItem.svelte';

  const agent = $derived(app.agent);
  let side = $state<string | null>(null);
  let text = $state('');
  let scroller: HTMLDivElement | undefined = $state();
  const items = $derived(side ? (app.timelines[side] ?? []) : []);
  const busy = $derived(side ? app.ws?.agents.find((a) => a.session === agent?.session) && items.at(-1)?.streaming : false);

  $effect(() => {
    const a = agent?.session;
    side = null;
    if (!a) return;
    void (async () => {
      const r = await app.run<{ session: string }>('chat.open', { session: a });
      if (r && agent?.session === a) {
        side = r.session;
        void app.loadTimeline(r.session, true);
      }
    })();
  });
  $effect(() => {
    void items.length;
    queueMicrotask(() => scroller?.scrollTo({ top: scroller.scrollHeight }));
  });
  async function send() {
    const t = text.trim();
    if (!t || !side || !agent) return;
    text = '';
    if ((await app.run('agent.prompt', { session: side, text: t, share: [agent.session] })) === null) text = t;
  }
</script>

<div class="chat">
  <div class="body scroll selectable" bind:this={scroller}>
    {#if !agent}
      <p class="faint pad">Open an agent to ask about it here.</p>
    {:else if !side}
      <p class="faint pad">Opening a side chat about {agent.name}…</p>
    {:else}
      {#each items.filter((i) => i.kind !== 'context') as item (item.id)}
        <TimelineItem {item} color={agent.color} />
      {:else}
        <p class="faint pad">Ask about {agent.name}'s work: what it tried, why, what is left. Each question takes its current context; {agent.name} is left alone.</p>
      {/each}
    {/if}
  </div>
  <form class="box" onsubmit={(e) => (e.preventDefault(), send())}>
    <label class="visually-hidden" for="side-chat">Ask about {agent?.name ?? 'the agent'}</label>
    <textarea id="side-chat" rows="1" bind:value={text} disabled={!side} placeholder="Ask about {agent?.name ?? 'the agent'}" onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && (e.preventDefault(), send())}></textarea>
    <button class="send" type="submit" aria-label="Ask" disabled={!text.trim() || !side || !!busy}><Icon name="arrow" size={13} /></button>
  </form>
</div>

<style>
  .chat {
    display: flex;
    flex-direction: column;
    height: 100%;
  }
  .body {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    padding: 12px 18px;
  }
  .pad {
    padding: 16px 4px;
    font-size: var(--text-sm);
  }
  .box {
    display: flex;
    align-items: flex-end;
    gap: 8px;
    margin: 0 12px 12px;
    padding: 8px 8px 8px 12px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-2);
  }
  .box:focus-within {
    border-color: var(--line-3);
  }
  textarea {
    flex: 1;
    min-height: 24px;
    max-height: 160px;
    border: 0;
    outline: none;
    resize: none;
    background: transparent;
    color: var(--text);
    font: inherit;
    field-sizing: content;
  }
  textarea:focus-visible {
    box-shadow: none;
  }
  .send {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    border: 0;
    border-radius: var(--radius-sm);
    background: var(--text);
    color: var(--bg);
    transform: rotate(-90deg);
  }
  .send:disabled {
    background: var(--bg-4);
    color: var(--text-3);
  }
</style>
