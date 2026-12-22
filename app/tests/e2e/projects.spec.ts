// Several workspaces open at once: an agent goes on in the one that is not in view, the sidebar shows them all, and a
// click on an agent brings its workspace into view.
import { mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { expect, test } from '@playwright/test';

test('two workspaces', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  const [first, other] = ['shop', 'billing'].map((n) => join(dirname(process.env.NEBULA_E2E_WS!), n));
  for (const d of [first, other]) mkdirSync(d, { recursive: true });
  await page.goto(process.env.NEBULA_E2E_URL!);
  // what the other tests left open is closed
  await page.evaluate(async (dir) => {
    const u = new URL(location.href);
    const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
    await new Promise((ok) => (ws.onopen = ok));
    const call = (method: string, params: object) => new Promise<{ projects: { dir: string }[] }>((ok) => {
      ws.onmessage = (e) => JSON.parse(e.data).id === 1 && ok(JSON.parse(e.data).result);
      ws.send(JSON.stringify({ id: 1, method, params }));
    });
    for (const p of (await call('app.snapshot', {})).projects) await call('workspace.close', { dir: p.dir });
    await call('workspace.open', { dir });
    ws.close();
  }, first);
  await expect(page.locator('nav.nav .folder.open')).toHaveText(['shop']);
  const nav = page.locator('nav.nav');
  const create = async (name: string, message: string) => {
    await page.keyboard.press('Control+Shift+n');
    const dialog = page.getByRole('dialog', { name: 'New agent with options' });
    await dialog.getByLabel('Name').fill(name);
    await dialog.getByLabel('Model', { exact: true }).selectOption('claude/haiku');
    await dialog.getByLabel(/^First message/).fill(message);
    await dialog.getByRole('button', { name: 'Create agent' }).click();
    await expect(dialog).toBeHidden();
  };
  await create('Slow one', 'work slowly');
  await expect(nav.getByRole('button', { name: /Slow one/ })).toBeVisible();

  // the other folder, by its path
  await nav.getByRole('button', { name: 'New agent' }).click();
  await page.locator('.home .pbtn').last().click();
  await page.locator('.home .browse input').first().fill(other);
  await page.locator('.home .browse').getByRole('button', { name: /^Open/ }).last().click();
  await expect(nav.getByRole('button', { name: 'billing', exact: true })).toBeVisible();
  await expect(nav.getByRole('button', { name: 'billing', exact: true })).toHaveAttribute('aria-current', 'true');
  const slow = nav.getByRole('button', { name: /Slow one/ });
  await expect(slow.locator('.pulse')).toBeVisible();
  await create('Asker', 'ask me which one');
  await expect(page.locator('.session .ask')).toBeVisible();
  if (process.env.CLAUDE_SHOTS) await page.screenshot({ path: join(process.env.CLAUDE_SHOTS, 'projects.png') });

  // a click on the other workspace's agent brings it into view, with its conversation; the title still counts who waits
  await slow.click();
  await expect(page.locator('.session h1').first()).toHaveText('Slow one');
  await expect(page.locator('.session .timeline')).toContainText('work slowly');
  await expect(page).toHaveTitle(/^\(1\) nebula — shop/);
  await expect(nav.getByRole('button', { name: /Asker/ })).toContainText('Needs you');
  // the next one waiting is in the other workspace
  await page.keyboard.press('Control+j');
  await expect(page.locator('.session .ask')).toBeVisible();
  await page.locator('.session .ask').getByRole('radio').first().click();

  // closing one with an agent at work asks first
  await nav.getByRole('button', { name: 'shop', exact: true }).hover();
  await nav.getByRole('button', { name: 'Close shop' }).click();
  await page.getByRole('button', { name: 'Close anyway' }).click();
  await expect(nav.getByRole('button', { name: 'Close shop' })).toHaveCount(0);
  await expect(page.locator('.session h1').first()).toHaveText('Asker');
  // and opens again where it was
  await nav.getByRole('button', { name: 'shop', exact: true }).click();
  await expect(nav.getByRole('button', { name: /Slow one/ })).toBeVisible();
  expect(errors).toEqual([]);
});
