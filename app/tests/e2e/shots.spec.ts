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
  test.setTimeout(180_000);
  const shot = (name: string) => page.screenshot({ path: `${dir}/${name}.png` });
  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(page.getByRole('heading', { name: 'What should we work on?' })).toBeVisible();
  await page.waitForTimeout(800);
  await shot('00-home');

  const a = (await core(page, 'agent.create', { name: 'Login and session', goal: "Why the scraper's refresh returns 401 after ten minutes", prompt: 'The scraper refresh fails with 401 after ten minutes. Find out why.' })) as { session: string };
  await core(page, 'agent.create', { name: 'Native library', goal: 'How libsession.so computes x-device-sig (ghidra)', prompt: 'Find where x-device-sig is built in libsession.so.' });
  const c = (await core(page, 'agent.create', { name: 'Load and production', goal: 'Success rate before and after the fix (load test, grafana)', prompt: 'Run the 15-minute load test through the proxy.' })) as { session: string };
  const d = (await core(page, 'agent.create', { name: 'Anti-tamper', goal: 'Which checks run at startup, and what each one reads' })) as { session: string };
  await page.waitForTimeout(6000);
  await core(page, 'playbook.start', { session: a.session, id: 'review' });
  await page.waitForTimeout(4000);
  await core(page, 'agent.prompt', { session: c.session, text: 'Then push the branch with the fix (needs permission).' });
  await core(page, 'agent.prompt', { session: d.session, text: 'Launch two subagents to find the signing key and capture the refresh.' });
  await page.waitForTimeout(5000);

  await page.locator('.nav .agent').first().click();
  await page.waitForTimeout(700);
  await shot('01-agent-live');
  await page.locator('.nav .agent').nth(1).click();
  const b = page.getByRole('region', { name: /^B · / });
  await b.getByRole('button', { name: 'Add to the message' }).click();
  await page.getByRole('menuitemcheckbox', { name: /Login and session/ }).click();
  await page.waitForTimeout(300);
  await shot('02-composer-menu');
  await page.getByLabel('Message to B · Native library').click();
  await page.getByLabel('Message to B · Native library').fill('Check the key derivation on the emulator before you call it confirmed.');
  await page.locator('.nav .agent').nth(2).click();
  await page.waitForTimeout(700);
  await shot('03-permission');

  await page.locator('.nav .agent').nth(3).click();
  await page.waitForTimeout(700);
  await shot('04-subagents');
  await page.locator('.subrow').first().click();
  await page.waitForTimeout(600);
  await shot('05-subagent');
  await page.keyboard.press('Escape');

  await page.locator('.nav .agent').first().click();
  await page.getByRole('button', { name: 'Open a tool' }).click();
  await page.waitForTimeout(400);
  await shot('06-tools');
  await page.keyboard.press('Control+2');
  await page.waitForTimeout(500);
  await shot('07-case');
  await page.getByRole('button', { name: 'Use the whole window' }).click();
  await page.waitForTimeout(400);
  await shot('08-case-whole');
  await page.keyboard.press('Control+3');
  await page.locator('button.tr', { hasText: '/v2/feed' }).click();
  await page.waitForTimeout(400);
  await shot('09-requests');
  await page.keyboard.press('Control+4');
  await page.waitForTimeout(500);
  await page.locator('.chart svg').first().hover({ position: { x: 380, y: 60 } });
  await shot('10-tests');
  await page.keyboard.press('Control+5');
  await page.waitForTimeout(800);
  await shot('11-review');
  await page.getByRole('button', { name: 'Back beside the agent' }).click();
  await page.keyboard.press('Control+p');
  await page.keyboard.type('refresh');
  await page.keyboard.press('Enter');
  await page.waitForTimeout(500);
  await shot('12-files');
  await page.keyboard.press('Control+`');
  await page.waitForTimeout(800);
  await page.locator('.xterm').click();
  await page.keyboard.type('ls -la');
  await page.keyboard.press('Enter');
  await page.waitForTimeout(800);
  await shot('13-terminal');

  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('start');
  await page.waitForTimeout(300);
  await shot('14-palette');
  await page.keyboard.press('Escape');
  await page.keyboard.press('Control+Shift+n');
  await page.waitForTimeout(300);
  await shot('15-new-agent');
  await page.keyboard.press('Escape');

  await page.locator('.nav').getByRole('button', { name: 'Automations' }).click();
  await core(page, 'automations.put', { automation: { id: '', name: 'Morning recap', prompt: 'Read the case catalog and write a recap.', schedule: { kind: 'weekdays', time: '09:00' }, workspace: '', enabled: true, created: 0, by: '', runs: [] } });
  await core(page, 'automations.put', { automation: { id: '', name: 'Nightly load test', prompt: 'Run the load test against staging.', schedule: { kind: 'daily', time: '02:00' }, workspace: '', enabled: false, created: 0, by: '', runs: [] } });
  await page.waitForTimeout(600);
  await shot('16-automations');
  await page.locator('.nav').getByRole('button', { name: 'Code Review' }).click();
  await page.waitForTimeout(2500);
  await shot('17-code-review');
  await page.keyboard.press('Control+,');
  await page.getByRole('button', { name: 'Connectors' }).click();
  await page.waitForTimeout(2500);
  await shot('18-settings');
  await page.getByRole('button', { name: 'Appearance' }).click();
  await page.getByRole('button', { name: 'Advanced' }).click();
  await page.waitForTimeout(300);
  await shot('24-settings-appearance');
  await page.getByRole('button', { name: 'Session history' }).click();
  await page.waitForTimeout(700);
  await shot('25-settings-history');
  await page.keyboard.press('Escape');
  await page.locator('.nav').getByRole('button', { name: 'New investigation' }).click();
  await page.waitForTimeout(500);
  await shot('19-new-investigation');
  await page.keyboard.press('Escape');

  // opencode sessions from before, to resume; then moving an agent to another folder
  const fake = process.env.NEBULA_E2E_FAKE!;
  const ws = process.env.NEBULA_E2E_WS!;
  for (const [title, directory] of [['Token expiry, by hand', ws], ['Old scraper run', ws], ['Bundle diff of the web app', '/home/me/code/web-app']]) {
    const r = await (await fetch(`${fake}/api/session`, { method: 'POST', body: JSON.stringify({ location: { directory } }) })).json();
    await fetch(`${fake}/api/session/${r.data.id}`, { method: 'PATCH', body: JSON.stringify({ title }) });
  }
  await page.keyboard.press('Control+n');
  await expect(page.locator('.resume .rrow')).toHaveCount(2);
  await page.waitForTimeout(500);
  await shot('21-home-resume');
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('resume a session');
  await page.keyboard.press('Enter');
  await page.getByRole('dialog', { name: 'Resume a session' }).getByRole('radio', { name: 'Every folder' }).click();
  await page.waitForTimeout(400);
  await shot('22-resume-dialog');
  await page.keyboard.press('Escape');
  await page.locator('.nav .agent').first().click();
  await page.getByRole('button', { name: 'More' }).first().click();
  await page.getByRole('menuitem', { name: /Move to another folder/ }).click();
  await page.waitForTimeout(500);
  await shot('23-move-agent');
  await page.keyboard.press('Escape');
  // the composer's menus, a background command, tool calls folded
  const box = page.locator('textarea[data-composer]').first();
  await box.fill('/');
  await page.waitForTimeout(300);
  await shot('26-composer-commands');
  await box.fill('Compare @refr');
  await page.waitForTimeout(500);
  await shot('27-composer-files');
  await box.fill('Run the ramp in the background.');
  await box.press('Enter');
  await page.locator('.bg .job').first().getByRole('button', { name: 'Output' }).click({ timeout: 15_000 });
  await page.waitForTimeout(2500);
  await shot('28-background');
  await core(page, 'settings.set', { settings: { ...((await core(page, 'app.snapshot')) as { settings: { appearance?: object } }).settings, appearance: { density: 'compact' } } });
  await page.waitForTimeout(600);
  await shot('29-compact-tools');

  await core(page, 'settings.set', { settings: { ...((await core(page, 'app.snapshot')) as { settings: object }).settings, theme: 'light' } });
  await page.reload();
  await expect(page.locator('html')).toHaveAttribute('data-theme', 'light');
  await page.locator('.nav .agent').first().click();
  await page.waitForTimeout(900);
  await shot('20-agent-light');
  await core(page, 'settings.set', { settings: { ...((await core(page, 'app.snapshot')) as { settings: object }).settings, theme: 'dark' } });
});
