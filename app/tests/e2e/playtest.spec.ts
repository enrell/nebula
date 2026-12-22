// What agents make that is not text: pictures, sounds and 3D models show in the conversation, in the gallery and large;
// and a game's board: art as a kind of task, a playtest whose screens reach the reviewer, and Play.
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { expect, test } from '@playwright/test';

const shots = process.env.GAMES_SHOTS;
const godot = `bun "${resolve(import.meta.dirname, '../fake-godot.ts')}" --path .`;

test('made things and a game', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  page.on('console', (m) => m.type() === 'error' && errors.push(m.text()));
  const shot = (name: string) => (shots ? page.waitForTimeout(700).then(() => page.screenshot({ path: `${shots}/${name}.png` })) : Promise.resolve());
  await page.goto(process.env.NEBULA_E2E_URL!);
  const nav = page.locator('nav.nav');

  // General: what the conversation is for changes what the box asks
  await nav.getByRole('radio', { name: /^General/ }).click();
  await nav.getByRole('button', { name: 'New conversation' }).first().click();
  await page.getByRole('button', { name: 'Research', exact: true }).click();
  await expect(page.locator('#home-task')).toHaveAttribute('placeholder', /with sources/);
  await page.getByRole('button', { name: 'Make an image' }).click();
  await expect(page.getByText('No image generator is connected')).toBeVisible();
  await shot('1-templates');
  await page.locator('#home-task').fill('Hills at dusk, with a note and a gem');
  await page.keyboard.press('Enter');

  // the answer names three files: a picture, a sound and a model
  const talk = page.locator('.session .timeline');
  await expect(talk.locator('.tile img')).toHaveCount(2, { timeout: 20_000 });
  await expect(talk.locator('audio')).toHaveCount(1);
  // a notice goes above the message box, not over its Send
  await page.keyboard.press('Control+0');
  const notice = page.locator('.toast', { hasText: 'Zoom 100%' });
  await expect(notice).toBeVisible();
  const overlap = async () => {
    const [n, c] = [(await notice.boundingBox())!, (await page.locator('.composer').boundingBox())!];
    return { beside: n.x < c.x + c.width && n.x + n.width > c.x, over: n.y + n.height > c.y };
  };
  await expect.poll(overlap).toEqual({ beside: true, over: false });
  // the sound plays, to its end, from where it is put
  const note = talk.locator('audio');
  const where = () => note.evaluate((x: HTMLAudioElement) => x.currentTime);
  await talk.getByRole('button', { name: 'Play note.wav' }).click();
  await expect.poll(where).toBeGreaterThan(0.1);
  await talk.getByRole('slider', { name: /note\.wav/ }).press('End');
  await expect.poll(() => note.evaluate((x: HTMLAudioElement) => x.ended)).toBe(true);
  await expect(talk.getByRole('button', { name: 'Play note.wav' })).toBeVisible();
  // the core sends the whole workspace now and then: the player and the pictures stay as they are, so a sound goes on
  // and nothing blinks
  await talk.locator('audio, .tile img').evaluateAll((all) => all.forEach((x) => x.setAttribute('data-kept', '')));
  const again = page.evaluate(
    () =>
      new Promise<number>((ok) => {
        const u = new URL(location.href);
        const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
        let n = 0;
        ws.onopen = () => ws.send(JSON.stringify({ id: 1, method: 'engine.refresh', params: { engine: 'claude' } }));
        ws.onmessage = (e) => e.data.includes('"lists"') && n++;
        setTimeout(() => (ws.close(), ok(n)), 2500);
      }),
  );
  expect(await again).toBeGreaterThan(0);
  await expect(talk.locator('audio[data-kept], .tile img[data-kept]')).toHaveCount(3);
  await shot('2-conversation');
  await talk.getByRole('button', { name: 'Open hills.png' }).click();
  const viewer = page.getByRole('dialog', { name: 'dusk/hills.png' });
  await expect(viewer.locator('img')).toBeVisible();
  await page.keyboard.press('ArrowRight');
  await page.keyboard.press('ArrowRight');
  const model = page.getByRole('dialog', { name: 'dusk/gem.glb' });
  await expect(model.locator('canvas')).toBeVisible();
  await expect(model).toContainText('24 triangles');
  await shot('3-model');
  await page.keyboard.press('Escape');
  await expect(page.locator('.viewer')).toHaveCount(0);

  // the gallery has them too, and gives one back to the conversation
  await page.keyboard.press('Control+2');
  const gallery = page.locator('.gallery');
  await expect(gallery.locator('.tile')).toHaveCount(3);
  await gallery.getByRole('radio', { name: 'Images' }).click();
  await expect(gallery.locator('.tile')).toHaveCount(1);
  await shot('4-gallery');
  await gallery.locator('.tile').click();
  await page.getByRole('button', { name: 'Add to message' }).click();
  await expect(page.locator('.session')).toContainText('dusk/hills.png');

  // a game: its board knows art from code
  const dir = join(dirname(process.env.NEBULA_E2E_WS!), 'dusk-game');
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, 'project.godot'), 'config_version=5\n');
  for (const a of [['init', '-q', '-b', 'main'], ['config', 'user.name', 't'], ['config', 'user.email', 't@t'], ['add', '-A'], ['commit', '-qm', 'start']]) spawnSync('git', a, { cwd: dir });
  await nav.getByRole('radio', { name: /^Games/ }).click();
  await nav.getByRole('button', { name: 'New game' }).click();
  await page.locator('.home .browse input').first().fill(dir);
  await page.locator('.home .browse').getByRole('button', { name: /^Open/ }).last().click();
  await expect(nav.locator('.folder.open', { hasText: 'dusk-game' })).toBeVisible();
  await page.keyboard.press('Control+2');
  await page.getByRole('textbox', { name: 'New task' }).fill('Draw the hills of the first level');
  await page.getByRole('radio', { name: 'Art and sound' }).click();
  await shot('5-kind');
  await page.getByRole('button', { name: 'Write it myself' }).click();
  await expect(page.getByRole('combobox', { name: 'What it is' })).toHaveValue('art');
  await page.getByRole('button', { name: 'Approve' }).click();
  const setup = page.getByRole('dialog', { name: 'Checks and roles' });
  await expect(setup.getByLabel('Command of check 1')).toHaveValue(/--write-movie "\{shots\}\/frame.png"/);
  await expect(setup).toContainText('Art and sound');
  await shot('6-checks');
  await setup.getByLabel('Command of check 1').fill(`${godot} --write-movie "{shots}/frame.png"`);
  await setup.getByLabel('Prepare a fresh copy with').fill('');
  await setup.getByLabel('Open it with, for you to try').fill(godot);
  await setup.getByRole('button', { name: 'Use these checks' }).click();
  await expect(setup).toBeHidden();

  // played, reviewed with its screens, and back to the person with a Play button
  const card = page.getByRole('region', { name: 'Your turn', exact: true }).getByRole('button', { name: /^Task 1/ });
  await expect(card).toContainText('Art and sound', { timeout: 60_000 });
  await card.click();
  await expect(page.locator('.shots .tile img')).toHaveCount(6);
  await expect(page.locator('.shots audio')).toHaveCount(1);
  await shot('7-your-turn');
  await page.getByRole('tab', { name: /^Changes/ }).click();
  await expect(page.locator('.diff-pane .tile img')).toHaveCount(1);
  await shot('8-changes');
  const play = page.locator('footer').getByRole('button', { name: 'Play' });
  await play.click();
  await page.locator('footer').getByRole('button', { name: 'Close it' }).click();
  await expect(play).toBeVisible();
  await page.getByRole('tab', { name: /^Task/ }).click();
  await page.getByRole('button', { name: /^Review The default/ }).click();
  await expect(page.locator('.session .timeline')).toContainText('that the checks captured of it running');
  await expect(page.locator('.session .timeline .shot img')).toHaveCount(6);
  expect(existsSync(join(dir, 'art/hills.png'))).toBe(false);

  // the other specs start with nothing open here
  await page.keyboard.press('Control+2');
  await page.getByRole('button', { name: /^Task 1/ }).click();
  await page.getByRole('button', { name: 'Discard the task' }).click();
  await page.getByRole('dialog').getByRole('button', { name: 'Discard' }).click();
  await nav.locator('.folder.open', { hasText: 'dusk-game' }).hover();
  await nav.getByRole('button', { name: 'Close dusk-game' }).click();
  await nav.getByRole('radio', { name: /^Investigation/ }).click();
  expect(errors).toEqual([]);
});
