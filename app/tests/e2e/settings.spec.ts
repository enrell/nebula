// Models, providers, variables and connectors in Settings, and the box an agent's request for a key opens
import { mkdirSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { expect, test, type Page } from '@playwright/test';

test.skip(!!process.env.SHOTS, 'SHOTS runs the screenshots alone');
const shot = (page: Page, name: string) => (process.env.SETTINGS_SHOTS ? page.screenshot({ path: join(process.env.SETTINGS_SHOTS, `${name}.png`) }) : null);

test('models, providers, variables, connectors', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  if (process.env.SETTINGS_SHOTS) mkdirSync(process.env.SETTINGS_SHOTS, { recursive: true });
  await page.goto(process.env.NEBULA_E2E_URL!);
  // a workspace of its own
  const dir = join(mkdtempSync(join(tmpdir(), 'nebula-e2e-settings-')), 'keys');
  mkdirSync(dir);
  await page.evaluate(async (dir) => {
    const u = new URL(location.href);
    const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
    await new Promise((ok) => (ws.onopen = ok));
    await new Promise((ok) => {
      ws.onmessage = (e) => JSON.parse(e.data).id === 1 && ok(null);
      ws.send(JSON.stringify({ id: 1, method: 'workspace.open', params: { dir } }));
    });
    ws.close();
  }, dir);
  await expect(page.locator('nav.nav .folder.open').filter({ hasText: 'keys' })).toBeVisible();

  await page.keyboard.press('Control+,');
  const nav = page.getByRole('navigation', { name: 'Settings' });
  // a provider by its key: refused, then taken, and its model is in the list
  await nav.getByRole('button', { name: 'Providers' }).click();
  await shot(page, 'providers');
  await page.locator('.card', { hasText: 'DeepSeek' }).click();
  const dialog = page.getByRole('dialog', { name: 'Connect DeepSeek' });
  await dialog.getByLabel('API key').fill('bad');
  await dialog.getByRole('button', { name: 'Connect' }).click();
  await expect(dialog.getByRole('alert')).toContainText('this key was refused');
  await shot(page, 'connect');
  await dialog.getByLabel('API key').fill('sk-good');
  await dialog.getByRole('button', { name: 'Connect' }).click();
  await expect(dialog).toBeHidden();
  await expect(page.locator('.table .tr', { hasText: 'DeepSeek' })).toContainText('1 model');
  // one of the person's own: the change first, then written
  await page.locator('.card', { hasText: 'Your own' }).click();
  const own = page.getByRole('dialog');
  await own.getByLabel('Name').fill('My Studio');
  await own.getByLabel('Address').fill('http://127.0.0.1:1234/v1');
  await own.getByLabel('Model 1: id').fill('qwen3.8-27b');
  await own.getByLabel('Model 1: context').fill('128k');
  await shot(page, 'custom');
  await own.getByRole('button', { name: 'See the change' }).click();
  await expect(own.locator('.diff')).toContainText('"my-studio"');
  await expect(own.locator('.diff')).toContainText('128000');
  await shot(page, 'custom-change');
  await own.getByRole('button', { name: 'Save' }).click();
  await expect(own).toBeHidden();
  await expect(page.locator('.table .tr', { hasText: 'My Studio' })).toContainText('yours');
  await page.locator('.table .tr', { hasText: 'My Studio' }).getByRole('button', { name: 'Remove' }).click();
  await expect(own.locator('.diff .del').first()).toBeVisible();
  await own.getByRole('button', { name: 'Remove', exact: true }).click();
  await expect(page.locator('.table .tr', { hasText: 'My Studio' })).toHaveCount(0);

  // the models: what they take and cost; the star puts one first
  await nav.getByRole('button', { name: 'Models' }).click();
  const deepseek = page.locator('.models .tr', { hasText: 'DeepSeek Flash' });
  await expect(deepseek).toContainText('1.0M');
  await expect(deepseek).toContainText('393k');
  await expect(deepseek).toContainText('0.15 / 0.6');
  await deepseek.getByRole('button', { name: 'Star DeepSeek Flash' }).click();
  await expect(page.locator('.models .tr').first()).toContainText('DeepSeek Flash');
  await shot(page, 'models');
  await page.getByRole('radio', { name: 'Starred' }).click();
  await expect(page.locator('.models .tr')).toHaveCount(1);

  // a connector: on in this mode, signed in to for opencode
  await nav.getByRole('button', { name: 'Connectors' }).click();
  // each command of the machine says how it is as soon as it answers: a slow one keeps no other waiting
  for (const n of ['opencode', 'OpenSSH']) await expect(page.locator('.tr.tools', { hasText: n }).getByText('Ready')).toBeVisible({ timeout: 3000 });
  await page.locator('.card', { hasText: 'Higgsfield' }).click();
  const conn = page.getByRole('region', { name: 'Higgsfield' });
  await expect(conn.getByRole('switch', { name: 'Ask before each use' })).toHaveAttribute('aria-checked', 'true');
  await expect(conn).toContainText("Off in this workspace's mode");
  await conn.getByRole('button', { name: 'Investigation' }).click();
  await conn.getByRole('button', { name: 'Sign in', exact: true }).click();
  const signin = page.getByRole('dialog', { name: 'Connect Higgsfield' });
  const popup = page.waitForEvent('popup');
  await signin.getByRole('button', { name: 'Sign in' }).click();
  await (await popup).close();
  await expect(signin).toContainText('ABCD-1234');
  await shot(page, 'signin');
  await expect(signin).toBeHidden({ timeout: 15_000 });
  await expect(conn).toContainText('connected');
  await shot(page, 'connectors');
  await conn.getByRole('button', { name: 'Remove Higgsfield' }).click();
  await conn.getByRole('button', { name: 'Remove Higgsfield for good' }).click();
  await expect(conn).toHaveCount(0);

  // variables
  await nav.getByRole('button', { name: 'Variables' }).click();
  await page.getByLabel('Variable name').fill('E2E_ONE');
  await page.getByLabel('Variable value').fill('sk-e2e-0123456789abcdef1234');
  await page.getByRole('button', { name: 'Add', exact: true }).click();
  const one = page.locator('.table .tr', { hasText: 'E2E_ONE' });
  await expect(one).toContainText('••••••••1234');
  await one.getByRole('button', { name: 'Show the value of E2E_ONE' }).click();
  await expect(one).toContainText('sk-e2e-0123456789abcdef1234');
  await shot(page, 'variables');
  await page.keyboard.press('Escape');

  // an agent asks for a key: a box over the page that does not take what is being typed
  await page.keyboard.press('Control+Shift+n');
  const create = page.getByRole('dialog', { name: 'New agent with options' });
  await create.getByLabel('Name').fill('Key user');
  await create.getByLabel('Model', { exact: true }).selectOption('opencode/big-pickle');
  await create.getByLabel(/^First message/).fill('this needs the key E2E_ASKED');
  await create.getByRole('button', { name: 'Create agent' }).click();
  const ask = page.getByRole('form', { name: /asks for E2E_ASKED/ });
  await expect(ask).toContainText('It only needs to read');
  await expect(ask.getByLabel('Value of E2E_ASKED')).not.toBeFocused();
  await shot(page, 'ask');
  await ask.getByLabel('Value of E2E_ASKED').fill('secret-of-mine');
  await ask.getByRole('button', { name: 'Save' }).click();
  await expect(ask).toHaveCount(0);
  await expect(page.locator('.session')).toContainText('E2E_ASKED is saved', { timeout: 20_000 });
  await expect(page.locator('.session')).not.toContainText('secret-of-mine');
  expect(errors).toEqual([]);
});
