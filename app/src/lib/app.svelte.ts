// The UI's state: the core's snapshot, kept current from its events, plus what only the UI knows (the screen, the
// agent in view, open dialogs). Components read it and call its actions; nothing else talks to the core.

import { called, failure } from './format';
import { endShell, place } from './shells';
import { api, inTauri, useRemote } from './api';
import { notify, notifyWaiting, setTitle } from './attention';
import { applyLook, lookOf, type Look } from './look';
import { MODE_INFO, modeInfo, type ModeInfo } from './modes';
import { draftOf } from './rewind';
import type { SentFile, Agent, Attachment, BackPlan, Change, Command, CoreEvent, DiffFile, Entry, Item, ModelRef, Settings, Snapshot, Sub, Workspace, Project, WorkMode, MediaFile } from './types';
import type { Place } from './media';

/** what the middle of the window shows */
export type View = 'agents' | 'board' | 'automations' | 'codereview';

/** what the right panel can hold, as tabs */
export type Tool = 'overview' | 'subagents' | 'case' | 'requests' | 'tests' | 'review' | 'gallery' | 'files' | 'terminal' | 'browser' | 'chat' | 'prs';

export const TOOLS: { id: Tool; label: string; icon: string; key?: string; hint: string }[] = [
  { id: 'overview', label: 'Overview', icon: 'request', key: 'Ctrl \\', hint: 'what you asked, what came of it, and the playbook' },
  { id: 'case', label: 'Case', icon: 'database', hint: 'the source of truth the agents keep' },
  { id: 'requests', label: 'Requests', icon: 'request', hint: 'the flow and every request recorded' },
  { id: 'tests', label: 'Tests', icon: 'beaker', hint: 'hypotheses and measurements' },
  { id: 'review', label: 'Review', icon: 'diff', hint: 'what the agents changed' },
  { id: 'subagents', label: 'Subagents', icon: 'sparkle', hint: 'what the agent launched' },
  { id: 'gallery', label: 'Gallery', icon: 'image', hint: 'images, videos, sounds and 3D models made here' },
  { id: 'files', label: 'Files', icon: 'file', key: 'Ctrl P', hint: "the workspace's files" },
  { id: 'terminal', label: 'Terminal', icon: 'terminal', key: 'Ctrl `', hint: 'a shell in the workspace' },
  { id: 'browser', label: 'Browser', icon: 'link', key: 'Ctrl Shift B', hint: 'a page beside the agent' },
  { id: 'chat', label: 'Side chat', icon: 'note', key: 'Ctrl Alt S', hint: 'ask about the session without touching it' },
  { id: 'prs', label: 'Pull requests', icon: 'diff', hint: "the repository's open pull and merge requests" },
];


export interface Panel {
  open: boolean;
  tabs: Tool[];
  active: Tool | 'launcher';
  expanded: boolean;
}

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
  /** files and images going with it */
  files: Attachment[];
}

const EMPTY_COMPOSER: Composer = { text: '', share: [], catalog: false, files: [] };

/** the whole window scaled: the webview's own zoom in the desktop app, CSS zoom in a browser */
async function applyZoom(z: number) {
  if (inTauri()) {
    try {
      const { getCurrentWebview } = await import('@tauri-apps/api/webview');
      await getCurrentWebview().setZoom(z);
      return;
    } catch {
      // an older webview without zoom: CSS does it
    }
  }
  document.documentElement.style.zoom = z === 1 ? '' : String(z);
}

/** the two sides of the window, and how wide each can be made */
export type Side = 'nav' | 'panel';
export const SIDES: Record<Side, { min: number; max: number }> = { nav: { min: 190, max: 440 }, panel: { min: 320, max: 1400 } };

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
  composers = $state<Record<string, Composer>>({});
  /** what is written and not sent yet elsewhere (a task's changes, a plan's, a side chat, …): it outlives its screen */
  drafts = $state<Record<string, string>>({});
  /** the answers chosen so far, by request */
  answers = $state<Record<string, { at: number; chosen: string[][]; own: string[] }>>({});
  diffs = $state<Record<string, DiffFile[]>>({});
  /** the machine the workspace is on, when it is not this one (over SSH) */
  remote = $state<string | null>(null);
  connecting = $state<string | null>(null);
  /** hosts connected to before, most recent first (kept in this window's storage) */
  remoteHosts = $state<string[]>([]);
  /** the right panel: its tabs, the one in front ('launcher' for the Tools page), and whether it covers the middle */
  private panels = $state(Object.fromEntries(MODE_INFO.map((m) => [m.id, { open: m.panel.open, tabs: [m.panel.tab], active: m.panel.tab, expanded: false }])) as unknown as Record<WorkMode, Panel>);

  get panel(): Panel {
    return this.panels[this.mode];
  }

  /** no room for the agent and the tools together (a small window, or one zoomed in): one at a time, the agent first */
  tight = $state(false);
  private over = $state(false);

  /** the tools are in view */
  get panelOpen(): boolean {
    return this.tight ? this.over : this.panel.open;
  }
  set panelOpen(v: boolean) {
    if (this.tight) this.over = v;
    else this.panel.open = v;
  }

  /** the widths the person gave the sides (null: their own), and whether the navigation shows; kept in this window */
  sides = $state<Record<Side, number | null>>({ nav: null, panel: null });
  navOpen = $state(true);
  /** an edge is being dragged */
  resizing = $state(false);
  widen(side: Side, to: number | null) {
    const { min, max } = SIDES[side];
    this.sides[side] = to === null ? null : Math.round(Math.min(max, Math.max(min, to)));
  }
  keepSides() {
    localStorage.setItem('nebula.sides', JSON.stringify({ ...this.sides, open: this.navOpen }));
  }
  toggleNav() {
    this.navOpen = !this.navOpen;
    this.keepSides();
  }

  /** the kind of work the window is set to: the workspace in view's, else the one chosen last */
  mode = $state<WorkMode>('investigation');
  /** the workspace last in view in each mode */
  private lastDir: Partial<Record<WorkMode, string>> = {};

  get info(): ModeInfo {
    return modeInfo(this.mode);
  }

  /** this mode's tools */
  get tools() {
    return TOOLS.filter((t) => this.info.tools.includes(t.id));
  }

  /** a tool's shortcut in this mode */
  keyOf(t: Tool): string | undefined {
    const i = this.info.keys.indexOf(t);
    return TOOLS.find((x) => x.id === t)?.key ?? (i > 0 ? `Ctrl ${i + 1}` : undefined);
  }

  /** what a folder is for: open, remembered, or listed since before there were modes */
  modeOf(dir: string): WorkMode | undefined {
    const s = this.settings;
    return this.projects.find((p) => p.dir === dir)?.mode ?? s?.folderModes?.[dir] ?? (s?.recent.includes(dir) ? 'investigation' : undefined);
  }

  private keepMode(m: WorkMode) {
    this.mode = m;
    localStorage.setItem('nebula.mode', m);
  }

  /** another kind of work: its last workspace comes into view, the others go on */
  async setMode(m: WorkMode) {
    this.settingsPage = false;
    this.view = 'agents';
    if (m === this.mode) return;
    this.keepMode(m);
    const there = this.projects.filter((p) => p.mode === m);
    const dir = (there.find((p) => p.dir === this.lastDir[m]) ?? there[0])?.dir;
    if (dir) await this.openWorkspace(dir);
    else if (m === 'general') await this.openGeneral();
    else {
      const snap = await this.run<Snapshot>('workspace.leave');
      if (snap && this.mode === m) this.applySnapshot(snap);
    }
  }

  /** the workspace of the conversations that are about no folder */
  async openGeneral() {
    if (this.ws?.dir === this.snap?.generalDir) return;
    this.loading = true;
    const snap = await this.run<Snapshot>('workspace.general');
    if (snap) this.applySnapshot(snap);
    this.loading = false;
  }

  /** a folder is for something else from now on */
  async useFor(dir: string, m: WorkMode) {
    const snap = await this.run<Snapshot>('workspace.mode', { dir, mode: m });
    if (!snap) return;
    this.applySnapshot(snap);
    this.toast('ok', `${dir.split(/[\\/]/).filter(Boolean).pop()} is now in ${modeInfo(m).label}`);
  }
  /** the board's task in view (null: the board itself) */
  boardTask = $state<number | null>(null);
  /** the board's new task box takes the focus */
  focusTask = $state(false);

  openTask(n: number | null) {
    this.settingsPage = false;
    this.boardTask = n;
    this.view = 'board';
  }

  /** a task of any open workspace: that one comes into view first */
  async openTaskOf(dir: string | undefined, n: number) {
    if (dir && dir !== this.ws?.dir) await this.openWorkspace(dir);
    this.openTask(n);
  }

  /** the conversation of one of a task's agents */
  async openTaskAgent(n: number, role: 'plan' | 'implement' | 'review') {
    const r = await this.run<{ session: string }>('board.agent', { number: n, role });
    if (r) this.select(r.session);
  }

  /** the full-window settings page */
  settingsPage = $state(false);
  /** the New investigation dialog */
  investigationOpen = $state(false);
  /** what the Files and Browser tools open next (from Recent) */
  fileToOpen = $state<string | null>(null);
  /** the image, video, sound or 3D model shown over the window, among the others it was beside */
  /** the message's image over the window: one of an agent's draft, or of a message already sent */
  picture = $state.raw<{ draft?: string; sent?: SentFile[]; index: number } | null>(null);
  viewing = $state.raw<{ files: MediaFile[]; index: number; place: Place } | null>(null);
  browserUrl = $state<string | null>(null);

  newInvestigation() {
    this.investigationOpen = true;
  }

  /** the Resume a session dialog, and the agent being moved to another folder */
  resumeOpen = $state(false);
  moving = $state<string | null>(null);
  /** a message about to be gone back to, and the files that go with it */
  rewinding = $state<{ session: string; item: Item; plan: BackPlan } | null>(null);
  /** the text a way back put in each draft, to take out if it is undone */
  private broughtBack: Record<string, string> = {};

  /** an opencode session made an agent here; `inFolder` opens that folder first and resumes it there */
  async resume(id: string, inFolder?: string) {
    if (inFolder && inFolder !== this.ws?.dir) {
      await this.openWorkspace(inFolder);
      if (this.ws?.dir !== inFolder) return false;
    }
    const r = await this.run<{ session: string }>('agent.adopt', { session: id });
    if (!r) return false;
    this.select(r.session);
    return true;
  }

  /** an agent taken to another folder: that folder becomes the workspace, the agent in it */
  async moveAgent(session: string, dir: string) {
    this.loading = true;
    const r = await this.run<{ session: string; dir: string }>('agent.move', { session, dir });
    this.loading = false;
    if (!r) return false;
    delete this.timelines[r.session]; // read again there: it says it moved
    const snap = await this.run<Snapshot>('app.snapshot');
    if (snap) this.applySnapshot(snap);
    this.select(r.session);
    const a = this.agents.find((x) => x.session === r.session);
    this.toast('ok', `${a ? `${called(a)}` : 'The agent'} now works in ${r.dir}`);
    return true;
  }

  openTool(t: Tool) {
    if (!this.panel.tabs.includes(t)) this.panel.tabs.push(t);
    this.panel.active = t;
    this.panelOpen = true;
  }

  /** a tool's tab in front, or the panel closed if it already was */
  toggleTool(t: Tool) {
    if (this.panelOpen && this.panel.active === t) this.panelOpen = false;
    else this.openTool(t);
  }

  closeTool(t: Tool) {
    const i = this.panel.tabs.indexOf(t);
    if (i < 0) return;
    this.panel.tabs.splice(i, 1);
    if (this.panel.active === t) this.panel.active = this.panel.tabs[Math.max(0, i - 1)] ?? 'launcher';
    if (t === 'terminal' && this.ws) endShell(place(this.ws.dir));
  }

  /** the subagent in view, inside the selected agent (null: the agent itself) */
  sub = $state<string | null>(null);
  /** bumped when the automations change, so their page reloads */
  automationsRev = $state(0);
  /** the connectors changed on an engine: their states are asked again */
  connectorsRev = $state(0);
  /** the section Settings opens at */
  settingsSection = $state('general');
  /** the Files tool's finder takes the focus (Ctrl+P) */
  focusFinder = $state(false);
  /** each open terminal's output: base64 data, or its end */
  termListeners = new Map<string, (data: string | null, exit: boolean) => void>();
  /** the start screen's task box takes the focus */
  focusHome = $state(false);
  /** the start screen opens its list of folders */
  pickFolder = $state(false);
  /** the agent whose message box takes the focus when it shows (a new agent: type its task) */
  focusComposer = $state<string | null>(null);
  /** a playbook to show in the right panel's preview (from the command palette), before it starts */
  playbookPreview = $state<string | null>(null);
  /** the entry the Case screen highlights after a jump from elsewhere */
  focusEntry = $state<string | null>(null);
  /** when the examiner last saw each agent's answer (kept in this browser, per workspace) */
  seenSummary = $state<Record<string, number>>({});
  private toastSeq = 0;
  private started = false;

  get ws(): Workspace | null {
    return this.snap?.workspace ?? null;
  }

  get settings(): Settings | null {
    return this.snap?.settings ?? null;
  }

  /** the open workspaces, each with its agents; those in view come from the workspace itself */
  get projects(): Project[] {
    const ws = this.ws;
    return (this.snap?.projects ?? []).map((p) => (ws && p.dir === ws.dir ? { ...p, server: ws.server, agents: ws.agents } : p));
  }

  /** the open workspace an agent (or one of its subagents) is in */
  projectOf(session: string): Project | undefined {
    return this.projects.find((p) => p.agents.some((a) => a.session === session || a.subagents?.some((s) => s.session === session)));
  }

  get agents(): Agent[] {
    // the board's agents after the person's own
    return [...(this.ws?.agents ?? [])].sort((a, b) => (a.task ?? 0) - (b.task ?? 0) || a.letter.localeCompare(b.letter));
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
    this.composers[session] ??= { text: '', share: [], catalog: false, files: [] };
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

  /** agents waiting for the examiner (a permission, a question), in every open workspace, as the sidebar lists them */
  get waiting(): Agent[] {
    return this.projects.flatMap((p) => [...p.agents].sort((a, b) => a.letter.localeCompare(b.letter))).filter((a) => a.activity.state === 'waiting');
  }

  /** the window's zoom (Ctrl +, Ctrl -, Ctrl 0), kept in this window's storage */
  zoom = $state(1);
  private zoomToast = 0;

  setZoom(z: number, quiet = false) {
    z = Math.round(Math.min(2.5, Math.max(0.5, z)) * 10) / 10;
    this.zoom = z;
    localStorage.setItem('nebula.zoom', String(z));
    void applyZoom(z);
    if (quiet) return;
    this.dismiss(this.zoomToast);
    this.toast('info', `Zoom ${Math.round(z * 100)}%${z === 1 ? '' : ' · Ctrl 0 resets it'}`);
    this.zoomToast = this.toastSeq;
  }

  async start() {
    if (this.started) return;
    this.started = true;
    api().listen((ev) => this.onEvent(ev));
    const z = Number(localStorage.getItem('nebula.zoom') ?? '1');
    if (z && z !== 1) this.setZoom(z, true);
    try {
      const s = JSON.parse(localStorage.getItem('nebula.sides') ?? '{}');
      for (const side of ['nav', 'panel'] as const) if (typeof s[side] === 'number') this.widen(side, s[side]);
      this.navOpen = s.open !== false;
    } catch {
      // their own widths, then
    }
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
    const kept = localStorage.getItem('nebula.mode') as WorkMode | null;
    if (kept && MODE_INFO.some((m) => m.id === kept)) this.mode = kept;
    await this.refresh();
    this.loading = false;
    // the start of every day after the first: the mode it was left in
    if (this.snap && !this.ws) {
      if (!kept && !this.snap.settings.recent.length) this.mode = 'code';
      if (this.mode === 'general') void this.openGeneral();
    }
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
    const was = this.snap?.workspace?.mode;
    this.snap = snap;
    this.applyTheme();
    const ws = snap.workspace;
    if (!ws) {
      this.selected = null;
      return;
    }
    if (prev !== ws.dir || was !== ws.mode) this.keepMode(ws.mode);
    this.lastDir[ws.mode] = ws.dir;
    if (this.view === 'board' && !modeInfo(ws.mode).board) this.view = 'agents';
    if (prev !== ws.dir) {
      this.boardTask = null;
      this.diffs = {};
      this.sub = null;
      this.askCommandsAgain();
      void this.loadCommands();
      try {
        this.seenSummary = JSON.parse(localStorage.getItem(`nebula.seen.${this.remote ? `${this.remote}:` : ''}${ws.dir}`) ?? '{}');
      } catch {
        this.seenSummary = {};
      }
    }
    // a workspace just opened shows its first agent; the start screen (nothing selected) stays as it is
    if (prev !== ws.dir || (this.selected && !ws.agents.some((a) => a.session === this.selected))) {
      const before = prev !== ws.dir ? this.lastSelected[ws.dir] : undefined;
      this.selected = this.agents.find((a) => a.session === before)?.session ?? this.agents.find((a) => !a.task)?.session ?? null;
    }
    if (this.selected) void this.loadTimeline(this.selected);
  }

  applyTheme() {
    const t = this.settings?.theme ?? 'dark';
    const dark = t === 'system' ? matchMedia('(prefers-color-scheme: dark)').matches : t === 'dark';
    document.documentElement.dataset.theme = dark ? 'dark' : 'light';
    applyLook(this.look, dark);
  }

  /** colors, fonts, sizes, density, diffs: the settings' appearance with nebula's own values filled in */
  get look(): Look {
    return lookOf(this.settings?.appearance);
  }

  async saveLook(patch: Partial<Look>) {
    if (!this.settings) return;
    await this.saveSettings({ ...$state.snapshot(this.settings), appearance: { ...this.look, ...patch } } as Settings);
  }

  /** the agent last looked at in each workspace: it is in view again when the workspace is */
  private lastSelected: Record<string, string> = {};

  /** an event of a workspace that is not in view: only its agents' states show */
  private onOther(ev: CoreEvent, p: Project) {
    if (ev.type === 'agent') {
      const i = p.agents.findIndex((a) => a.session === ev.agent.session);
      this.heed(i >= 0 ? p.agents[i] : undefined, ev.agent);
      if (i >= 0) p.agents[i] = ev.agent;
      else p.agents.push(ev.agent);
    } else if (ev.type === 'agent.removed') p.agents = p.agents.filter((a) => a.session !== ev.session);
    else if (ev.type === 'server') p.server = { ...p.server, status: ev.status, error: ev.error };
    else if (ev.type === 'board') p.board = ev.counts;
  }

  /** it just started waiting (or asks something new): tell the examiner if they are elsewhere */
  private heed(was: Agent | undefined, now: Agent) {
    const [a, b] = [was?.activity, now.activity];
    if (b.state === 'waiting' && (a?.state !== 'waiting' || a.permission?.id !== b.permission?.id)) void notifyWaiting(now, () => this.select(now.session));
  }

  onEvent(ev: CoreEvent) {
    const ws = this.snap?.workspace;
    if (ev.dir && ev.dir !== ws?.dir && ['agent', 'agent.removed', 'catalog', 'server', 'review', 'context', 'board'].includes(ev.type)) {
      const p = this.snap?.projects.find((x) => x.dir === ev.dir);
      if (p) this.onOther(ev, p);
      return;
    }
    switch (ev.type) {
      case 'agent': {
        if (!ws) return;
        const i = ws.agents.findIndex((a) => a.session === ev.agent.session);
        this.heed(i >= 0 ? ws.agents[i] : undefined, ev.agent);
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
        if (this.selected === ev.session) this.selected = this.agents.find((a) => !a.task)?.session ?? null;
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
        if (ws) ws.server = { ...ws.server, status: ev.status, error: ev.error };
        this.serverError = ev.error ?? null;
        if (ev.status === 'failed' && ev.error) this.toast('error', ev.error);
        this.askCommandsAgain();
        break;
      case 'workspace':
      case 'lists':
        this.applySnapshot(ev.snapshot);
        this.askCommandsAgain();
        break;
      case 'context': {
        const a = ws?.agents.find((x) => x.session === ev.session);
        if (a) a.context = ev.context;
        break;
      }
      case 'engine':
        if (this.snap) this.snap[ev.engine] = ev.state;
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
      case 'automations':
        this.automationsRev++;
        break;
      case 'connectors':
        this.connectorsRev++;
        break;
      case 'board': {
        if (ws) ws.board = ev.board;
        const p = this.snap?.projects.find((x) => x.dir === ev.dir);
        if (p) p.board = ev.counts;
        break;
      }
      // a task that needs the person, wherever they are in the window
      case 'board.news': {
        const at = ev.dir;
        const open = () => void this.openTaskOf(at, ev.number);
        const what = ev.stage === 'yours' ? 'is ready for you' : ev.stage === 'blocked' ? 'is blocked' : 'stopped';
        if (!(this.view === 'board' && this.ws?.dir === at)) this.toast(ev.stage === 'yours' ? 'ok' : 'warn', `Task ${ev.number} ${what}: ${ev.title}`, { label: 'Open', run: open });
        void notify(`Task ${ev.number} ${what}`, `${ev.title}\n${ev.text}`, `task-${ev.number}`, open);
        break;
      }
      case 'env.requests': {
        if (!this.snap) return;
        const known = new Set(this.snap.envRequests.map((r) => r.id));
        this.snap.envRequests = ev.requests;
        const r = ev.requests.find((x) => !known.has(x.id));
        if (r) void notify(`${called({ letter: r.letter, name: r.agent })} asks for ${r.name}`, r.reason, r.id, () => {});
        break;
      }
      case 'term':
        this.termListeners.get(ev.id)?.(ev.data ?? null, !!ev.exit);
        break;
    }
  }

  applyChanges(session: string, changes: Change[]) {
    // a conversation nobody opened yet is read whole when it is
    const list = this.timelines[session];
    if (!list) return;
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

  /** a message of the conversation in view, to go to */
  itemToShow = $state<string | null>(null);
  showItem(id: string) {
    this.panel.expanded = false;
    if (this.tight) this.panelOpen = false;
    this.itemToShow = id;
  }

  /** the agent answered since the examiner last had it open */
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

  /** a subagent of any agent: the agent and the subagent */
  subOf(session: string): { agent: Agent; sub: Sub } | null {
    for (const a of this.ws?.agents ?? []) {
      const sub = a.subagents?.find((s) => s.session === session);
      if (sub) return { agent: a, sub };
    }
    return null;
  }

  /** shows a subagent's conversation inside its agent */
  openSub(session: string) {
    const found = this.subOf(session);
    if (!found) return;
    if (this.selected !== found.agent.session) this.select(found.agent.session);
    this.view = 'agents';
    this.over = false;
    this.sub = session;
    void this.loadTimeline(session, true);
  }

  select(session: string) {
    // an agent of another open workspace: that one comes into view first
    const at = this.projectOf(session);
    if (at && this.ws && at.dir !== this.ws.dir) {
      this.lastSelected[at.dir] = session;
      void this.openWorkspace(at.dir).then(() => this.agentBy(session) && this.select(session));
      return;
    }
    this.sub = null;
    this.over = false;
    if (this.selected) this.markSeen(this.selected);
    this.markSeen(session);
    this.selected = session;
    if (this.ws) this.lastSelected[this.ws.dir] = session;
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
    // said again, it shows once
    this.toasts = this.toasts.filter((t) => t.level !== level || t.text !== text);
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
      this.toast('error', failure((e as Error).message, this.remote));
      return null;
    }
  }

  /** a call whose failure is shown where it was made: it throws */
  call<T = unknown>(method: string, params: Record<string, unknown> = {}): Promise<T> {
    return api().call<T>(method, params);
  }

  /** which machine and folder a path belongs to, for what is kept of its files */
  scope = $derived(`${this.remote ?? ''}:${this.ws?.dir ?? ''}`);

  /** `call`, to hand to what reads files */
  media = <T>(method: string, params: Record<string, unknown>) => api().call<T>(method, params);

  /** a call that answers nothing: whether it went through, its failure as a toast */
  async done(method: string, params: Record<string, unknown> = {}): Promise<boolean> {
    try {
      await api().call(method, params);
      return true;
    } catch (e) {
      this.toast('error', (e as Error).message);
      return false;
    }
  }

  openSettings(section = 'general') {
    this.settingsSection = section;
    this.settingsPage = true;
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

  /** the folder whose workspace is opening now */
  opening = $state<string | null>(null);

  /** a folder's workspace in view: at once when it is open already, else once its opencode started */
  async openWorkspace(dir: string, mode = this.modeOf(dir) ?? this.mode) {
    const asked = this.mode;
    const open = this.projects.some((p) => p.dir === dir);
    if (!open) {
      this.loading = true;
      this.opening = dir;
    }
    const snap = await this.run<Snapshot>('workspace.open', { dir, mode });
    if (snap) {
      this.applySnapshot(snap);
      // a folder chosen here that is for something else: say why the window changed
      if (!open && asked === mode && this.ws && this.ws.mode !== asked) {
        const at = this.ws;
        this.toast('info', `${at.name} is in ${modeInfo(at.mode).label}`, { label: `Use it for ${modeInfo(asked).label}`, run: () => void this.useFor(at.dir, asked) });
      }
    }
    if (!open) {
      this.loading = false;
      this.opening = null;
    }
  }

  /** closes a workspace: its opencode and its agents' work end, their conversations stay */
  async closeWorkspace(dir: string, anyway = false) {
    const p = this.projects.find((x) => x.dir === dir);
    if (!p) return;
    const busy = p.agents.filter((a) => a.activity.state === 'working' || a.jobs?.some((j) => j.status === 'running'));
    const tasks = p.board?.working ?? 0;
    if ((busy.length || tasks) && !anyway) {
      const who = tasks ? `${tasks} task${tasks === 1 ? ' is' : 's are'}` : busy.length === 1 ? `${busy[0].name} is` : `${busy.length} agents are`;
      this.toast('warn', `${who} working in ${p.name}: closing it stops ${(tasks || busy.length) === 1 ? 'it' : 'them'}`, { label: 'Close anyway', run: () => void this.closeWorkspace(dir, true) });
      return;
    }
    // the window stays in its kind of work: another of its folders, or its start screen
    if (dir === this.ws?.dir) {
      const next = this.projects.find((x) => x.mode === p.mode && x.dir !== dir);
      if (next) await this.openWorkspace(next.dir);
      else {
        const left = await this.run<Snapshot>('workspace.leave');
        if (left) this.applySnapshot(left);
      }
    }
    const snap = await this.run<Snapshot>('workspace.close', { dir });
    if (!snap) return;
    for (const a of p.agents) for (const s of [a.session, a.side, ...(a.subagents ?? []).map((x) => x.session)]) if (s) delete this.timelines[s];
    this.applySnapshot(snap);
  }

  /** each engine's commands in each workspace (the composer's / menu): a project has some of its own */
  private commandLists = $state<Record<string, Command[]>>({});
  private commandsAsked = new Set<string>();
  /** bumped when an engine may answer now what it did not before */
  commandsRev = $state(0);
  private commandsKey = (agent?: Agent) => `${agent?.engine ?? 'opencode'} ${this.remote ?? ''}:${this.ws?.dir ?? ''}`;

  commandsOf(agent: Agent | undefined): Command[] {
    return this.commandLists[this.commandsKey(agent)] ?? [];
  }

  /** asked once; again only after an engine changed */
  async loadCommands(agent?: Agent) {
    const key = this.commandsKey(agent);
    if (this.commandsAsked.has(key)) return;
    this.commandsAsked.add(key);
    try {
      this.commandLists[key] = await api().call<Command[]>('commands.list', agent ? { session: agent.session } : {});
    } catch {
      // it is starting, or it failed: asked again when that changes
    }
  }
  private askCommandsAgain() {
    this.commandsAsked.clear();
    this.commandsRev++;
  }

  /** asks the engine how full the agent's context is */
  async loadContext(session: string) {
    try {
      const c = await api().call<Agent['context']>('agent.context', { session });
      const a = this.agentBy(session);
      if (a && c) a.context = c;
    } catch {
      // an opencode without this, or a conversation with nothing in it yet
    }
  }

  /** the model an agent uses, as the workspace lists it (with whether it reads images, and its efforts) */
  modelOf(agent: Agent) {
    const m = agent.model ?? this.ws?.defaultModel ?? null;
    return m ? (this.ws?.models.find((x) => x.id === m.id && x.providerID === m.providerID) ?? null) : null;
  }

  /** the changes of model on their way, by session: a message sent right after one waits for it */
  private picking = new Map<string, Promise<boolean>>();

  /** another model, or another effort of it, for an agent */
  async setModel(session: string, model: ModelRef) {
    const change = this.run('agent.model', { session, model }).then((r) => {
      const a = this.agentBy(session);
      // the answer may come before the agent's own news of it
      if (r !== null && a) a.model = model;
      return r !== null;
    });
    this.picking.set(session, change);
    await change;
    if (this.picking.get(session) === change) this.picking.delete(session);
  }

  async send(session: string) {
    // it goes to the model the person just picked; when that failed, it stays in the box
    if ((await this.picking.get(session)) === false) return;
    this.ensureComposer(session);
    const c = this.composers[session];
    const text = c.text.trim();
    if (!text && !c.files.length) return;
    // "/name what follows": one of opencode's commands
    const cmd = text.match(/^\/(\S+)\s*([\s\S]*)$/);
    const command = cmd && this.commandsOf(this.agentBy(session)).some((x) => x.name === cmd[1]) ? cmd[1] : null;
    const agent = this.agentBy(session);
    const images = c.files.filter((f) => f.mime?.startsWith('image/'));
    const model = agent ? this.modelOf(agent) : null;
    if (images.length && model && model.image === false) {
      this.toast('warn', `${model.name} does not read images: pick another model for ${agent?.letter ?? 'this agent'}, or remove the image`);
      return;
    }
    // where each file is named in the text (@path): opencode ties the file to those words
    const files = c.files.map((f) => {
      const at = f.path ? text.indexOf(`@${f.path}`) : -1;
      return { name: f.name, path: f.path, data: f.data, comment: f.comment, ...(at >= 0 ? { mention: { start: at, end: at + f.path!.length + 1, text: `@${f.path}` } } : {}) };
    });
    const sent: Composer = { text: c.text, share: [...c.share], catalog: c.catalog, files: [...c.files] };
    const params = { session, text: command ? cmd![2].trim() : text, command, files, share: sent.share, catalog: sent.catalog };
    c.text = '';
    c.share = [];
    c.catalog = false;
    c.files = [];
    const r = await this.run('agent.prompt', params);
    if (r === null) Object.assign(c, sent);
  }

  /** the person wants to go back to before a message: done at once when no file is touched, else it is asked first */
  async goBack(session: string, item: Item) {
    const plan = await this.run<BackPlan>('agent.rewind', { session, message: item.id, dry: true });
    if (!plan) return;
    if (plan.files.length || plan.aside.length) this.rewinding = { session, item, plan };
    else if ((await this.rewind(session, item, true, false)) && !plan.known) this.toast('info', plan.why ? `Files are not kept: ${plan.why}` : 'What this message did to the files was not kept');
  }

  async rewind(session: string, item: Item, files: boolean, others: boolean): Promise<boolean> {
    const r = await this.run<{ failed: string[] }>('agent.rewind', { session, message: item.id, files, others });
    if (!r) return false;
    this.notPutBack(r.failed);
    const draft = draftOf(item, this.agentBy(session)?.dir || (this.ws?.dir ?? ''));
    this.ensureComposer(session);
    const c = this.composers[session];
    this.broughtBack[session] = draft.text;
    c.text = [draft.text, c.text.trim()].filter(Boolean).join('\n\n');
    c.files = [...draft.files, ...c.files];
    this.focusComposer = session;
    return true;
  }

  async undoRewind(session: string) {
    const r = await this.run<{ failed: string[] }>('agent.unrewind', { session });
    if (!r) return;
    this.notPutBack(r.failed);
    const c = this.composers[session];
    if (c && c.text === this.broughtBack[session]) [c.text, c.files] = ['', []];
  }

  private notPutBack(failed: string[]) {
    if (failed.length) this.toast('warn', `Left as ${failed.length === 1 ? 'it is' : 'they are'}: ${failed.slice(0, 3).join('; ')}${failed.length > 3 ? ` and ${failed.length - 3} more` : ''}`);
  }

  /** text composed elsewhere (a hunk, a request, another agent's answer) added to an agent's draft. The examiner stays
   *  where they are, so several questions can be collected before going to the agent; the toast opens it. */
  ask(session: string, text: string) {
    this.ensureComposer(session);
    const c = this.composers[session];
    c.text = c.text.trim() ? `${c.text.trimEnd()}\n\n${text}` : text;
    const a = this.agentBy(session);
    if (this.view === 'agents' && this.selected === session && !(this.tight && this.over)) return;
    this.toast('ok', `Added to ${a ? `${called(a)}` : 'the agent'}'s draft`, { label: 'Open', run: () => this.select(session) });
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
    const all = this.projects.flatMap((p) => [...p.agents].sort((a, b) => a.letter.localeCompare(b.letter)).map((a) => a.session));
    const i = all.indexOf(this.selected ?? '');
    return w.find((a) => all.indexOf(a.session) > i) ?? w[0];
  }

  /** a new agent at once, with no dialog: every skill is there for it to load, the first message is its task, and its
   *  model names it. A template gives it a name and goal up front. */
  async quickAgent(preset?: { name: string; goal: string; skills?: string[] }, prompt?: string, template?: string): Promise<boolean> {
    if (!this.ws && this.mode === 'general') await this.openGeneral();
    const r = await this.run<{ session: string }>('agent.create', { ...(preset ? { name: preset.name, goal: preset.goal, skills: preset.skills ?? [] } : {}), ...(prompt ? { prompt } : {}), ...(template ? { template } : {}) });
    if (!r) return false;
    if (!prompt) this.focusComposer = r.session;
    this.select(r.session);
    return true;
  }

  /** the start screen, its task box focused: what the next agent works on */
  showHome() {
    if (this.selected) this.markSeen(this.selected);
    this.selected = null;
    this.sub = null;
    this.view = 'agents';
    this.focusHome = true;
  }

  async loadSkill(session: string, id: string) {
    const a = this.agentBy(session);
    if ((await this.run('agent.skill', { session, skill: id })) === null) return;
    this.toast('ok', `Skill “${id}” loaded into ${a ? `${called(a)}` : 'the agent'}`);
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
    this.toast('info', `Archived ${called(a)}`, { label: 'Undo', run: () => void this.run('agent.archive', { session, archived: false }) });
  }

  async saveSettings(next: Settings) {
    const snap = await this.run<Snapshot>('settings.set', { settings: next });
    if (snap) this.applySnapshot(snap);
    return !!snap;
  }
}

export const app = new AppState();
