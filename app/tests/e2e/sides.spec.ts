// The two sides of the window: made wider and narrower, closed and opened, and as they were left when it opens again
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { expect, test, type Page } from '@playwright/test';

const SHOTS = process.env.SIDES_SHOTS;
if (SHOTS) mkdirSync(SHOTS, { recursive: true });
const shot = async (page: Page, name: string) => SHOTS && (await page.waitForTimeout(300), await page.screenshot({ path: join(SHOTS, `${name}.png`) }));

test('the sides of the window', async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await page.goto(process.env.NEBULA_E2E_URL!);
  const nav = page.locator('.nav');
  const session = page.locator('.session');
  // an agent to look at, when the others left none
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(session)).toBeVisible();
  await page.keyboard.press('Control+n');
  await page.locator('.home textarea, main textarea').first().fill('Look at the sides');
  await page.keyboard.press('Enter');
  await expect(session).toBeVisible();
  const width = async (l = nav) => Math.round((await l.boundingBox())!.width);
  const pull = async (label: string, dx: number) => {
    const b = (await page.getByRole('separator', { name: label }).boundingBox())!;
    const [x, y] = [b.x + b.width / 2, b.y + 300];
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x + dx / 2, y);
    await page.mouse.move(x + dx, y, { steps: 4 });
    await page.mouse.up();
  };
  const own = await width();
  await pull('Resize the navigation', 90);
  expect(await width()).toBe(own + 90);
  await shot(page, 'nav-wide');
  // the arrows do the same, and it has a least width
  await page.getByRole('separator', { name: 'Resize the navigation' }).focus();
  await page.keyboard.press('ArrowLeft');
  expect(await width()).toBe(own + 74);
  await pull('Resize the navigation', -(own + 74 - 150));
  expect(await width()).toBe(190);

  const panel = page.locator('.panel');
  if (!(await panel.isVisible())) await page.keyboard.press('Control+Backslash');
  await expect(panel).toBeVisible();
  await page.waitForTimeout(300);
  const was = await width(panel);
  await pull('Resize the tools', 120);
  expect(await width(panel)).toBe(was - 120);
  // the agent keeps its room, however wide the tools are asked to be
  await pull('Resize the tools', -900);
  expect(await width(session)).toBeGreaterThanOrEqual(420);
  await page.getByRole('separator', { name: 'Resize the tools' }).dblclick();
  expect(await width(panel)).toBe(was);

  // closed with its button, opened with the one that stays; then with the keys
  await page.getByRole('button', { name: 'Hide the navigation' }).click();
  await expect(nav).toBeHidden();
  expect((await session.boundingBox())!.x).toBe(0);
  const back = page.getByRole('button', { name: /^Show the navigation/ });
  const crumb = (await session.locator('.crumb-ws').boundingBox())!;
  const at = (await back.boundingBox())!;
  expect(at.x + at.width).toBeLessThanOrEqual(crumb.x);
  await shot(page, 'nav-closed');
  for (const [b, n] of [['Automations', 'automations']] as const) {
    await page.keyboard.press('Control+k');
    await page.keyboard.type(b);
    await page.keyboard.press('Enter');
    await shot(page, `nav-closed-${n}`);
  }
  // as it was left
  await page.reload();
  await expect(back).toBeVisible();
  await expect(nav).toBeHidden();
  await back.click();
  await expect(nav).toBeVisible();
  expect(await width()).toBe(190);
  await page.keyboard.press('Control+Shift+Backslash');
  await expect(nav).toBeHidden();
  await page.keyboard.press('Control+Shift+Backslash');
  await expect(nav).toBeVisible();
  // pulled to nearly nothing, it closes; opened again it has the width it had
  await pull('Resize the navigation', -160);
  await expect(nav).toBeHidden();
  await back.click();
  await expect(nav).toBeVisible();
  await page.getByRole('separator', { name: 'Resize the navigation' }).dblclick();
  expect(await width()).toBe(own);

  // the tools over the whole window: the way back to the navigation is over them, and covers nothing
  await page.getByRole('button', { name: 'Hide the navigation' }).click();
  await page.getByRole('button', { name: 'Use the whole window' }).click();
  const tab = (await panel.locator('.tab').first().boundingBox())!;
  expect(at.x + at.width).toBeLessThanOrEqual(tab.x);
  await shot(page, 'nav-closed-expanded');
  await page.getByRole('button', { name: 'Back beside the agent' }).click();
  await back.click();
  await page.evaluate(() => localStorage.removeItem('nebula.sides'));
});
