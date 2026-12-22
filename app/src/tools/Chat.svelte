<script lang="ts">
  // A side chat about the agent in view: questions to a separate opencode session, each with the agent's current
  // context (goal, summary, attempts, last answer), so the agent itself is left alone
  import { app } from '../lib/app.svelte';
  import Empty from '../components/Empty.svelte';
  import Icon from '../components/Icon.svelte';
  import { Follow } from '../lib/follow.svelte';
  import TimelineItem from '../screens/agents/TimelineItem.svelte';

  const agent = $derived(app.agent);
  let side = $state<string | null>(null);
  // the agent itself is a new object at each step of its work: only another agent is another chat
  const on = $derived(app.agent?.session);
  const text = $derived(app.drafts[`side ${on}`] ?? '');
  const follow = new Follow();
  const items = $derived(side ? (app.timelines[side] ?? []) : []);
  const busy = $derived(side ? app.ws?.agents.find((a) => a.session === agent?.session) && items.at(-1)?.streaming : false);

  $effect(() => {
    const a = on;
    side = null;
    if (!a) return;
    void (async () => {
      const r = await app.run<{ session: string }>('chat.open', { session: a });
      if (r && on === a) {
        side = r.session;
        void app.loadTimeline(r.session, true);
      }
    })();
  });
  $effect(() => {
    if (side) follow.jump();
  });
  async function send() {
    const t = text.trim();
    if (!t || !side || !agent) return;
    const key = `side ${on}`;
    app.drafts[key] = '';
    if ((await app.run('agent.prompt', { session: side, text: t, share: [agent.session] })) === null) app.drafts[key] = t;
  }
</script>

<div class="chat">
  <div class="body scroll selectable" use:follow.attach><div class="in" class:none={!items.length}>
    {#if agent && !side}
      <Empty icon="chat" title="Opening a side chat…" />
    {:else if agent}
      {#each items.filter((i) => i.kind !== 'context') as item (item.id)}
        <TimelineItem {item} color={agent.color} />
      {:else}
        <Empty icon="chat" title="Ask about {agent.name}">What it tried, why, what is left. Each question takes its current context, and it is not interrupted.</Empty>
      {/each}
    {/if}
  </div></div>
  <form data-act class="box" onsubmit={(e) => (e.preventDefault(), send())}>
    <label class="visually-hidden" for="side-chat">Ask about {agent?.name ?? 'the agent'}</label>
    <textarea id="side-chat" rows="1" bind:value={() => text, (v) => (app.drafts[`side ${on}`] = v)} disabled={!side} placeholder="Ask about {agent?.name ?? 'the agent'}" onkeydown={(e) => e.key === 'Enter' && !e.shiftKey && (e.preventDefault(), send())}></textarea>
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
  .in.none {
    height: 100%;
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
    background: var(--off);
    color: var(--text-3);
  }
</style>
