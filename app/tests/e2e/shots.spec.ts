// Screenshots of every screen with an investigation in progress, for design review and the README:
//   SHOTS=/some/dir bunx playwright test shots
// Skipped unless SHOTS names a folder.

import { expect, test, type Page } from '@playwright/test';

const dir = process.env.SHOTS;
test.skip(!dir, 'set SHOTS to a folder to take the screenshots');

async function core(page: Page, method: string, params: Record<string, unknown> = {}) {
  return page.evaluate(
    ([m, p]) =>
      new Promise((resolve, reject) => {
        const u = new URL(location.href);
        const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
        ws.onopen = () => ws.send(JSON.stringify({ id: 1, method: m, params: p }));
        ws.onmessage = (e) => {
          const d = JSON.parse(e.data);
          if (d.id !== 1) return;
          ws.close();
          if (d.error) reject(new Error(d.error));
          else resolve(d.result);
        };
      }),
    [method, params] as const,
  );
}

test('screens', async ({ page }) => {
  test.setTimeout(120_000);
  const shot = (name: string) => page.screenshot({ path: `${dir}/${name}.png` });
  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(page.getByRole('heading', { name: 'Open your first agent' })).toBeVisible();
  await shot('00-no-agents');

  const a = (await core(page, 'agent.create', { name: 'Login and session', goal: "Why the scraper's refresh returns 401 after ten minutes", prompt: 'The scraper refresh fails with 401 after ten minutes. Find out why.' })) as { session: string };
  const b = (await core(page, 'agent.create', { name: 'Native library', goal: 'How libsession.so computes x-device-sig (ghidra)', prompt: 'Find where x-device-sig is built in libsession.so.' })) as { session: string };
  const c = (await core(page, 'agent.create', { name: 'Load and production', goal: 'Success rate before and after the fix (load test, grafana)', prompt: 'Run the 15-minute load test through the proxy.' })) as { session: string };
  await core(page, 'agent.create', { name: 'Anti-tamper', goal: 'Which checks run at startup, and what each one reads' });
  await page.waitForTimeout(6000);
  await core(page, 'playbook.start', { session: a.session, id: 'review' });
  await page.waitForTimeout(4000);
  await core(page, 'agent.prompt', { session: c.session, text: 'Then push the branch with the fix (needs permission).' });
  await page.waitForTimeout(3500);

  await page.locator('.sidebar .card').first().click();
  await page.waitForTimeout(600);
  await shot('01-agents');
  await page.locator('.sidebar .card').nth(1).click();
  await page.getByRole('region', { name: /^B · / }).locator('.chips .share', { hasText: 'Login and session' }).click();
  await page.getByLabel('Message to B · Native library').fill('Check the key derivation on the emulator before you call it confirmed.');
  await page.waitForTimeout(400);
  await shot('02-agent-b-composer');
  await page.locator('.sidebar .card').nth(2).click();
  await page.waitForTimeout(600);
  await shot('03-agent-c-permission');

  await page.keyboard.press('Control+2');
  await page.waitForTimeout(500);
  await shot('04-case');
  await page.keyboard.press('Control+3');
  await page.locator('button.tr', { hasText: '/v2/feed' }).click();
  await page.waitForTimeout(400);
  await shot('05-requests');
  await page.keyboard.press('Control+4');
  await page.waitForTimeout(500);
  await page.locator('.card svg').first().hover({ position: { x: 380, y: 60 } });
  await shot('06-tests');
  await page.keyboard.press('Control+5');
  await page.waitForTimeout(800);
  await shot('07-review');
  await page.keyboard.press('Control+1');
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('start');
  await page.waitForTimeout(300);
  await shot('08-palette');
  await page.keyboard.press('Escape');
  await page.keyboard.press('Control+Shift+n');
  await page.waitForTimeout(300);
  await shot('09-new-agent');
  await page.keyboard.press('Escape');

  await core(page, 'settings.set', { settings: { ...((await core(page, 'app.snapshot')) as { settings: object }).settings, theme: 'light' } });
  await page.reload();
  await expect(page.locator('html')).toHaveAttribute('data-theme', 'light');
  await page.locator('.sidebar .card').first().click();
  await page.waitForTimeout(800);
  await shot('10-agents-light');
  await page.keyboard.press('Control+2');
  await page.waitForTimeout(500);
  await shot('11-case-light');

  await core(page, 'settings.set', { settings: { ...((await core(page, 'app.snapshot')) as { settings: object }).settings, theme: 'dark' } });
  await core(page, 'workspace.close');
  await page.reload();
  await expect(page.locator('.browser .item').first()).toBeVisible();
  await page.locator('.browser .item').first().hover();
  await page.waitForTimeout(300);
  await shot('12-folders');
  void b;
});
