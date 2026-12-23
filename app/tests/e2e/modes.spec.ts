// The four kinds of work: the switch on top changes what the window lists, its tools and its words; a folder keeps the
// kind it was opened in, and can be used for another; conversations about no folder need no folder.
import { mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { expect, test } from '@playwright/test';

const shots = process.env.MODES_SHOTS;

test('kinds of work', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  const shot = (name: string) => (shots ? page.waitForTimeout(450).then(() => page.screenshot({ path: `${shots}/${name}.png` })) : Promise.resolve());
  const code = join(dirname(process.env.NEBULA_E2E_WS!), 'parser');
  mkdirSync(code, { recursive: true });
  await page.goto(process.env.NEBULA_E2E_URL!);
  const nav = page.locator('nav.nav');
  const mode = (name: string) => nav.getByRole('radio', { name: new RegExp(`^${name}`) });
  const list = nav.locator('.folder.open');

  // what was here before there were modes is an investigation
  await expect(mode('Investigation')).toHaveAttribute('aria-checked', 'true');
  await expect(nav.getByText('Investigations', { exact: true })).toBeVisible();
  const before = await list.count();
  await shot('investigation');

  // Code: its own list, and a folder opened from here is a project
  await mode('Code').click();
  await expect(page.getByRole('heading', { name: 'What should we build?' })).toBeVisible();
  await expect(nav.getByText('No project open.')).toBeVisible();
  await nav.getByRole('button', { name: 'New project' }).click();
  await page.locator('.home .browse input').first().fill(code);
  await page.locator('.home .browse').getByRole('button', { name: /^Open/ }).last().click();
  await expect(list).toHaveText(['parser']);
  await page.locator('#home-task').fill('work slowly');
  await page.keyboard.press('Enter');
  await expect(page.locator('.session .timeline')).toContainText('work slowly');
  await page.getByRole('button', { name: 'Open a tool' }).click();
  await expect(page.locator('.launcher .card', { hasText: 'Review' })).toBeVisible();
  await expect(page.locator('.launcher .card', { hasText: 'Case' })).toHaveCount(0);
  await shot('code');

  // General: no folder to choose
  await page.keyboard.press('Control+Shift+3');
  await expect(mode('General')).toHaveAttribute('aria-checked', 'true');
  await expect(page.getByRole('heading', { name: 'What do you need?' })).toBeVisible();
  await expect(page.locator('.home .pickers')).not.toContainText('folder');
  await shot('general');
  await page.locator('#home-task').fill('Explain what a parser does');
  await page.keyboard.press('Enter');
  await expect(page.locator('.session .timeline')).toContainText('Explain what a parser does');
  await expect(list).toHaveCount(0);
  await expect(nav.locator('.agent')).toHaveCount(1);
  await expect(nav.getByRole('button', { name: 'Code Review' })).toHaveCount(0);
  await shot('general-talk');

  // back: each kind shows what was in view there
  await mode('Code').click();
  await expect(list).toHaveText(['parser']);
  await expect(page.locator('.session .timeline')).toContainText('work slowly');
  await mode('Investigation').click();
  await expect(list).toHaveCount(before);

  // a folder used for something else moves there with its agents
  await mode('Code').click();
  await list.first().hover();
  await nav.getByRole('button', { name: 'Use parser for something else' }).click();
  await shot('use-for');
  await nav.locator('.use').getByRole('button', { name: 'Games' }).click();
  await expect(mode('Games')).toHaveAttribute('aria-checked', 'true');
  await expect(list).toHaveText(['parser']);
  await expect(nav.locator('.agent')).toHaveCount(1);

  // Games: only what a game is made with, and no playbook of another kind of work; the rest is a key away
  await nav.locator('.agent').first().click();
  await expect(page.locator('.overview')).toContainText('What you asked');
  await expect(page.locator('.overview .playbook')).toHaveCount(0);
  await page.getByRole('button', { name: 'Open a tool' }).click();
  await expect(page.locator('.launcher .card .ellipsis')).toHaveText(['Overview', 'Review', 'Gallery', 'Files', 'Terminal']);
  await shot('games-tools');
  await page.keyboard.press('Control+Alt+s');
  await expect(page.getByRole('tab', { name: 'Side chat' })).toBeVisible();
  await page.getByRole('button', { name: 'Close Side chat' }).click();
  await mode('Code').click();
  await expect(nav.getByText('No project open.')).toBeVisible();

  // it is left in Code, and comes back there with no workspace in view
  await page.reload();
  await expect(mode('Code')).toHaveAttribute('aria-checked', 'true');
  await shot('code-empty');
  await mode('Investigation').click();
  expect(errors).toEqual([]);
});
