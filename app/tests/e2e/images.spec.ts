// Images of a message: small squares, opened over the window, marked, cropped and commented before they go
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { expect, test, type Page } from '@playwright/test';

const SHOTS = process.env.IMAGES_SHOTS;
if (SHOTS) mkdirSync(SHOTS, { recursive: true });
const shot = async (page: Page, name: string) => SHOTS && (await page.waitForTimeout(350), await page.screenshot({ path: join(SHOTS, `${name}.png`) }));

/** a picture of a screen, made in the page itself */
const picture = (page: Page, w: number, h: number) =>
  page.evaluate(([w, h]) => {
    const c = document.createElement('canvas');
    [c.width, c.height] = [w, h];
    const g = c.getContext('2d')!;
    g.fillStyle = '#f4f4f5';
    g.fillRect(0, 0, w, h);
    g.fillStyle = '#ffffff';
    g.fillRect(w * 0.3, h * 0.2, w * 0.4, h * 0.6);
    g.fillStyle = '#18181b';
    g.font = `600 ${h / 18}px sans-serif`;
    g.fillText('Sign in', w * 0.34, h * 0.32);
    g.fillStyle = '#d4d4d8';
    g.fillRect(w * 0.34, h * 0.4, w * 0.32, h * 0.08);
    g.fillRect(w * 0.34, h * 0.52, w * 0.32, h * 0.08);
    g.fillStyle = '#2563eb';
    g.fillRect(w * 0.34, h * 0.66, w * 0.2, h * 0.08);
    return c.toDataURL('image/png').split(',')[1];
  }, [w, h] as const);
const sizeOf = (page: Page, sel: string) => page.locator(sel).first().evaluate((i: HTMLImageElement) => [i.naturalWidth, i.naturalHeight]);

test('the images of a message', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  await page.setViewportSize({ width: 1280, height: 800 });
  await page.goto(process.env.NEBULA_E2E_URL!);
  const session = page.locator('.session');
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(session)).toBeVisible();
  await page.keyboard.press('Control+n');
  await page.locator('.home textarea, main textarea').first().fill('Look at the pictures');
  await page.keyboard.press('Enter');
  await expect(session).toBeVisible();

  // a model that reads them, whatever another spec left as the default
  await session.locator('.composer .picker .trigger').click();
  await session.locator('.composer .picker .pop button', { hasText: 'DeepSeek V4.1 Flash' }).first().click();
  const a = Buffer.from(await picture(page, 1200, 800), 'base64');
  const b = Buffer.from(await picture(page, 500, 900), 'base64');
  await session.locator('input[type=file]').setInputFiles([
    { name: 'sign-in.png', mimeType: 'image/png', buffer: a },
    { name: 'phone.png', mimeType: 'image/png', buffer: b },
  ]);
  const squares = session.locator('.composer .thumb');
  await expect(squares).toHaveCount(2);
  const s = (await squares.first().boundingBox())!;
  expect(Math.round(s.width)).toBe(Math.round(s.height));
  await shot(page, '1-draft');

  await session.getByRole('button', { name: 'Open sign-in.png' }).click();
  const view = page.getByRole('dialog', { name: 'sign-in.png' });
  const canvas = view.locator('canvas');
  await expect(view).toContainText('1200 × 800');
  await shot(page, '2-open');
  const drag = async (x1: number, y1: number, x2: number, y2: number) => {
    const r = (await canvas.boundingBox())!;
    await page.mouse.move(r.x + r.width * x1, r.y + r.height * y1);
    await page.mouse.down();
    await page.mouse.move(r.x + r.width * ((x1 + x2) / 2), r.y + r.height * ((y1 + y2) / 2), { steps: 4 });
    await page.mouse.move(r.x + r.width * x2, r.y + r.height * y2, { steps: 4 });
    await page.mouse.up();
  };
  /** the color at a place of the picture, out of the marks drawn on it */
  const at = (x: number, y: number) => canvas.evaluate((c: HTMLCanvasElement, [x, y]) => [...c.getContext('2d')!.getImageData(Math.round(c.width * x), Math.round(c.height * y), 1, 1).data.slice(0, 3)], [x, y] as const);
  const plain = await at(0.33, 0.7);

  await page.keyboard.press('b');
  await expect(view.getByRole('button', { name: 'Box' })).toHaveAttribute('aria-pressed', 'true');
  await drag(0.33, 0.64, 0.56, 0.76);
  expect(await at(0.33, 0.7)).toEqual([255, 59, 48]);
  await view.getByRole('button', { name: 'Arrow' }).click();
  await drag(0.8, 0.4, 0.58, 0.68);
  await view.getByRole('button', { name: 'Hide: painted over, and never sent' }).click();
  await drag(0.34, 0.4, 0.66, 0.48);
  expect(await at(0.5, 0.44)).toEqual([17, 17, 17]);
  await view.getByRole('button', { name: 'Text', exact: true }).click();
  const r = (await canvas.boundingBox())!;
  await page.mouse.click(r.x + r.width * 0.72, r.y + r.height * 0.3);
  await expect(view.getByLabel('Text on the image')).toBeFocused();
  await page.keyboard.type('Too far left');
  await shot(page, '3-writing');
  await page.keyboard.press('Enter');
  await expect(view.getByLabel('Text on the image')).toHaveCount(0);

  // each step comes off and goes back on
  const undo = view.getByRole('button', { name: 'Undo' });
  for (let i = 0; i < 4; i++) await undo.click();
  await expect(undo).toBeDisabled();
  expect(await at(0.33, 0.7)).toEqual(plain);
  for (let i = 0; i < 4; i++) await view.getByRole('button', { name: 'Redo' }).click();
  expect(await at(0.33, 0.7)).toEqual([255, 59, 48]);

  await page.locator('body').press('c').catch(() => {});
  if ((await view.getByRole('button', { name: 'Crop' }).getAttribute('aria-pressed')) !== 'true') await view.getByRole('button', { name: 'Crop' }).click();
  // a part drawn, moved whole, and pulled by a corner
  await drag(0.2, 0.2, 0.7, 0.7);
  await drag(0.4, 0.4, 0.45, 0.42);
  await shot(page, '4-moved-crop');
  const corner = (await view.locator('.corner.se').boundingBox())!;
  const all = (await canvas.boundingBox())!;
  await page.mouse.move(corner.x + corner.width - 3, corner.y + corner.height - 3);
  await page.mouse.down();
  await page.mouse.move(all.x + all.width * 0.9, all.y + all.height * 0.85, { steps: 5 });
  await page.mouse.up();
  await shot(page, '5-crop');
  await view.getByRole('button', { name: 'Crop' }).click();
  await expect(view).not.toContainText('1200 × 800');
  await view.getByLabel('Comment on this image').fill('The button is not in line with the fields');
  await shot(page, '6-marked');
  await view.getByRole('button', { name: 'Done' }).click();
  await expect(view).toBeHidden();
  await expect(squares.first().locator('.said')).toBeVisible();
  const [w, h] = await sizeOf(page, '.composer .thumb img');
  expect(w).toBeLessThan(1200);
  expect(h).toBeLessThan(800);

  // opened again, the marks are still marks: back to how it came, and to how it was
  await session.getByRole('button', { name: 'Open sign-in.png' }).click();
  await expect(view.getByLabel('Comment on this image')).toHaveValue('The button is not in line with the fields');
  await view.getByRole('button', { name: 'Original' }).click();
  await expect(view).toContainText('1200 × 800');
  await undo.click();
  await expect(view).toContainText(`${w} × ${h}`);
  // the next one, and Escape
  await view.getByRole('button', { name: 'Next' }).click();
  const second = page.getByRole('dialog', { name: 'phone.png' });
  await expect(second).toContainText('500 × 900');
  await expect(second.getByLabel('Comment on this image')).toHaveValue('');
  await shot(page, '7-tall');
  await page.keyboard.press('Escape');
  await expect(second).toBeHidden();

  await session.locator('[data-composer]').fill('Fix what the picture shows');
  await shot(page, '8-ready');
  await session.locator('[data-composer]').press('Enter');
  await expect(squares).toHaveCount(0);
  const sent = session.locator('.user').last();
  await expect(sent.locator('.shot img')).toHaveCount(2);
  await expect(sent.locator('.body')).toHaveText('Fix what the picture shows');
  await expect(sent.locator('figcaption')).toHaveText('The button is not in line with the fields');
  expect(await sizeOf(page, '.user .shot img')).toEqual([w, h]);
  await shot(page, '9-sent');

  // one already sent is looked at, and taken back to be marked again
  await sent.getByRole('button', { name: 'Open sign-in.png' }).click();
  await expect(view).toContainText('The button is not in line with the fields');
  await expect(view.getByRole('toolbar')).toHaveCount(0);
  await shot(page, '10-sent-open');
  await view.getByRole('button', { name: 'Mark and send again' }).click();
  await expect(view.getByRole('toolbar')).toBeVisible();
  await page.keyboard.press('Escape');
  await expect(squares).toHaveCount(1);
  await squares.first().hover();
  await squares.first().getByRole('button', { name: 'Remove sign-in.png' }).click();
  await expect(squares).toHaveCount(0);
  await page.reload();
  await page.locator('.nav .agent', { hasText: 'Look at the pictures' }).click();
  await expect(session.locator('.user .shot img')).toHaveCount(2);
  await expect(session.locator('figcaption')).toHaveText('The button is not in line with the fields');
  // the other specs find the window without it
  await session.getByRole('button', { name: 'More', exact: true }).click();
  await session.getByRole('menuitem', { name: 'Archive agent' }).click();
  await expect(page.locator('.nav .agent', { hasText: 'Look at the pictures' })).toHaveCount(0);
  expect(errors).toEqual([]);
});

test('a message sent right after picking a model goes to it', async ({ page }) => {
  // the core takes its time to change it, as it does on a machine at work
  await page.routeWebSocket(/\/ui\?/, (ws) => {
    const core = ws.connectToServer();
    ws.onMessage((m) => void (String(m).includes('"agent.model"') ? setTimeout(() => core.send(m), 1000) : core.send(m)));
  });
  await page.goto(process.env.NEBULA_E2E_URL!);
  const session = page.locator('.session');
  await expect(page.getByRole('heading', { name: 'What should we work on?' }).or(session)).toBeVisible();
  await page.keyboard.press('Control+n');
  await page.locator('.home textarea, main textarea').first().fill('Pick and send');
  await page.keyboard.press('Enter');
  await expect(session).toBeVisible();
  const trigger = session.locator('.composer .picker .trigger');
  const pick = async (name: string) => {
    await trigger.click();
    await session.locator('.composer .picker .pop button', { hasText: name }).first().click();
  };
  await pick('Big Pickle');
  await expect(trigger).toContainText('Big Pickle');
  await session.locator('input[type=file]').setInputFiles([{ name: 'sign-in.png', mimeType: 'image/png', buffer: Buffer.from(await picture(page, 300, 200), 'base64') }]);
  await expect(session.locator('.composer .thumb')).toHaveCount(1);
  // one that reads images, and the message at once
  await pick('DeepSeek V4.1 Flash');
  await session.locator('textarea[data-composer]').fill('Look at this');
  await page.keyboard.press('Enter');
  await expect(session.locator('.user').last().locator('.shot img')).toHaveCount(1);
  await expect(page.locator('.toast', { hasText: 'does not read images' })).toHaveCount(0);
  await expect(session.locator('.composer .thumb')).toHaveCount(0);
  // the other specs find the window without it
  await session.getByRole('button', { name: 'More', exact: true }).click();
  await session.getByRole('menuitem', { name: 'Archive agent' }).click();
  await expect(page.locator('.nav .agent', { hasText: 'Pick and send' })).toHaveCount(0);
});
