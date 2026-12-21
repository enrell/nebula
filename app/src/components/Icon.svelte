<script lang="ts" module>
  // Stroke icons on a 24 px grid (in the manner of Lucide), drawn at the size asked
  const P: Record<string, string> = {
    plus: 'M12 5v14M5 12h14',
    search: 'M11 4a7 7 0 1 0 0 14 7 7 0 0 0 0-14zM20 20l-4-4',
    settings: 'M12 9a3 3 0 1 0 0 6 3 3 0 0 0 0-6zM19.4 15a1.6 1.6 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.6 1.6 0 0 0-1.8-.3 1.6 1.6 0 0 0-1 1.5V21a2 2 0 1 1-4 0v-.1a1.6 1.6 0 0 0-1-1.5 1.6 1.6 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1a1.6 1.6 0 0 0 .3-1.8 1.6 1.6 0 0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.6 1.6 0 0 0 1.5-1 1.6 1.6 0 0 0-.3-1.8l-.1-.1a2 2 0 1 1 2.8-2.8l.1.1a1.6 1.6 0 0 0 1.8.3H9a1.6 1.6 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.6 1.6 0 0 0 1 1.5 1.6 1.6 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 2.8l-.1.1a1.6 1.6 0 0 0-.3 1.8V9a1.6 1.6 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1a1.6 1.6 0 0 0-1.5 1z',
    folder: 'M4 6.5A1.5 1.5 0 0 1 5.5 5H9l2 2h7.5A1.5 1.5 0 0 1 20 8.5v9a1.5 1.5 0 0 1-1.5 1.5h-13A1.5 1.5 0 0 1 4 17.5z',
    play: 'M8 5.5v13l10-6.5z',
    stop: 'M7 7h10v10H7z',
    x: 'M6 6l12 12M18 6L6 18',
    check: 'M5 12.5l4.5 4.5L19 7.5',
    'chevron-right': 'M9.5 6l6 6-6 6',
    'chevron-down': 'M6 9.5l6 6 6-6',
    sparkle: 'M12 3.5l1.9 5.2 5.1 1.8-5.1 1.9L12 17.6l-1.9-5.2L5 10.5l5.1-1.8zM18.5 15.5l.8 2 2 .8-2 .8-.8 2-.8-2-2-.8 2-.8z',
    link: 'M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1.1 1.1M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 1 0 5.7 5.7l1.1-1.1',
    book: 'M5 5.5A1.5 1.5 0 0 1 6.5 4H19v13H6.5A1.5 1.5 0 0 0 5 18.5zM5 18.5A1.5 1.5 0 0 0 6.5 20H19',
    database: 'M12 4c4 0 7 1.3 7 3s-3 3-7 3-7-1.3-7-3 3-3 7-3zM5 7v5c0 1.7 3 3 7 3s7-1.3 7-3V7M5 12v5c0 1.7 3 3 7 3s7-1.3 7-3v-5',
    clock: 'M12 4a8 8 0 1 0 0 16 8 8 0 0 0 0-16zM12 8v4l2.5 2.5',
    alert: 'M12 4.5l8.5 15h-17zM12 10v4M12 17h.01',
    eye: 'M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12zM12 9.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5z',
    'eye-off': 'M4 4l16 16M10.6 6A9.7 9.7 0 0 1 12 5.5c6 0 9.5 6.5 9.5 6.5a17 17 0 0 1-2.6 3.4M6.6 7.6A16.6 16.6 0 0 0 2.5 12S6 18.5 12 18.5a9.5 9.5 0 0 0 4.3-1M10.2 10.2a2.5 2.5 0 0 0 3.6 3.6',
    copy: 'M9 9h10v10H9zM5 15V5h10',
    send: 'M12 19V5M6 11l6-6 6 6',
    terminal: 'M5 7l5 5-5 5M12 17h7',
    file: 'M7 3.5h6.5L18 8v12.5H7zM13 3.5V8h5',
    diff: 'M7 4v10M3 9h8M17 4v16M13 16h8',
    refresh: 'M20 11.5A8 8 0 0 0 6 6.3L4 8.5M4 4v4.5h4.5M4 12.5a8 8 0 0 0 14 5.2l2-2.2M20 20v-4.5h-4.5',
    archive: 'M4 5h16v4H4zM5.5 9v10h13V9M10 13h4',
    more: 'M6 12h.01M12 12h.01M18 12h.01',
    bolt: 'M13 3L5.5 13.5H12L11 21l7.5-10.5H12z',
    activity: 'M3 12h4l3-8 4 16 3-8h4',
    route: 'M6 19a2 2 0 1 0 0-4 2 2 0 0 0 0 4zM18 9a2 2 0 1 0 0-4 2 2 0 0 0 0 4zM6 15V9a4 4 0 0 1 4-4h4M18 9v6a4 4 0 0 1-4 4h-4',
    key: 'M15 4a5 5 0 1 0 0 10 5 5 0 0 0 0-10zM11.5 12.5L4 20M7 17l2 2M8.5 15.5l2 2',
    hash: 'M9.5 4 7.5 20M16.5 4l-2 16M4.5 9h15M3.5 15h15',
    shield: 'M12 3.5l7 3v5c0 4.4-3 7.6-7 9-4-1.4-7-4.6-7-9v-5z',
    lock: 'M7 11V8a5 5 0 0 1 10 0v3M5.5 11h13v9h-13z',
    beaker: 'M9 4h6M10 4v6L5 19a1 1 0 0 0 .9 1.5h12.2A1 1 0 0 0 19 19l-5-9V4',
    chart: 'M4 20V4M4 20h16M8 16l3.5-4 3 2.5L19 9',
    note: 'M6 4h12v16H6zM9 9h6M9 13h6M9 17h3',
    send2: 'M5 12l14-7-5 14-2.5-5.5z',
    arrow: 'M5 12h14M13 6l6 6-6 6',
    dot: 'M12 10.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3z',
    request: 'M4 7h16M4 12h10M4 17h13',
    pencil: 'M15.5 5.5l3 3L8 19H5v-3zM13.5 7.5l3 3',
    trash: 'M5 7h14M10 7V5h4v2M7 7l1 13h8l1-13',
    sidebar: 'M4 5h16v14H4zM9.5 5v14',
    command: 'M9 6a3 3 0 1 0-3 3h12a3 3 0 1 0-3-3v12a3 3 0 1 0 3-3H6a3 3 0 1 0 3 3z',
  };
</script>

<script lang="ts">
  let { name, size = 16, stroke = 1.75, class: cls = '' }: { name: string; size?: number; stroke?: number; class?: string } = $props();
</script>

<svg
  class="icon {cls}"
  width={size}
  height={size}
  viewBox="0 0 24 24"
  fill="none"
  stroke="currentColor"
  stroke-width={stroke}
  stroke-linecap="round"
  stroke-linejoin="round"
  aria-hidden="true"
>
  <path d={P[name] ?? P.dot} />
</svg>

<style>
  .icon {
    flex: none;
    display: block;
  }
</style>
