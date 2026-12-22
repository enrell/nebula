<script lang="ts">
  // A sound, played where it is: play, where it is in it, how long it is
  import Icon from '../Icon.svelte';
  let { src, name, autoplay = false }: { src: string; name: string; autoplay?: boolean } = $props();
  let paused = $state(true);
  let at = $state(0);
  let length = $state(0);
  let el: HTMLAudioElement | undefined = $state();
  const total = $derived(Number.isFinite(length) ? length : 0);
  const clock = (s: number) => `${Math.floor(s / 60)}:${String(Math.floor(s % 60)).padStart(2, '0')}`;
  // from the end it starts over, as every player does
  const toggle = () => void (el && (el.paused ? el.play().catch(() => {}) : el.pause()));
</script>

<span class="player">
  <audio bind:this={el} {src} {autoplay} preload="metadata" bind:paused bind:currentTime={at} bind:duration={length}></audio>
  <button onclick={toggle} aria-label="{paused ? 'Play' : 'Pause'} {name}">
    {#if paused}<Icon name="play" size={13} />{:else}<svg width="13" height="13" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M7 5h3.5v14H7zM13.5 5H17v14h-3.5z" /></svg>{/if}
  </button>
  <input type="range" min="0" max={total || 1} step="0.01" value={at} disabled={!total} style="--p: {total ? (at / total) * 100 : 0}%" aria-label="Where it is in {name}" aria-valuetext="{clock(at)} of {clock(Math.ceil(total))}" oninput={(e) => (at = Number(e.currentTarget.value))} />
  <span class="time mono faint">{clock(at)} / {clock(Math.ceil(total))}</span>
</span>

<style>
  .player {
    display: flex;
    flex: 1 1 200px;
    align-items: center;
    gap: 10px;
    min-width: 0;
  }
  button {
    display: grid;
    place-items: center;
    flex: none;
    width: 28px;
    height: 28px;
    border: 0;
    border-radius: 50%;
    background: var(--text);
    color: var(--bg);
    transition: transform var(--dur-1) var(--ease);
  }
  button:active {
    transform: scale(0.94);
  }
  button:focus-visible {
    border-radius: 50%;
  }
  input {
    appearance: none;
    flex: 1;
    min-width: 40px;
    height: 20px;
    margin: 0;
    background: linear-gradient(90deg, var(--text-2) var(--p), var(--line-3) var(--p)) center / 100% 3px no-repeat;
  }
  input::-webkit-slider-thumb {
    appearance: none;
    width: 10px;
    height: 10px;
    border-radius: 50%;
    background: var(--text);
  }
  .time {
    flex: none;
    font-size: var(--text-xs);
    font-variant-numeric: tabular-nums;
  }
</style>
