<script lang="ts">
  // What the agent asks with options to choose from: one question at a time, by click or by number, with room for an
  // answer of one's own. Closing it tells the agent nobody answered.
  import { fly } from '../../lib/motion';
  import { cubicOut } from 'svelte/easing';
  import { untrack } from 'svelte';
  import { app } from '../../lib/app.svelte';
  import { elsewhere } from '../../lib/keys';
  import { openOutside } from '../../lib/open';
  import type { Agent, Permission, Question } from '../../lib/types';
  import Button from '../../components/Button.svelte';
  import Icon from '../../components/Icon.svelte';

  let { agent, permission }: { agent: Agent; permission: Permission } = $props();
  const questions = $derived(permission.questions ?? []);
  let busy = $state(false);
  // the card is made for one request, and a new request gets a new card (Session keys it); what was chosen in it stays
  // while another agent is looked at
  const id = untrack(() => permission.id);
  untrack(() => (app.answers[id] ??= { at: 0, chosen: questions.map(() => []), own: questions.map(() => '') }));
  const a = app.answers[id];
  const q = $derived(questions[a.at] as Question | undefined);
  const last = $derived(a.at === questions.length - 1);
  const answered = (i: number) => !!a.chosen[i]?.length || !!a.own[i]?.trim() || !!questions[i]?.url;

  function toggle(label: string) {
    if (!q) return;
    if (q.multiSelect) a.chosen[a.at] = a.chosen[a.at].includes(label) ? a.chosen[a.at].filter((x) => x !== label) : [...a.chosen[a.at], label];
    else {
      a.chosen[a.at] = [label];
      a.own[a.at] = '';
      // one question with one answer: choosing is answering
      if (questions.length === 1) void send();
      else if (!last) a.at++;
    }
  }

  async function send() {
    if (busy || !questions.every((_, i) => answered(i))) return;
    busy = true;
    const answers: Record<string, unknown> = {};
    questions.forEach((x, i) => {
      const words = [...a.chosen[i], ...(a.own[i].trim() ? [a.own[i].trim()] : [])];
      if (!permission.form) answers[x.question] = words.join(', ');
      else if (!x.url) {
        const values = [...a.chosen[i].map((l) => x.options.find((o) => o.label === l)?.value ?? l), ...(a.own[i].trim() ? [a.own[i].trim()] : [])];
        answers[x.key!] = x.multiSelect ? values : x.type === 'number' || x.type === 'integer' ? Number(values[0]) : values[0];
      }
    });
    await app.run('agent.permission', { session: agent.session, request: permission.id, decision: 'once', answers });
    busy = false;
  }
  async function close() {
    busy = true;
    await app.run('agent.permission', { session: agent.session, request: permission.id, decision: 'reject' });
    busy = false;
  }
  function key(e: KeyboardEvent) {
    if (busy || !q || elsewhere(e)) return;
    const n = Number(e.key);
    if (n >= 1 && n <= q.options.length) (e.preventDefault(), toggle(q.options[n - 1].label));
    else if (e.key === 'Enter' && answered(a.at) && !(e.target instanceof HTMLButtonElement)) (e.preventDefault(), last ? send() : a.at++);
  }
</script>

<svelte:window onkeydown={key} />

{#if q}
  <div class="ask" data-act role="group" aria-label="{agent.name} asks" transition:fly={{ y: 10, duration: 200, easing: cubicOut }}>
    <div class="head">
      <span class="who"><strong>{agent.name}</strong> asks</span>
      {#if questions.length > 1}
        <span class="steps">{#each questions as x, i (i)}<button class:on={i === a.at} class:done={answered(i)} aria-label="Question {i + 1}{x.header ? `: ${x.header}` : ''}" title={x.header || x.question} onclick={() => (a.at = i)}></button>{/each}</span>
      {/if}
      <button class="x" aria-label="Close without answering" title="Close without answering: the agent is told" disabled={busy} onclick={close}><Icon name="x" size={14} /></button>
    </div>
    {#key a.at}
      <div class="body" in:fly={{ x: 8, duration: 160, easing: cubicOut }}>
        <p class="q selectable">{q.question}</p>
        {#if q.description}<p class="faint d">{q.description}</p>{/if}
        {#if q.url}
          <Button size="sm" icon="link" onclick={() => openOutside(q.url!)}>Open the page it needs</Button>
        {/if}
        <div class="opts" role={q.multiSelect ? 'group' : 'radiogroup'} aria-label={q.question}>
          {#each q.options as o, i (o.label)}
            {@const on = a.chosen[a.at].includes(o.label)}
            <button role={q.multiSelect ? 'checkbox' : 'radio'} aria-checked={on} class:on disabled={busy} onclick={() => toggle(o.label)}>
              <kbd>{i + 1}</kbd>
              <span class="ot"><span class="ol">{o.label}</span>{#if o.description}<span class="od">{o.description}</span>{/if}</span>
              {#if on}<Icon name="check" size={14} />{/if}
            </button>
          {/each}
        </div>
        {#if q.custom !== false && !q.url}
          <input bind:value={a.own[a.at]} placeholder={q.options.length ? 'Or an answer of your own' : 'Your answer'} aria-label="An answer of your own" oninput={() => a.own[a.at] && !q.multiSelect && (a.chosen[a.at] = [])} onkeydown={(e) => e.key === 'Enter' && !e.isComposing && answered(a.at) && (e.preventDefault(), last ? send() : a.at++)} />
        {/if}
      </div>
    {/key}
    {#if questions.length > 1 || q.multiSelect || a.own[a.at]?.trim() || q.url}
      <div class="foot">
        {#if a.at > 0}<Button size="sm" variant="ghost" onclick={() => a.at--}>Back</Button>{/if}
        {#if last}<Button size="sm" variant="primary" disabled={busy || !questions.every((_, i) => answered(i))} onclick={send}>Answer</Button>
        {:else}<Button size="sm" disabled={!answered(a.at)} onclick={() => a.at++}>Next</Button>{/if}
      </div>
    {/if}
  </div>
{/if}

<style>
  .ask {
    max-width: 768px;
    width: calc(100% - 24px);
    margin: 0 auto 8px;
    padding: 12px 14px;
    border-radius: var(--radius-lg);
    background: var(--bg-2);
    box-shadow: inset 0 0 0 1px var(--line-3);
  }
  .head {
    display: flex;
    align-items: center;
    gap: 10px;
    color: var(--needs);
    font-size: var(--text-sm);
  }
  .who {
    flex: 1;
  }
  .who strong {
    font-weight: 500;
  }
  .steps {
    display: flex;
    gap: 5px;
  }
  .steps button {
    width: 18px;
    height: 4px;
    padding: 0;
    border: 0;
    border-radius: 2px;
    background: var(--bg-4);
    transition: background var(--dur-1) var(--ease);
  }
  .steps button.done {
    background: var(--text-3);
  }
  .steps button.on {
    background: var(--needs);
  }
  .x {
    display: grid;
    place-items: center;
    width: 24px;
    height: 24px;
    margin-right: -4px;
    border: 0;
    border-radius: var(--radius);
    background: transparent;
    color: var(--text-3);
  }
  .x:hover {
    background: var(--hover);
    color: var(--text);
  }
  .q {
    margin: 4px 0 10px;
    font-weight: 500;
    line-height: 1.45;
  }
  .d {
    margin: -6px 0 10px;
    font-size: var(--text-sm);
  }
  .opts {
    display: flex;
    flex-direction: column;
    gap: 4px;
    max-height: 40vh;
    overflow-y: auto;
  }
  .opts button {
    display: flex;
    align-items: center;
    gap: 10px;
    padding: 8px 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    color: var(--text);
    text-align: left;
    transition: background var(--dur-1) var(--ease), border-color var(--dur-1) var(--ease);
  }
  .opts button:hover:not(:disabled) {
    background: var(--hover);
    border-color: var(--line-3);
  }
  .opts button.on {
    border-color: var(--accent);
    background: var(--accent-bg);
  }
  .ot {
    flex: 1;
    display: flex;
    flex-direction: column;
    gap: 1px;
    min-width: 0;
  }
  .od {
    color: var(--text-3);
    font-size: var(--text-sm);
    line-height: 1.4;
  }
  input {
    width: 100%;
    height: 32px;
    margin-top: 6px;
    padding: 0 10px;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: transparent;
    outline: none;
  }
  input:focus {
    border-color: var(--line-3);
  }
  .foot {
    display: flex;
    justify-content: flex-end;
    gap: 6px;
    margin-top: 10px;
  }
</style>
