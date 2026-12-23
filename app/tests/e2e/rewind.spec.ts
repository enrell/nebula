// Going back to before a message in the window: the button on it, what the files do, the words back in the composer,
// undoing it, and saying it another way. Against the stand-ins for opencode and Claude Code.
import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, join } from 'node:path';
import { expect, test } from '@playwright/test';

for (const [name, model] of [['Backer', ''], ['Returner', 'claude/haiku']]) {
  test(`going back to before a message: ${name}`, async ({ page }) => {
    test.skip(!!process.env.SHOTS, 'SHOTS runs the screenshots alone');
    const errors: string[] = [];
    page.on('pageerror', (e) => errors.push(e.message));
    const file = `${name.toLowerCase()}.txt`;
    const path = join(process.env.NEBULA_E2E_WS!, file);
    const read = () => (existsSync(path) ? readFileSync(path, 'utf8').trim() : null);

    await page.goto(process.env.NEBULA_E2E_URL!);
    // the other specs share this core, and may have left another folder in view
    await page.evaluate(async (dir) => {
      const u = new URL(location.href);
      const ws = new WebSocket(`ws://${u.host}/ui?token=${u.searchParams.get('token')}`);
      await new Promise((ok) => (ws.onopen = ok));
      await new Promise((ok) => {
        ws.onmessage = (e) => JSON.parse(e.data).id === 1 && ok(null);
        ws.send(JSON.stringify({ id: 1, method: 'workspace.open', params: { dir } }));
      });
      ws.close();
    }, process.env.NEBULA_E2E_WS!);
    await expect(page.locator('nav.nav .folder.open').filter({ hasText: basename(process.env.NEBULA_E2E_WS!) })).toBeVisible();
    await page.keyboard.press('Control+Shift+n');
    const create = page.getByRole('dialog', { name: 'New agent with options' });
    await create.getByLabel('Name').fill(name);
    if (model) await create.getByLabel('Model', { exact: true }).selectOption(model);
    await create.getByRole('button', { name: 'Create agent' }).click();
    const session = page.locator('.session');
    await expect(session.getByRole('heading', { name, level: 1 })).toBeVisible();
    const box = session.locator('.composer textarea').last();
    const said = session.locator('.user');
    const ready = () => expect(session.getByRole('button', { name: 'Stop the agent' })).toHaveCount(0, { timeout: 20_000 });
    const say = async (t: string, n: number) => {
      await box.fill(t);
      await box.press('Enter');
      await expect(said).toHaveCount(n);
      await expect.poll(read, { timeout: 20_000 }).toBe(/put (\S+)/.exec(t)![1]);
      await expect(session.locator('.timeline .text, .text').nth(n - 1)).toBeVisible({ timeout: 20_000 });
      await ready();
      await page.waitForTimeout(300);
    };
    await say(`put one in ${file}`, 1);
    await say(`put two in ${file}`, 2);

    // out of the way until the message is pointed at
    const back = said.nth(1).getByRole('button', { name: 'Go back to before this message' });
    await page.mouse.move(5, 5);
    await expect(back).toHaveCSS('opacity', '0');
    // the conversation may still be scrolling to its end, and the message leaves a pointer that stays where it was
    await expect(async () => {
      await said.nth(1).hover();
      await expect(back).toHaveCSS('opacity', '1', { timeout: 1000 });
    }).toPass({ timeout: 10_000 });
    await back.click();
    const dialog = page.getByRole('dialog', { name: 'Go back to before this message' });
    await expect(dialog.getByRole('listitem')).toHaveText([new RegExp(`${file}\\s*restored`)]);
    // closed, nothing happens
    await page.keyboard.press('Escape');
    await expect(dialog).toHaveCount(0);
    expect(read()).toBe('two');

    await said.nth(1).hover();
    await back.click();
    await dialog.getByRole('button', { name: 'Go back' }).click();
    await expect(said).toHaveCount(1);
    await expect.poll(read).toBe('one');
    await expect(box).toHaveValue(`put two in ${file}`);
    await expect(box).toBeFocused();
    await session.getByRole('button', { name: 'Undo', exact: true }).click();
    await expect(said).toHaveCount(2);
    await expect.poll(read).toBe('two');
    await expect(box).toHaveValue('');

    // only the conversation; said another way, there is no undoing it any more
    await said.nth(1).hover();
    await back.click();
    await dialog.getByRole('button', { name: 'Conversation only' }).click();
    await expect(said).toHaveCount(1);
    expect(read()).toBe('two');
    await say(`put three in ${file}`, 2);
    await expect(session.getByRole('button', { name: 'Undo', exact: true })).toHaveCount(0);
    await expect(said.nth(1)).toContainText('put three');

    // what somebody else changed stays, unless it is asked for
    writeFileSync(path, 'mine\n');
    await said.nth(1).hover();
    await back.click();
    await dialog.getByRole('checkbox', { name: /someone else may have changed/ }).check();
    await dialog.getByRole('button', { name: 'Go back' }).click();
    await expect.poll(read).toBe('two');
    expect(errors).toEqual([]);
  });
}
