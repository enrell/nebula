// What an agent writes, as it comes: Markdown from its first word, at an even pace, with the end in view until the
// person scrolls up. Then the small things around it: copying, going back to the end, what was sent before, and all
// of it still when Appearance asks for less motion.
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { expect, test, type Page } from '@playwright/test';

const SHOTS = process.env.FLOW_SHOTS;
if (SHOTS) mkdirSync(SHOTS, { recursive: true });
const shot = async (page: Page, name: string) => SHOTS && (await page.screenshot({ path: join(SHOTS, `${name}.png`) }));

test('words that flow', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  await page.setViewportSize({ width: 1480, height: 640 });
  await page.goto(process.env.NEBULA_E2E_URL!);
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(page.locator('.session'))).toBeVisible();
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await dialog.getByLabel('Name').fill('Flow');
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  const session = page.locator('.session');
  await expect(session.getByRole('heading', { name: 'Flow' }).first()).toBeVisible();
  const box = session.locator('.composer textarea').last();
  const say = async (t: string) => {
    await box.fill(t);
    await box.press('Enter');
  };

  // every frame: how much of the answer shows, and whether a mark of Markdown shows as a character
  await page.evaluate(() => {
    const seen: { n: number; raw: boolean }[] = ((window as never as { seen: unknown }).seen = [] as { n: number; raw: boolean }[]);
    const look = () => {
      const el = document.querySelector('.session .text .md[aria-busy]');
      if (el) seen.push({ n: el.textContent!.length, raw: /\*\*|`/.test(el.textContent!) });
      requestAnimationFrame(look);
    };
    look();
  });
  await say('Why does the refresh fail with 401?');
  await expect(session.locator('.timeline .text .code-box')).toHaveCount(1);
  await shot(page, 'writing');
  await expect(session.locator('.timeline .text .md[aria-busy]')).toHaveCount(0);
  const seen = await page.evaluate(() => (window as never as { seen: { n: number; raw: boolean }[] }).seen);
  expect(seen.filter((s) => s.raw)).toEqual([]);
  expect(new Set(seen.map((s) => s.n)).size).toBeGreaterThan(12);
  for (let i = 1; i < seen.length; i++) expect(seen[i].n).toBeGreaterThanOrEqual(seen[i - 1].n - 2);

  // the end stays in view as it grows; scrolled up, it stays where the person reads
  const left = () => session.locator('.timeline').evaluate((e) => e.scrollHeight - e.scrollTop - e.clientHeight);
  await say('And the scraper?');
  await expect(session.locator('.timeline .text')).toHaveCount(2);
  await expect(session.locator('.timeline .text .md[aria-busy]')).toHaveCount(0);
  await expect.poll(left).toBeLessThan(4);
  await session.locator('.timeline').hover();
  await page.mouse.wheel(0, -260);
  await expect.poll(left).toBeGreaterThan(100);
  await expect(session.getByRole('button', { name: 'To the end' })).toBeVisible();
  // one's own message brings it back; scrolled up while the agent works, it stays
  await say('One more time');
  await expect.poll(left).toBeLessThan(4);
  await session.locator('.timeline').hover();
  await expect(session.locator('.timeline .text')).toHaveCount(3);
  await expect(session.locator('.timeline .text .md[aria-busy]')).toHaveCount(0);
  await expect.poll(left).toBeLessThan(4);
  await page.mouse.wheel(0, -260);
  await expect.poll(left).toBeGreaterThan(100);
  const at = await session.locator('.timeline').evaluate((e) => e.scrollTop);
  // a message that does not come from this window
  await page.evaluate(
    () =>
      new Promise<void>((done) => {
        const u = new URL(location.href);
        const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
        let id = 0;
        ws.onopen = () => ws.send(JSON.stringify({ id: ++id, method: 'app.snapshot' }));
        ws.onmessage = (e) => {
          const d = JSON.parse(e.data);
          const agent = d.result?.workspace?.agents?.find((a: { name: string }) => a.name === 'Flow');
          if (d.id === 1 && agent) ws.send(JSON.stringify({ id: ++id, method: 'agent.prompt', params: { session: agent.session, text: 'From somewhere else' } }));
          else if (d.id === 2) (ws.close(), done());
        };
      }),
  );
  await expect(session.getByRole('button', { name: 'New activity' })).toBeVisible();
  await expect(session.locator('.timeline .text')).toHaveCount(4);
  await expect(session.locator('.timeline .text .md[aria-busy]')).toHaveCount(0);
  expect(Math.abs((await session.locator('.timeline').evaluate((e) => e.scrollTop)) - at)).toBeLessThan(3);
  await shot(page, 'away');
  await session.getByRole('button', { name: 'New activity' }).click();
  await expect.poll(left).toBeLessThan(4);

  // copying: a block of code, a whole answer
  await page.context().grantPermissions(['clipboard-read', 'clipboard-write']);
  const clip = () => page.evaluate(() => navigator.clipboard.readText());
  const last = session.locator('.timeline .text').last();
  await last.locator('.code-box').hover();
  await shot(page, 'copy');
  await last.getByRole('button', { name: 'Copy the code' }).click();
  await expect.poll(clip).toMatch(/^POST \/auth\/refresh HTTP\/2\nx-device-sig: \S+$/);
  await last.getByRole('button', { name: 'Copy this answer' }).click();
  await expect.poll(clip).toContain('**x-device-sig**'.replace(/\*\*/g, ''));

  // what was sent before
  await box.press('ArrowUp');
  await expect(box).toHaveValue('From somewhere else');
  await box.press('ArrowUp');
  await expect(box).toHaveValue('One more time');
  await box.press('ArrowDown');
  await box.press('ArrowDown');
  await expect(box).toHaveValue('');

  // the palette takes the keys while it is open, and gives them back
  await box.fill('half a thought');
  await page.keyboard.press('Control+k');
  await expect(page.getByLabel('Search commands')).toBeFocused();
  await page.keyboard.type('sett');
  await expect(box).toHaveValue('half a thought');
  await page.keyboard.press('Escape');
  await expect(box).toBeFocused();
  await expect(page.locator('.palette')).toHaveCount(0);
  await box.fill('');

  // less motion: the words are there as soon as they come, and nothing slides
  await page.emulateMedia({ reducedMotion: 'reduce' });
  await page.keyboard.press('Control+k');
  await expect(page.getByRole('dialog').first()).toBeVisible();
  expect(await page.locator('.palette').evaluate((e) => e.getAnimations().filter((a) => Number(a.effect?.getTiming().duration) > 1).length)).toBe(0);
  await page.keyboard.press('Escape');
  await expect(page.locator('.palette')).toHaveCount(0);

  await session.getByRole('button', { name: 'More', exact: true }).click();
  await page.getByRole('menuitem', { name: 'Archive agent' }).click();
  await expect(session.getByRole('heading', { name: 'Flow' })).toHaveCount(0);
  expect(errors).toEqual([]);
});
