// The UI's state: the core's snapshot, kept current from its events, plus what only the UI knows (the screen, the
// agent in view, open dialogs). Components read it and call its actions; nothing else talks to the core.

import { api, inTauri, useRemote } from './api';
import { notifyWaiting, setTitle } from './attention';
import type { Agent, Change, CoreEvent, DiffFile, Entry, Item, Settings, Snapshot, Workspace } from './types';

export type View = 'agents' | 'case' | 'requests' | 'tests' | 'review';

export const VIEWS: { id: View; label: string; key: string }[] = [
  { id: 'agents', label: 'Agents', key: '1' },
  { id: 'case', label: 'Case', key: '2' },
  { id: 'requests', label: 'Requests', key: '3' },
  { id: 'tests', label: 'Tests', key: '4' },
  { id: 'review', label: 'Review', key: '5' },
];

export interface Toast {
  id: number;
  level: 'info' | 'ok' | 'warn' | 'error';
  text: string;
  /** one button beside the text: Open, Undo */
  action?: { label: string; run: () => void };
}

export interface Composer {
  text: string;
  /** sessions whose context goes with the next message */
  share: string[];
  catalog: boolean;
}

const EMPTY_COMPOSER: Composer = { text: '', share: [], catalog: false };

class AppState {
  snap = $state<Snapshot | null>(null);
  connected = $state(false);
  loading = $state(true);
  view = $state<View>('agents');
  selected = $state<string | null>(null);
  timelines = $state<Record<string, Item[]>>({});
  timelineLoading = $state<Record<string, boolean>>({});
  serverError = $state<string | null>(null);
  toasts = $state<Toast[]>([]);
  palette = $state(false);
  newAgent = $state(false);
  /** what the New agent dialog opens with (a template from the empty screen) */
  newAgentPreset = $state<{ name: string; goal: string; skills?: string[] } | null>(null);
  settingsOpen = $state(false);
  composers = $state<Record<string, Composer>>({});
  diffs = $state<Record<string, DiffFile[]>>({});
  /** the machine the workspace is on, when it is not this one (over SSH) */
  remote = $state<string | null>(null);
  connecting = $state<string | null>(null);
  /** hosts connected to before, most recent first (kept in this window's storage) */
  remoteHosts = $state<string[]>([]);
  /** the agent whose message box takes the focus when it shows (a new agent: type its task) */
  focusComposer = $state<string | null>(null);
  /** a playbook to show in the right panel's preview (from the command palette), before it starts */
  playbookPreview = $state<string | null>(null);
  /** the entry the Case screen highlights after a jump from elsewhere */
  focusEntry = $state<string | null>(null);
  /** when the examiner last saw each agent's summary (kept in this browser, per workspace) */
  seenSummary = $state<Record<string, number>>({});
  private toastSeq = 0;
  private started = false;

  get ws(): Workspace | null {
    return this.snap?.workspace ?? null;
  }

  get settings(): Settings | null {
    return this.snap?.settings ?? null;
  }

  get agents(): Agent[] {
    return [...(this.ws?.agents ?? [])].sort((a, b) => a.letter.localeCompare(b.letter));
  }

  get agent(): Agent | null {
    return this.ws?.agents.find((a) => a.session === this.selected) ?? null;
  }

  agentBy(session: string): Agent | undefined {
    return this.ws?.agents.find((a) => a.session === session);
  }

  agentByLetter(letter: string): Agent | undefined {
    return this.ws?.agents.find((a) => a.letter === letter);
  }

  /** the draft of a message to an agent; made by ensureComposer, outside any derivation */
  composer(session: string): Composer {
    return this.composers[session] ?? EMPTY_COMPOSER;
  }

  ensureComposer(session: string) {
    this.composers[session] ??= { text: '', share: [], catalog: false };
  }

  /** Case entries (requests have their own screen) that changed since the examiner last looked */
  get unseen(): number {
    const ws = this.ws;
    if (!ws) return 0;
    return ws.catalog.filter((e) => e.kind !== 'request' && (ws.seen[`${e.kind}/${e.key}`] ?? 0) < e.revision).length;
  }

  isUnseen(e: Entry): boolean {
    return (this.ws?.seen[`${e.kind}/${e.key}`] ?? 0) < e.revision;
  }

  /** agents waiting for the examiner (a permission, a question) */
  get waiting(): Agent[] {
    return this.agents.filter((a) => a.activity.state === 'waiting');
  }

  async start() {
    if (this.started) return;
    this.started = true;
    api().listen((ev) => this.onEvent(ev));
    try {
      this.remoteHosts = JSON.parse(localStorage.getItem('nebula.remote.hosts') ?? '[]');
    } catch {
      this.remoteHosts = [];
    }
    if (inTauri()) {
      const { listen } = await import('@tauri-apps/api/event');
      // the connection to the other machine dropped (the network, its sleep, nebula-core ended there)
      await listen<{ host: string; error: string }>('remote', (e) => {
        if (this.remote !== e.payload.host) return;
        void this.leaveRemote();
        this.toast('error', `Disconnected from ${e.payload.host}: ${e.payload.error}`, { label: 'Reconnect', run: () => void this.connectRemote(e.payload.host) });
      });
    }
    await this.refresh();
    this.loading = false;
    setInterval(() => (this.connected = api().connected()), 1000);
  }

  async refresh() {
    try {
      const snap = await api().call<Snapshot>('app.snapshot');
      this.applySnapshot(snap);
      this.connected = true;
    } catch (e) {
      this.connected = false;
      this.toast('error', `nebula's core does not answer: ${(e as Error).message}`);
    }
  }

  private applySnapshot(snap: Snapshot) {
    const prev = this.snap?.workspace?.dir;
    this.snap = snap;
    this.applyTheme();
    const ws = snap.workspace;
    if (!ws) {
      this.selected = null;
      return;
    }
    if (prev !== ws.dir) {
      this.timelines = {};
      this.diffs = {};
      try {
        this.seenSummary = JSON.parse(localStorage.getItem(`nebula.seen.${this.remote ? `${this.remote}:` : ''}${ws.dir}`) ?? '{}');
      } catch {
        this.seenSummary = {};
      }
    }
    if (!this.selected || !ws.agents.some((a) => a.session === this.selected)) {
      this.selected = this.agents[0]?.session ?? null;
    }
    if (this.selected) void this.loadTimeline(this.selected);
  }

  applyTheme() {
    const t = this.settings?.theme ?? 'dark';
    const dark = t === 'system' ? matchMedia('(prefers-color-scheme: dark)').matches : t === 'dark';
    document.documentElement.dataset.theme = dark ? 'dark' : 'light';
  }

  onEvent(ev: CoreEvent) {
    const ws = this.snap?.workspace;
    switch (ev.type) {
      case 'agent': {
        if (!ws) return;
        const i = ws.agents.findIndex((a) => a.session === ev.agent.session);
        const was = i >= 0 ? ws.agents[i].activity : null;
        const now = ev.agent.activity;
        // it just started waiting (or asks something new): tell the examiner if they are elsewhere
        if (now.state === 'waiting' && (was?.state !== 'waiting' || was.permission?.id !== now.permission?.id)) {
          void notifyWaiting(ev.agent, () => this.select(ev.agent.session));
        }
        if (i >= 0) ws.agents[i] = ev.agent;
        else {
          ws.agents.push(ev.agent);
          this.timelines[ev.agent.session] ??= [];
        }
        break;
      }
      case 'agent.removed': {
        if (!ws) return;
        ws.agents = ws.agents.filter((a) => a.session !== ev.session);
        if (this.selected === ev.session) this.selected = this.agents[0]?.session ?? null;
        break;
      }
      case 'timeline':
        this.applyChanges(ev.session, ev.changes);
        break;
      case 'timeline.reset':
        delete this.timelines[ev.session];
        if (this.selected === ev.session) void this.loadTimeline(ev.session);
        break;
      case 'catalog':
        if (ws) {
          ws.catalog = ev.entries;
          ws.seen = ev.seen;
        }
        break;
      case 'server':
        if (ws) ws.server.status = ev.status;
        this.serverError = ev.error ?? null;
        if (ev.status === 'failed' && ev.error) this.toast('error', ev.error);
        break;
      case 'workspace':
      case 'lists':
        this.applySnapshot(ev.snapshot);
        break;
      case 'review':
        void this.loadDiff(ev.session);
        break;
      case 'toast':
        this.toast(ev.level, ev.text);
        break;
      case 'resync':
        void this.refresh();
        break;
    }
  }

  applyChanges(session: string, changes: Change[]) {
    const list = (this.timelines[session] ??= []);
    for (const c of changes) {
      if (c.op === 'append') {
        const it = list.findLast((x) => x.id === c.id);
        if (it) it.text = (it.text ?? '') + c.text;
      } else {
        const i = list.findLastIndex((x) => x.id === c.item.id);
        if (i >= 0) list[i] = c.item;
        else list.push(c.item);
      }
    }
  }

  async loadTimeline(session: string, force = false) {
    if (!force && (this.timelines[session] || this.timelineLoading[session])) return;
    this.timelineLoading[session] = true;
    try {
      const r = await api().call<{ items: Item[] }>('agent.timeline', { session });
      this.timelines[session] = r.items;
    } catch (e) {
      this.toast('error', (e as Error).message);
    } finally {
      this.timelineLoading[session] = false;
    }
  }

  async loadDiff(session: string) {
    try {
      const r = await api().call<{ files: DiffFile[] }>('agent.diff', { session });
      this.diffs[session] = r.files;
    } catch (e) {
      this.toast('error', (e as Error).message);
    }
  }

  /** the agent's summary changed since the examiner last had it open */
  hasNews(session: string): boolean {
    const a = this.agentBy(session);
    return !!a && !!a.summaryAt && a.summaryAt > (this.seenSummary[session] ?? 0) && this.selected !== session;
  }

  markSeen(session: string) {
    const a = this.agentBy(session);
    if (!a) return;
    this.seenSummary[session] = Math.max(Date.now(), a.summaryAt);
    try {
      localStorage.setItem(`nebula.seen.${this.remote ? `${this.remote}:` : ''}${this.ws?.dir}`, JSON.stringify(this.seenSummary));
    } catch {
      // private mode: the marks last as long as the window
    }
  }

  select(session: string) {
    if (this.selected) this.markSeen(this.selected);
    this.markSeen(session);
    this.selected = session;
    if (this.view !== 'agents') this.view = 'agents';
    void this.loadTimeline(session);
  }

  /** the agent in a position of the sidebar (Alt+1..8) */
  selectIndex(i: number) {
    const a = this.agents[i];
    if (a) this.select(a.session);
  }

  toast(level: Toast['level'], text: string, action?: Toast['action']) {
    const id = ++this.toastSeq;
    this.toasts.push({ id, level, text, action });
    if (this.toasts.length > 4) this.toasts.shift();
    setTimeout(() => this.dismiss(id), level === 'error' ? 9000 : action ? 7000 : 4500);
  }

  dismiss(id: number) {
    this.toasts = this.toasts.filter((t) => t.id !== id);
  }

  /** a call whose failure the examiner sees as a toast; resolves to null then */
  async run<T = unknown>(method: string, params: Record<string, unknown> = {}): Promise<T | null> {
    try {
      return await api().call<T>(method, params);
    } catch (e) {
      this.toast('error', (e as Error).message);
      return null;
    }
  }

  /** a workspace on another machine: nebula-core starts there over SSH, and this window becomes its UI */
  async connectRemote(host: string) {
    host = host.trim();
    if (!host || this.connecting) return;
    this.connecting = host;
    try {
      const { invoke } = await import('@tauri-apps/api/core');
      const r = await invoke<{ host: string; ws: string }>('remote_connect', { host });
      useRemote(r.ws);
      this.remote = r.host;
      this.remoteHosts = [r.host, ...this.remoteHosts.filter((h) => h !== r.host)].slice(0, 6);
      localStorage.setItem('nebula.remote.hosts', JSON.stringify(this.remoteHosts));
      this.timelines = {};
      this.diffs = {};
      await this.refresh();
      this.toast('ok', `Connected to ${r.host}`);
    } catch (e) {
      this.toast('error', String((e as Error)?.message ?? e));
    } finally {
      this.connecting = null;
    }
  }

  /** back to this machine's own nebula */
  async disconnectRemote() {
    const { invoke } = await import('@tauri-apps/api/core');
    await invoke('remote_disconnect').catch(() => {});
    await this.leaveRemote();
  }

  private async leaveRemote() {
    useRemote(null);
    this.remote = null;
    this.timelines = {};
    this.diffs = {};
    await this.refresh();
  }

  async openWorkspace(dir: string) {
    this.loading = true;
    const snap = await this.run<Snapshot>('workspace.open', { dir });
    if (snap) this.applySnapshot(snap);
    this.loading = false;
  }

  async send(session: string) {
    this.ensureComposer(session);
    const c = this.composers[session];
    const text = c.text.trim();
    if (!text) return;
    const params = { session, text, share: [...c.share], catalog: c.catalog };
    c.text = '';
    c.share = [];
    c.catalog = false;
    const r = await this.run('agent.prompt', params);
    if (r === null) c.text = text;
  }

  /** text composed elsewhere (a hunk, a request, another agent's answer) added to an agent's draft. The examiner stays
   *  where they are, so several questions can be collected before going to the agent; the toast opens it. */
  ask(session: string, text: string) {
    this.ensureComposer(session);
    const c = this.composers[session];
    c.text = c.text.trim() ? `${c.text.trimEnd()}\n\n${text}` : text;
    const a = this.agentBy(session);
    if (this.view === 'agents' && this.selected === session) return;
    this.toast('ok', `Added to ${a ? `${a.letter} · ${a.name}` : 'the agent'}'s draft`, { label: 'Open', run: () => this.select(session) });
  }

  /** the window's title follows how many agents wait */
  syncTitle() {
    const dir = this.ws?.dir;
    const name = dir ? dir.split(/[\\/]/).filter(Boolean).pop() : undefined;
    void setTitle(this.waiting.length, name && this.remote ? `${name} on ${this.remote}` : (name ?? (this.remote ? `on ${this.remote}` : undefined)));
  }

  /** the agents waiting for the examiner, in sidebar order: the next one after the agent in view */
  nextWaiting(): Agent | undefined {
    const w = this.waiting;
    if (!w.length) return undefined;
    const i = this.agents.findIndex((a) => a.session === this.selected);
    return w.find((a) => this.agents.indexOf(a) > i) ?? w[0];
  }

  /** a new agent at once, with no dialog: every skill is there for it to load, the first message is its task, and its
   *  model names it. A template gives it a name and goal up front. */
  async quickAgent(preset?: { name: string; goal: string; skills?: string[] }) {
    if ((this.ws?.agents.length ?? 0) >= 8) {
      this.toast('warn', '8 agents are open: archive one first');
      return;
    }
    const r = await this.run<{ session: string }>('agent.create', preset ? { name: preset.name, goal: preset.goal, skills: preset.skills ?? [] } : {});
    if (!r) return;
    this.focusComposer = r.session;
    this.select(r.session);
  }

  async loadSkill(session: string, id: string) {
    const a = this.agentBy(session);
    if ((await this.run('agent.skill', { session, skill: id })) === null) return;
    this.toast('ok', `Skill “${id}” loaded into ${a ? `${a.letter} · ${a.name}` : 'the agent'}`);
  }

  /** shows the next agent waiting for the examiner (Ctrl+J, the Agents tab's count) */
  jumpWaiting() {
    const a = this.nextWaiting();
    if (a) this.select(a.session);
    else this.view = 'agents';
  }

  async archive(session: string) {
    const a = this.agentBy(session);
    if (!a) return;
    if ((await this.run('agent.archive', { session })) === null) return;
    this.toast('info', `Archived ${a.letter} · ${a.name}`, { label: 'Undo', run: () => void this.run('agent.archive', { session, archived: false }) });
  }

  async saveSettings(next: Settings) {
    const snap = await this.run<Snapshot>('settings.set', { settings: next });
    if (snap) this.applySnapshot(snap);
  }
}

export const app = new AppState();
