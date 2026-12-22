// What a person started stays as they left it while they look at something else: a shell, words not sent yet, a dialog
// half filled. Keys act on what is in front, and in a small window the agent and its tools take turns.
import { expect, test } from '@playwright/test';

test('what was started stays', async ({ page }) => {
  test.skip(!!process.env.SHOTS, 'SHOTS runs the screenshots alone');
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  // every call the page makes to nebula-core
  const calls: string[] = [];
  page.on('websocket', (ws) => ws.on('framesent', (f) => calls.push(String(f.payload))));
  const made = (method: string) => calls.filter((c) => c.includes(`"${method}"`)).length;

  await page.goto(process.env.NEBULA_E2E_URL!);
  const nav = page.locator('nav.nav');
  await expect(nav).toBeVisible();
  const create = async (name: string, first = '') => {
    await page.keyboard.press('Control+Shift+n');
    const dialog = page.getByRole('dialog', { name: 'New agent with options' });
    await dialog.getByLabel('Name').fill(name);
    await dialog.getByLabel(/^First message/).fill(first);
    await dialog.getByRole('button', { name: 'Create agent' }).click();
    await expect(page.locator('.session').getByRole('heading', { name, level: 1 })).toBeVisible();
  };
  const go = (name: string) => nav.locator('.agent', { hasText: name }).first().click();
  const tools = page.getByRole('complementary', { name: 'Tools' });
  await create('Keeper');
  await create('Asker', 'Ask me first which device to use');
  const card = page.getByRole('group', { name: 'Asker asks' });
  await expect(card).toBeVisible({ timeout: 20_000 });

  // the shell and what it printed: through another tool, another screen and the panel hidden
  await page.keyboard.press('Control+`');
  const screen = tools.locator('.xterm-rows');
  await tools.locator('.xterm').click();
  await page.waitForTimeout(600);
  await page.keyboard.type('kept=$((40+2)); echo is-$kept');
  await page.keyboard.press('Enter');
  await expect(screen).toContainText('is-42');
  await page.keyboard.press('Control+2');
  await nav.getByRole('button', { name: 'Automations' }).click();
  await expect(tools).toHaveCount(0);
  await go('Keeper');
  await tools.getByRole('tab', { name: 'Terminal' }).click();
  await expect(screen).toContainText('is-42');
  await tools.getByRole('button', { name: 'Hide the panel' }).click();
  await page.getByRole('button', { name: 'Show the tools' }).click();
  await tools.locator('.xterm').click();
  await page.keyboard.type('echo still-$kept');
  await page.keyboard.press('Enter');
  await expect(screen).toContainText('still-42');
  expect(made('term.open')).toBe(1);
  // its tab closed, it ends
  await tools.getByRole('button', { name: 'Close Terminal' }).click();
  await expect.poll(() => made('term.close')).toBe(1);

  // an answer half written, while the other agent is looked at
  await go('Asker');
  await card.getByLabel('An answer of your own').fill('The old tablet');
  await go('Keeper');
  await expect(card).toHaveCount(0);
  await go('Asker');
  await expect(card.getByLabel('An answer of your own')).toHaveValue('The old tablet');
  await card.getByLabel('An answer of your own').fill('');

  // a number pressed over Settings or a dialog is not an answer
  await page.keyboard.press('Control+,');
  await page.getByRole('heading', { name: 'General', level: 1 }).click();
  await page.keyboard.press('1');
  await page.keyboard.press('Escape');
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByRole('button', { name: 'Close' }).focus();
  await page.keyboard.press('1');
  await page.keyboard.press('Escape');
  await expect(dialog).toHaveCount(0);
  await expect(card).toBeVisible();
  await expect(card.getByRole('radio', { name: /The phone/ })).toHaveAttribute('aria-checked', 'false');
  expect(made('agent.permission')).toBe(0);

  // the commands of each engine are asked for once, and not again and again
  await page.waitForTimeout(1500);
  const asked = made('commands.list');
  await page.waitForTimeout(1500);
  expect(made('commands.list')).toBe(asked);

  // a small window: the agent first, its tools over it when asked for, and any agent chosen back in front
  await page.setViewportSize({ width: 760, height: 620 });
  await expect(card).toBeVisible();
  await expect(tools).toHaveCount(0);
  await page.getByRole('button', { name: 'Show the tools' }).click();
  await expect(tools).toBeVisible();
  await go('Keeper');
  await expect(tools).toHaveCount(0);
  await expect(page.locator('.session').getByRole('heading', { name: 'Keeper', level: 1 })).toBeVisible();
  await page.setViewportSize({ width: 1480, height: 920 });
  await expect(tools).toBeVisible();
  // who is writing as the window shrinks goes on writing
  await page.locator('textarea[data-composer]').first().fill('Half a tho');
  await page.evaluate(() => ((window as never as { left: number }).left = 0, document.addEventListener('focusout', () => (window as never as { left: number }).left++)));
  for (let i = 0; i < 8; i++) {
    await page.setViewportSize({ width: i % 2 ? 940 : 760, height: 620 });
    await page.waitForTimeout(200);
  }
  expect(await page.evaluate(() => (window as never as { left: number }).left)).toBe(0);
  await expect(page.locator('textarea[data-composer]').first()).toBeFocused();
  await page.locator('textarea[data-composer]').first().fill('');
  await page.setViewportSize({ width: 1480, height: 920 });

  // nothing left for the specs after this one
  await go('Asker');
  await card.getByRole('button', { name: 'Close without answering' }).click();
  for (const name of ['Asker', 'Keeper']) {
    await go(name);
    await page.locator('.session').getByRole('button', { name: 'More' }).first().click();
    await page.getByRole('menuitem', { name: 'Archive agent' }).click();
    await expect(nav.locator('.agent', { hasText: name })).toHaveCount(0);
  }
  // what an archived agent was still doing does not bring it back
  await page.waitForTimeout(1500);
  await expect(nav.locator('.agent', { hasText: /Asker|Keeper/ })).toHaveCount(0);
  expect(errors).toEqual([]);
});
