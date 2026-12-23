// Every screen, in both themes, at the usual size and at the smallest the window goes: checked by tests/e2e/coherence.ts.
//   LOOK=/some/dir bunx playwright test coherence      also writes the pictures and findings.json there
import { spawnSync } from 'node:child_process';
import { mkdirSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, resolve } from 'node:path';
import { expect, test } from '@playwright/test';
import { look, type Finding } from './coherence';

const dir = process.env.LOOK;
const only = process.env.LOOK_ONLY ? new RegExp(process.env.LOOK_ONLY) : null;
// a window zoomed in is a smaller one: LOOK_SIZES=940x620,760x560
const SIZES = (process.env.LOOK_SIZES ?? '1480x920,1024x640').split(',').map((s) => s.split('x').map(Number) as [number, number]);

test('every screen holds together', async ({ page }) => {
  test.skip(!!process.env.SHOTS, 'SHOTS takes its own pictures');
  test.setTimeout(900_000);
  await page.emulateMedia({ reducedMotion: 'reduce' });
  if (dir) mkdirSync(dir, { recursive: true });
  const found: (Finding & { screen: string })[] = [];
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));

  const see = async (name: string) => {
    if (only && !only.test(name)) return;
    for (const [width, height] of SIZES) {
      await page.setViewportSize({ width, height });
      // the end of a page, where the window is too small for all of it
      if (/^settings-.*-end$/.test(name)) {
        const more = await page.evaluate(() => {
          const el = [...document.querySelectorAll<HTMLElement>('.scroll')].filter((e) => e.scrollHeight > e.clientHeight + 40 && e.clientWidth > 400).at(-1);
          if (el) el.scrollTop = el.scrollHeight;
          return !!el;
        });
        if (!more) continue;
      }
      // one at a time in a window this small, the agent first
      if (width <= 820 && /^(tool-|gallery)/.test(name)) await page.getByRole('button', { name: 'Show the tools' }).click();
      for (const theme of ['dark', 'light']) {
        await page.evaluate((t) => (document.documentElement.dataset.theme = t), theme);
        await page.waitForTimeout(320);
        // as a frame is painted: between two of them the page may hold what nobody sees
        const seen = await page.evaluate<Finding[]>(`new Promise((ok) => requestAnimationFrame(() => ok((${look})())))`);
        for (const f of seen) found.push({ screen: `${name} ${width} ${theme}`, ...f });
        if (dir) await page.screenshot({ path: join(dir, `${name}-${width}-${theme}.png`) });
      }
    }
    await page.setViewportSize({ width: 1480, height: 920 });
    await page.evaluate(() => (document.documentElement.dataset.theme = 'dark'));
  };
  const core = <T>(method: string, params: object = {}) => page.evaluate(call, [method, params] as const) as Promise<T>;
  const nav = page.locator('nav.nav');
  const mode = (m: string) => nav.getByRole('radio', { name: new RegExp(`^${m}`) }).click();
  const key = (k: string) => page.keyboard.press(k);
  const agent = (n: string) => nav.locator('.agent', { hasText: n }).first().click();
  const git = (cwd: string, ...a: string[]) => {
    const r = spawnSync('git', a, { cwd, encoding: 'utf8' });
    if (r.status) throw new Error(r.stderr);
  };
  const repo = (name: string, files: Record<string, string>) => {
    const d = join(dirname(process.env.NEBULA_E2E_WS!), name);
    for (const [f, t] of Object.entries(files)) {
      mkdirSync(dirname(join(d, f)), { recursive: true });
      writeFileSync(join(d, f), t);
    }
    for (const a of [['init', '-q', '-b', 'main'], ['config', 'user.name', 't'], ['config', 'user.email', 't@t'], ['add', '-A'], ['commit', '-qm', 'start']]) git(d, ...a);
    return d;
  };
  const open = async (what: string, d: string) => {
    await nav.getByRole('button', { name: what }).click();
    await page.locator('.home .browse input').first().fill(d);
    await see(`home-folder-${what.split(' ')[1]}`);
    await page.locator('.home .browse').getByRole('button', { name: /^Open/ }).last().click();
    // the folder before stays in view until this one is ready
    await expect(page.locator('.home .pbtn', { hasText: basename(d) })).toBeVisible({ timeout: 15_000 });
    await expect(nav.locator('.folder.open').first()).toBeVisible();
  };

  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(nav).toBeVisible();
  const ws = process.env.NEBULA_E2E_WS!;
  /** the other specs share this core: their agents make room for these, and these for the next ones */
  const clear = async (dir = ws) => {
    await core('workspace.open', { dir });
    const snap = await core<{ workspace: { agents: { session: string }[] } }>('app.snapshot');
    for (const a of snap.workspace.agents) await core('agent.archive', { session: a.session });
  };
  await clear();
  // nebula's own look: another spec leaves colors of its own for the dark theme
  const { settings } = await core<{ settings: object }>('app.snapshot');
  await core('settings.set', { settings: { ...settings, appearance: {} } });
  await page.reload();
  await expect(nav).toBeVisible();
  await page.waitForTimeout(500);
  await key('Control+n');
  await see('home');

  // an investigation at work
  const make = (name: string, prompt: string, more: object = {}) => core<{ session: string }>('agent.create', { name, prompt, ...more });
  await make('Login and session', 'The scraper refresh fails with 401 after ten minutes. Find out why.', { goal: "Why the scraper's refresh returns 401 after ten minutes" });
  await make('Native library that computes the device signature', 'Find where x-device-sig is built in libsession.so.', { goal: 'How libsession.so computes x-device-sig, and which of its inputs change between installations of the app' });
  const load = await make('Load and production', 'Run the 15-minute load test through the proxy.');
  await make('Anti-tamper', 'Launch two subagents to find the signing key and capture the refresh.');
  await page.waitForTimeout(7000);
  await core('agent.prompt', { session: load.session, text: 'Then push the branch with the fix (needs permission).' });
  await make('Device chooser', 'Ask me first which device to use');
  await page.waitForTimeout(3500);
  await agent('Login and session');
  await see('agent');
  await agent('Native library');
  await see('agent-long-name');
  await agent('Load and production');
  await see('agent-permission');
  await agent('Device chooser');
  await see('agent-question');
  await agent('Anti-tamper');
  await see('agent-subagents');
  await page.locator('.subrow').first().click();
  await see('subagent');
  await key('Escape');

  // the composer and its menus
  await agent('Login and session');
  const s = page.locator('.session');
  const box = page.locator('textarea[data-composer]').first();
  await box.fill('/');
  await see('composer-commands');
  await box.fill('Compare @refr');
  await page.waitForTimeout(400);
  await see('composer-files');
  await box.fill('');
  await s.locator('.picker .trigger').first().click();
  await see('models-menu');
  await key('Escape');
  await s.getByRole('button', { name: /^Context/ }).click();
  await see('context');
  await key('Escape');
  await s.getByRole('button', { name: 'Add to the message' }).click();
  await see('composer-add');
  await key('Escape');
  await s.getByRole('button', { name: 'More' }).first().click();
  await see('agent-more');
  await key('Escape');
  // images with the message: small squares, one opened to be marked, cropped and commented
  const picture = await page.evaluate(() => {
    const c = document.createElement('canvas');
    [c.width, c.height] = [900, 600];
    const g = c.getContext('2d')!;
    [g.fillStyle, g.font] = ['#e4e4e7', '600 40px sans-serif'];
    g.fillRect(0, 0, 900, 600);
    g.fillStyle = '#18181b';
    g.fillText('Sign in', 300, 220);
    return c.toDataURL('image/png').split(',')[1];
  });
  const file = (name: string) => ({ name, mimeType: 'image/png', buffer: Buffer.from(picture, 'base64') });
  await s.locator('input[type=file]').setInputFiles([file('the sign-in screen of the app as it opens.png'), file('second.png')]);
  await s.locator('.thumb .see').nth(1).waitFor();
  await see('images-draft');
  await s.locator('.thumb .see').first().click();
  await page.locator('.picture canvas').waitFor();
  await see('image');
  await key('c');
  await see('image-crop');
  await key('Escape');
  await page.getByLabel('Comment on this image').fill('The title is not centered');
  await key('Escape');
  // with a model that reads them
  await s.locator('.composer .picker .trigger').click();
  await s.locator('.composer .picker .pop button', { hasText: 'DeepSeek V4.1 Flash' }).first().click();
  await box.fill('Look at these');
  await box.press('Enter');
  await s.locator('figcaption').waitFor();
  await page.waitForTimeout(2500);
  await see('images-sent');
  await s.locator('.shot .see').first().click();
  await see('image-sent');
  await key('Escape');
  // a command that holds the agent, and once it is out of the way
  await box.fill('Wait for the build.');
  await box.press('Enter');
  await page.locator('.tool .hint').waitFor({ timeout: 20_000 });
  await page.waitForTimeout(2400);
  await see('held');
  await key('Control+b');
  await page.locator('.bg .job .stop').first().waitFor({ timeout: 20_000 });
  await page.waitForTimeout(600);
  await see('held-moved');
  await page.locator('.bg .job .stop').first().click();
  await box.fill('Run the ramp in the background.');
  await box.press('Enter');
  await page.locator('.bg .job').first().getByRole('button', { name: 'Output' }).click({ timeout: 20_000 });
  await page.waitForTimeout(1200);
  await see('background');
  // going back to before a message: the button on it, the files that go with it, and what is said once it is done
  await box.fill('put one in going-back-to-a-file-with-a-long-name.txt');
  await box.press('Enter');
  const last = page.locator('.session .user').last();
  await expect(last).toContainText('put one in');
  await page.waitForTimeout(3000);
  await expect(page.getByRole('button', { name: 'Stop the agent' })).toHaveCount(0, { timeout: 20_000 });
  await last.hover();
  await see('rewind-button');
  await last.getByRole('button', { name: 'Go back to before this message' }).click();
  await page.getByRole('dialog', { name: 'Go back to before this message' }).waitFor();
  await see('rewind');
  await page.getByRole('dialog').getByRole('button', { name: 'Go back', exact: true }).click();
  await page.getByRole('button', { name: 'Undo', exact: true }).waitFor();
  await see('rewound');
  await box.fill('');

  // every tool, beside the agent and in the whole window
  await page.getByRole('button', { name: 'Open a tool' }).click();
  await see('tool-launcher');
  for (const [i, name] of [['2', 'case'], ['3', 'requests'], ['4', 'tests'], ['5', 'review']]) {
    await key(`Control+${i}`);
    await page.waitForTimeout(600);
    if (name === 'requests') await page.locator('button.tr', { hasText: '/v2/feed' }).click();
    await see(`tool-${name}`);
    await page.getByRole('button', { name: 'Use the whole window' }).click();
    await see(`tool-${name}-whole`);
    await page.getByRole('button', { name: 'Back beside the agent' }).click();
  }
  for (const name of ['Files', 'Browser', 'Chat', 'Subagents', 'Pull requests']) {
    await page.getByRole('button', { name: 'Open a tool' }).click();
    await page.locator('.launcher .card', { hasText: name }).first().click();
    await page.waitForTimeout(500);
    if (name === 'Files') await page.getByRole('button', { name: /README/ }).first().click();
    await see(`tool-${name.toLowerCase().replace(' ', '-')}`);
  }

  // what opens over the page
  await key('Control+k');
  await see('palette');
  await page.getByLabel('Search commands').fill('zzzz');
  await see('palette-nothing');
  await key('Escape');
  await expect(page.getByLabel('Search commands')).toHaveCount(0);
  await key('Control+Shift+n');
  await see('new-agent');
  await key('Escape');
  await nav.getByRole('button', { name: 'New investigation' }).click();
  await see('new-investigation');
  await key('Escape');

  await nav.getByRole('button', { name: 'Automations' }).click();
  await see('automations-empty');
  await core('automations.put', { automation: { id: '', name: 'Morning recap', prompt: 'Read the case catalog and write a recap.', schedule: { kind: 'weekdays', time: '09:00' }, workspace: '', enabled: true, created: 0, by: '', runs: [] } });
  await core('automations.put', { automation: { id: '', name: 'Nightly load test', prompt: 'Run the load test against staging.', schedule: { kind: 'daily', time: '02:00' }, workspace: '', enabled: false, created: 0, by: '', runs: [] } });
  await page.waitForTimeout(400);
  await see('automations');
  await page.getByRole('button', { name: 'Edit Morning recap' }).last().click();
  await see('automation-edit');
  await page.keyboard.press('Escape');
  await nav.getByRole('button', { name: 'Code Review' }).click();
  await page.waitForTimeout(2000);
  await see('code-review');

  await key('Control+,');
  const sn = page.getByRole('navigation', { name: 'Settings' });
  for (const n of ['General', 'Appearance', 'Session history', 'Models', 'Providers', 'Connectors', 'Variables', 'Machines', 'Playbooks', 'Skills', 'Keyboard', 'About']) {
    await sn.getByRole('button', { name: n, exact: true }).click();
    await page.waitForTimeout(700);
    const slug = `settings-${n.toLowerCase().replace(' ', '-')}`;
    await see(slug);
    await see(`${slug}-end`);
  }
  await sn.getByRole('button', { name: 'Providers', exact: true }).click();
  await page.locator('.card', { hasText: 'DeepSeek' }).click();
  await see('provider-connect');
  await key('Escape');
  await page.locator('.card', { hasText: 'Your own' }).click();
  await see('provider-own');
  await key('Escape');
  await key('Escape');

  // with the navigation closed, its button sits over whatever is in the middle
  await key('Control+1');
  await key('Control+Shift+Backslash');
  await see('nav-closed');
  await page.keyboard.press('Control+n');
  await see('nav-closed-home');
  await key('Control+Shift+Backslash');

  // Code: the board, from nothing to merged
  await mode('Code');
  await see('code-home');
  const lists = repo('commas', { 'src/parse.js': 'export function list() {}\n', 'package.json': '{"name":"lists","scripts":{"test":"node --check src/parse.js && ! grep broken src/parse.js"}}\n' });
  await open('New project', lists);
  await key('Control+2');
  await see('board-empty');
  await page.getByRole('textbox', { name: 'New task' }).fill('Accept a trailing comma in lists, carelessly');
  await key('Enter');
  await expect(page.locator('.session .timeline')).toContainText('I wrote the card', { timeout: 20_000 });
  await see('board-planner');
  await page.getByRole('button', { name: 'Task 1' }).click();
  await see('task-draft');
  await page.getByRole('button', { name: 'Approve' }).click();
  const setup = page.getByRole('dialog', { name: 'Checks and roles' });
  await expect(setup.getByLabel('Command of check 1')).toHaveValue('npm run test');
  await setup.getByLabel('Prepare a fresh copy with').fill('');
  await see('board-setup');
  await setup.getByRole('button', { name: 'Use these checks' }).click();
  const col = (name: string) => page.getByRole('region', { name, exact: true });
  await expect(col('Your turn').getByRole('button', { name: /^Task 1/ })).toBeVisible({ timeout: 60_000 });
  await page.getByRole('textbox', { name: 'New task' }).fill('A hopeless one');
  await page.getByRole('button', { name: 'Write it myself' }).click();
  await page.getByRole('button', { name: 'Approve' }).click();
  await key('Escape');
  await expect(col('Your turn').getByRole('button', { name: /^Task 2/ })).toBeVisible({ timeout: 60_000 });
  await see('board');
  await col('Your turn').getByRole('button', { name: /^Task 2/ }).click();
  await see('task-blocked');
  await key('Escape');
  await col('Your turn').getByRole('button', { name: /^Task 1/ }).click();
  await see('task-turn');
  await page.getByRole('tab', { name: /^Changes/ }).click();
  await page.locator('.files button', { hasText: 'parse.js' }).first().click();
  await see('task-changes');
  await page.getByRole('button', { name: 'Merge into main' }).click();
  await see('task-merge');
  await page.getByRole('dialog', { name: 'Merge into main' }).getByRole('button', { name: 'Merge', exact: true }).click();
  await expect(page.locator('.page .stage')).toHaveText('Merged');
  await see('task-merged');
  await core('workspace.close', { dir: lists });

  // General: conversations, and what they make
  await mode('General');
  await see('general-home');
  await page.getByRole('button', { name: 'Make an image' }).click();
  await see('general-template');
  await page.locator('#home-task').fill('Hills at dusk, with a note and a gem');
  await key('Enter');
  const talk = page.locator('.session .timeline');
  await expect(talk.locator('.tile img')).toHaveCount(2, { timeout: 20_000 });
  await see('general-media');
  await key('Control+2');
  await see('gallery');
  await talk.getByRole('button', { name: 'Open hills.png' }).click();
  await see('viewer');
  await key('Escape');

  // Games: a board of its own
  await mode('Games');
  await see('games-home');
  // an Unreal project: its editor is one click away
  const cliffs = repo('cliffs', { 'Cliffs.uproject': '{"EngineAssociation": "5.9"}' });
  await open('New game', cliffs);
  const connect = page.getByRole('button', { name: 'Connect the editor' });
  await expect(connect).toBeVisible();
  await see('games-unreal');
  await connect.click();
  await expect(connect).toHaveCount(0);
  const { settings: had } = await core<{ settings: { connectors: { id: string }[] } }>('app.snapshot');
  expect(had.connectors.map((c) => c.id)).toContain('unreal');
  await core('settings.set', { settings: { ...had, connectors: had.connectors.filter((c) => c.id !== 'unreal') } });
  const game = repo('hills-game', { 'project.godot': 'config_version=5\n' });
  await open('New game', game);
  await key('Control+2');
  await page.getByRole('textbox', { name: 'New task' }).fill('Draw the hills of the first level');
  await page.getByRole('radio', { name: 'Art and sound' }).click();
  await see('games-kind');
  await page.getByRole('button', { name: 'Write it myself' }).click();
  await page.getByRole('button', { name: 'Approve' }).click();
  const godot = `bun "${resolve(import.meta.dirname, '../fake-godot.ts')}" --path .`;
  await setup.getByLabel('Command of check 1').fill(`${godot} --write-movie "{shots}/frame.png"`);
  await setup.getByLabel('Prepare a fresh copy with').fill('');
  await setup.getByLabel('Open it with, for you to try').fill(godot);
  await see('games-setup');
  await setup.getByRole('button', { name: 'Use these checks' }).click();
  await col('Your turn').getByRole('button', { name: /^Task 1/ }).click({ timeout: 60_000 });
  await expect(page.locator('.shots .tile img')).toHaveCount(6);
  await see('games-turn');
  await core('workspace.close', { dir: cliffs });
  await core('workspace.close', { dir: game });
  const { generalDir } = await core<{ generalDir: string }>('app.snapshot');
  await clear(generalDir);
  await core('workspace.close', { dir: generalDir });
  await mode('Investigation');
  await clear();

  if (dir) writeFileSync(join(dir, 'findings.json'), JSON.stringify(found, null, 1));
  const said = [...new Set(found.map((f) => `${f.rule}  ${f.at}  "${f.text}"  ${f.more}  (${f.screen})`))];
  expect(errors).toEqual([]);
  expect(said).toEqual([]);
});

const call = ([method, params]: readonly [string, object]) =>
  new Promise((ok, fail) => {
    const u = new URL(location.href);
    const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
    ws.onopen = () => ws.send(JSON.stringify({ id: 1, method, params }));
    ws.onmessage = (e) => {
      const d = JSON.parse(e.data);
      if (d.id !== 1) return;
      ws.close();
      if (d.error) fail(new Error(`${method}: ${d.error}`));
      else ok(d.result);
    };
  });
