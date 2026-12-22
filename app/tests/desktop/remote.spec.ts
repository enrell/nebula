// The desktop app opening a workspace on another machine over SSH: nebula-core starts there, the UI talks to it
// through the tunnel, and disconnecting ends it. Driven through the webview's debugging port like desktop.spec.ts.
// NEBULA_DESKTOP_CDP: the port's URL; NEBULA_REMOTE_HOST: an SSH host with nebula-core installed whose nebula settings
// attach to the fake opencode; NEBULA_REMOTE_DIR: a folder there.

import { chromium, expect, test } from '@playwright/test';

test('a workspace on another machine over SSH', async () => {
  const host = process.env.NEBULA_REMOTE_HOST!;
  const dir = process.env.NEBULA_REMOTE_DIR!;
  const browser = await chromium.connectOverCDP(process.env.NEBULA_DESKTOP_CDP!);
  const page = browser.contexts()[0].pages()[0];
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  const shot = (name: string) => page.screenshot({ path: `${process.env.NEBULA_DESKTOP_SHOTS ?? '.'}/remote-${name}.png` });

  await expect(page.getByRole('heading', { name: 'What should we work on?' })).toBeVisible({ timeout: 30_000 });
  const machine = page.locator('.pick .pbtn').first();
  const folder = page.locator('.pick .pbtn').nth(1);
  await machine.click();
  await page.getByLabel('SSH host').fill(host);
  await shot('welcome');
  await page.getByRole('button', { name: 'Connect', exact: true }).click();
  await expect(machine).toContainText(host, { timeout: 60_000 });
  await expect(folder).toBeEnabled({ timeout: 60_000 });
  await folder.click();
  // the folders there, browsed: a path typed in the filter goes there, then that folder is opened
  const folders = page.locator('.browser');
  await expect(folders.locator('.crumb').first()).toBeVisible({ timeout: 20_000 });
  await page.getByLabel('Filter folders, or type a path').fill(dir);
  await page.getByLabel('Filter folders, or type a path').press('Enter');
  await expect(folders.locator('.foot .mono')).toHaveText(dir);
  await shot('folders');
  await folders.getByRole('button', { name: /Open this folder/ }).click();
  await expect(page.locator('.ws .host')).toHaveText(host, { timeout: 30_000 });
  await expect(page.locator('.server')).toContainText('opencode');
  await expect(page).toHaveTitle(new RegExp(`nebula — .+ on ${host}$`));

  // an agent there: its answer streams back through the tunnel
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByLabel('Name').fill('Login and session');
  await dialog.getByLabel(/^Goal/).fill("Why the scraper's refresh returns 401 after ten minutes");
  await dialog.getByLabel(/^First message/).fill('The scraper refresh fails with 401 after ten minutes. Find out why.');
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  const session = page.getByRole('region', { name: 'A · Login and session' });
  await expect(session.locator('.text .md').last()).toContainText('x-device-sig', { timeout: 30_000 });
  await expect(page.locator('.nav .agent').first()).toHaveAttribute('title', /x-device-sig/, { timeout: 30_000 });
  await shot('agents');

  // back to this machine
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill(`disconnect from ${host}`);
  await page.keyboard.press('Enter');
  await expect(machine).toContainText('Local', { timeout: 20_000 });
  await machine.click();
  await expect(page.locator('.pick .pop button', { hasText: host })).toBeVisible(); // remembered for next time
  expect(errors).toEqual([]);
  await browser.close();
});
