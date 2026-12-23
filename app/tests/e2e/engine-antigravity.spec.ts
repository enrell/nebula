// An agent on Antigravity in the window: its models, what it may do, a command to allow, a refusal, a question, and what
// it is not offered for. Against the stand-in for its CLI (tests/fake-agy.mjs).
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { expect, test, type Page } from '@playwright/test';

const SHOTS = process.env.ANTIGRAVITY_SHOTS;
if (SHOTS) mkdirSync(SHOTS, { recursive: true });
const shot = async (page: Page, name: string) => SHOTS && (await page.waitForTimeout(350), await page.screenshot({ path: join(SHOTS, `${name}.png`) }));

test('an agent on Antigravity', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(page.locator('.session'))).toBeVisible();
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByLabel('Name').fill('Orbit');
  await expect(dialog.getByRole('option', { name: 'Gemini Hydrogen' })).toBeAttached();
  await dialog.getByLabel('Model', { exact: true }).selectOption('antigravity/gemini-4-hydrogen');
  await expect(dialog.getByText('An Antigravity session')).toBeVisible();
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  const session = page.locator('.session');
  await expect(session.getByRole('heading', { name: 'Orbit' }).first()).toBeVisible();

  // it stays on its engine; what it may do is told as it is, files included
  await session.locator('.picker .trigger').click();
  await expect(session.locator('.picker .pop').getByText('Gemini Neon')).toBeVisible();
  await expect(session.locator('.picker .pop').getByText('Haiku')).toHaveCount(0);
  await shot(page, 'models');
  await page.keyboard.press('Escape');
  await session.locator('.mode .trigger').click();
  await expect(session.getByRole('menuitemradio')).toHaveCount(3);
  await expect(session.getByRole('menuitemradio', { name: /Ask first/ })).toContainText('writes files without asking');
  await shot(page, 'modes');
  await session.getByRole('menuitemradio', { name: /Plan/ }).click();
  await expect(session.locator('.mode .trigger')).toHaveText(/Plan/);

  const box = session.locator('[data-composer]');
  const say = async (t: string) => {
    await box.fill(t);
    await box.press('Enter');
  };
  // an image with a comment gets there, and is read back as it was sent
  const png = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');
  await session.locator('input[type=file]').setInputFiles({ name: 'dot.png', mimeType: 'image/png', buffer: png });
  await session.getByRole('button', { name: 'Open dot.png' }).click();
  await page.getByLabel('Comment on this image').fill('this dot');
  await page.getByLabel('Comment on this image').press('Enter');
  await say('look at it');
  await expect(session.locator('.timeline')).toContainText('You said: look at it');
  await expect(session.locator('.timeline')).toContainText('<image-comment image="1"');
  await expect(session.locator('.user').last().locator('.body')).toHaveText('look at it');
  await expect(session.locator('figcaption')).toHaveText('this dot');

  await say('this needs permission');
  const ask = page.getByRole('button', { name: /^Allow/ }).first();
  await expect(ask).toBeVisible();
  await expect(session).toContainText('npm test');
  await shot(page, 'permission');
  await ask.click();
  await expect(session.locator('.timeline')).toContainText('The tests pass.');

  await say('ask me');
  await expect(session).toContainText('Tea or coffee?');
  await shot(page, 'question');
  await session.getByText('Coffee', { exact: true }).click();
  const send = session.getByRole('button', { name: /^(Send|Answer|Submit)/ }).last();
  if (await send.isEnabled().catch(() => false)) await send.click();
  await expect(session.locator('.timeline')).toContainText('You chose');

  // nothing of it goes to the background, and it does not move to another folder
  await say('slow and steady');
  await expect(session.getByRole('button', { name: 'Stop' }).first()).toBeVisible();
  await expect(session.getByRole('button', { name: /background/i })).toHaveCount(0);
  await expect(session.locator('.timeline')).toContainText('You said: slow and steady');
  await session.getByRole('button', { name: 'More', exact: true }).click();
  await expect(session.getByRole('menuitem', { name: 'Rename' })).toBeVisible();
  await expect(session.getByRole('menuitem', { name: /Move to another folder/ })).toHaveCount(0);
  await page.keyboard.press('Escape');

  // Settings says how it is here, and what to know about it
  await page.keyboard.press('Control+,');
  const row = page.getByRole('switch', { name: 'Antigravity agents' });
  await expect(row).toHaveAttribute('aria-checked', 'true');
  await expect(page.getByText('Its agents write files without asking')).toBeVisible();
  await expect(page.getByLabel('What new Antigravity agents may do').locator('option')).toHaveCount(3);
  await row.scrollIntoViewIfNeeded();
  await shot(page, 'settings');
  await page.keyboard.press('Escape');
  // the other specs find the window without it
  await session.getByRole('button', { name: 'More', exact: true }).click();
  await session.getByRole('menuitem', { name: 'Archive agent' }).click();
  await expect(page.locator('.nav .agent', { hasText: 'Orbit' })).toHaveCount(0);
  expect(errors).toEqual([]);
});
