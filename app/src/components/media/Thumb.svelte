<script lang="ts">
  // An image of a message as a small square: a click opens it over the window. One with a comment carries a mark.
  import Icon from '../Icon.svelte';
  let { src, name, comment = '', size = 64, onopen, onremove }: { src: string; name: string; comment?: string; size?: number; onopen: () => void; onremove?: () => void } = $props();
</script>

<span class="thumb" style:--size="{size}px">
  <button class="see" onclick={onopen} aria-label="Open {name}" title={comment ? `${name}\n${comment}` : name}><img src={src} alt="" draggable="false" /></button>
  {#if comment}<span class="said" aria-hidden="true"><Icon name="chat" size={11} /></span>{/if}
  {#if onremove}<button class="rm" onclick={onremove} aria-label="Remove {name}" title="Remove"><Icon name="x" size={11} stroke={2.2} /></button>{/if}
</span>

<style>
  .thumb {
    position: relative;
    display: block;
    flex: none;
    width: var(--size);
    height: var(--size);
  }
  .see {
    display: block;
    width: 100%;
    height: 100%;
    padding: 0;
    overflow: hidden;
    border: 1px solid var(--line-2);
    border-radius: var(--radius);
    background: var(--bg-3);
    cursor: zoom-in;
    transition: border-color var(--dur-1) var(--ease);
  }
  .see:hover {
    border-color: var(--line-3);
  }
  img {
    display: block;
    width: 100%;
    height: 100%;
    object-fit: cover;
  }
  .said {
    position: absolute;
    left: 4px;
    bottom: 4px;
    display: grid;
    place-items: center;
    width: 18px;
    height: 18px;
    border-radius: var(--radius-sm);
    background: rgb(0 0 0 / 0.72);
    color: #fff;
    pointer-events: none;
  }
  .rm {
    position: absolute;
    top: -7px;
    right: -7px;
    display: grid;
    place-items: center;
    width: 20px;
    height: 20px;
    padding: 0;
    border: 1px solid var(--line-2);
    border-radius: 50%;
    background: var(--bg-2);
    color: var(--text-2);
    opacity: 0;
    transition: opacity var(--dur-1) var(--ease);
  }
  /* a target of 24px around the small circle */
  .rm::after {
    content: '';
    position: absolute;
    inset: -3px;
  }
  .thumb:hover .rm,
  .thumb:focus-within .rm {
    opacity: 1;
  }
  .rm:hover {
    color: var(--text);
    background: var(--bg-4);
  }
  @media (hover: none) {
    .rm {
      opacity: 1;
    }
  }
</style>
