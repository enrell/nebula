// The desktop app itself (Tauri, WebView2 or WebKitGTK), driven through the webview's debugging port: the UI talks to
// the core over Tauri's IPC here, not over the WebSocket the browser tests use. NEBULA_DESKTOP_CDP is the port's URL;
// the app was started with a folder to open and settings that attach to the fake opencode.

import { chromium, expect, test } from '@playwright/test';

test('the desktop app runs an agent through Tauri', async () => {
  const browser = await chromium.connectOverCDP(process.env.NEBULA_DESKTOP_CDP!);
  const page = browser.contexts()[0].pages()[0];
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  await expect(page.locator('.server')).toContainText('opencode', { timeout: 30_000 });
  expect(await page.evaluate(() => '__TAURI_INTERNALS__' in window)).toBe(true);
  const shot = (name: string) => page.screenshot({ path: `${process.env.NEBULA_DESKTOP_SHOTS ?? '.'}/desktop-${name}.png` });

  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByLabel('Name').fill('Login and session');
  await dialog.getByLabel(/^Goal/).fill("Why the scraper's refresh returns 401 after ten minutes");
  await dialog.getByLabel(/^First message/).fill('The scraper refresh fails with 401 after ten minutes. Find out why.');
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  const session = page.getByRole('region', { name: 'A · Login and session' });
  await expect(session.locator('.text .md').last()).toContainText('x-device-sig', { timeout: 30_000 });
  await expect(page.locator('.nav .agent.on')).toHaveAttribute('title', /x-device-sig/, { timeout: 30_000 });
  await shot('agents');

  await page.keyboard.press('Control+2');
  await expect(page.locator('.row', { has: page.locator('.key', { hasText: /^access_token$/ }) })).toBeVisible();
  await shot('case');
  expect(errors).toEqual([]);
  await browser.close();
});
