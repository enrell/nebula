// An agent on Claude Code in the window: its model, what it may do, a permission, a question with options, a plan, the
// context meter, and a subagent's conversation. Against the stand-in for Claude Code (tests/fake-claude.mjs).
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { expect, test, type Page } from '@playwright/test';

test.describe.configure({ mode: 'serial' });
const SHOTS = process.env.CLAUDE_SHOTS;
if (SHOTS) mkdirSync(SHOTS, { recursive: true });
const shot = async (page: Page, name: string) => SHOTS && (await page.waitForTimeout(350), await page.screenshot({ path: join(SHOTS, `${name}.png`) }));

test('an agent on Claude Code', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(page.locator('.session'))).toBeVisible();
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByLabel('Name').fill('Reader');
  await expect(dialog.getByRole('option', { name: 'Haiku 5.5' })).toBeAttached();
  await dialog.getByLabel('Model', { exact: true }).selectOption('claude/haiku');
  await expect(dialog.getByText('a Claude Code session')).toBeVisible();
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  const session = page.locator('.session');
  await expect(session.getByRole('heading', { name: 'Reader' }).first()).toBeVisible();

  // it stays on its engine, so it chooses among Claude's models; what it may do has its own menu
  await session.locator('.picker .trigger').click();
  await expect(session.locator('.picker .pop').getByText('Sonnet 5.6')).toBeVisible();
  await expect(session.locator('.picker .pop').getByText('opencode')).toHaveCount(0);
  await shot(page, 'models');
  await page.keyboard.press('Escape');
  await session.getByTitle('It asks before it changes a file or runs a command').click();
  await shot(page, 'modes');
  await session.getByRole('menuitemradio', { name: /Edit files/ }).click();
  await expect(session.locator('.mode .trigger')).toHaveText(/Edit files/);

  const box = session.locator('.composer textarea, textarea').last();
  const say = async (t: string) => {
    await box.fill(t);
    await box.press('Enter');
  };
  await say('this needs permission');
  await expect(session.locator('.perm')).toContainText('git push');
  await shot(page, 'permission');
  await session.getByRole('button', { name: /Allow once/ }).click();
  await expect(session.locator('.perm')).toHaveCount(0);

  // two calls at once: one question after the other, and none is lost
  await say('two at once');
  for (const command of ['make first', 'make second']) {
    await expect(session.locator('.perm')).toContainText(command);
    await session.getByRole('button', { name: /Allow once/ }).click();
  }
  await expect(session.locator('.text').last()).toContainText('Both are done.');

  // its thinking counts from its start; without words there is nothing to open
  await say('think');
  await expect(session.locator('.reasoning .shine')).toBeVisible();
  const thought = session.locator('.reasoning .row').last();
  await expect(thought).toHaveText(/Thought\s*for 1\.\d s/);
  await thought.click();
  await expect(session.locator('.thought')).toContainText('The rounding is off by one.');
  await shot(page, 'thought');
  await say('think quietly');
  await expect(session.locator('.reasoning')).toHaveCount(2);
  await expect(session.locator('.reasoning .row').last()).toBeDisabled();

  // a command that holds it: a hint beside it while it runs, and nothing above the composer
  await say('wait for the build');
  await expect(session.locator('.tool .hint')).toHaveCSS('opacity', '1');
  await expect(session.locator('.bg')).toHaveCount(0);
  await shot(page, 'held');
  await box.press('Control+b');
  await expect(session.locator('.hint')).toHaveCount(0);
  await expect(session.locator('.text').last()).toContainText('It builds by itself now.');

  await session.locator('.mode .trigger').click();
  await session.getByRole('menuitemradio', { name: /YOLO/ }).click();
  await expect(session.locator('.mode .trigger')).toHaveText(/YOLO/);
  await shot(page, 'yolo');

  await say('ask me what to use');
  const ask = session.locator('.ask');
  await expect(ask).toBeVisible();
  await shot(page, 'question');
  await ask.getByRole('radio').first().click();
  await expect(ask).toHaveCount(0);

  await say('present a plan');
  const plan = session.locator('.plan');
  await expect(plan.getByRole('button', { name: 'Start the work' })).toBeVisible();
  await shot(page, 'plan');
  await plan.getByRole('button', { name: 'Start the work' }).click();
  await expect(plan).toHaveCount(0);

  await expect(session.getByRole('button', { name: /^Context: \d+% used/ })).toBeVisible();
  await session.getByRole('button', { name: /^Context/ }).click();
  await expect(session.getByRole('dialog', { name: 'Context' })).toContainText('Messages');
  await shot(page, 'context');
  await page.keyboard.press('Escape');
  await session.locator('.head').click({ position: { x: 400, y: 10 } });

  await say('use a subagent');
  await session.locator('.subrow').last().click();
  await expect(page.locator('section.sub')).toContainText('Claude Code runs its subagents by itself');
  await shot(page, 'subagent');
  expect(errors).toEqual([]);
});

test('a question with options from opencode', async ({ page }) => {
  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(page.locator('.session'))).toBeVisible();
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByLabel('Name').fill('Asker');
  await dialog.getByLabel(/^First message/).fill('Ask me first which device to use');
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  const ask = page.locator('.session .ask');
  await expect(ask).toContainText('Which device should it use?');
  await shot(page, 'opencode-question');
  // by its number
  await page.locator('.session h1').first().click();
  await page.evaluate(() => (document.activeElement as HTMLElement)?.blur());
  await page.keyboard.press('2');
  await expect(ask).toHaveCount(0);
  const meter = page.getByRole('button', { name: 'Context: 24% used' });
  await expect(meter).toBeVisible();
  await meter.click();
  await expect(page.getByRole('dialog', { name: 'Context' })).toContainText('Files read');
});
