// The board in the window: a sentence becomes a card with a planner, the person approves it, agents implement and
// review it, nebula runs the checks, and nothing reaches the project's branch before "Merge".
import { spawnSync } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { expect, test } from '@playwright/test';

const shots = process.env.BOARD_SHOTS;

test('the board', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  const shot = (name: string) => (shots ? page.waitForTimeout(500).then(() => page.screenshot({ path: `${shots}/${name}.png` })) : Promise.resolve());
  const dir = join(dirname(process.env.NEBULA_E2E_WS!), 'lists');
  mkdirSync(join(dir, 'src'), { recursive: true });
  writeFileSync(join(dir, 'src/parse.js'), 'export function list() {}\n');
  writeFileSync(join(dir, 'package.json'), '{"name":"lists","scripts":{"test":"node --check src/parse.js && ! grep broken src/parse.js"}}\n');
  const git = (...a: string[]) => {
    const r = spawnSync('git', a, { cwd: dir, encoding: 'utf8' });
    if (r.status) throw new Error(r.stderr);
    return r.stdout.trim();
  };

  await page.goto(process.env.NEBULA_E2E_URL!);
  const nav = page.locator('nav.nav');
  await nav.getByRole('radio', { name: /^Code/ }).click();
  await nav.getByRole('button', { name: 'New project' }).click();
  await page.locator('.home .browse input').first().fill(dir);
  await page.locator('.home .browse').getByRole('button', { name: /^Open/ }).last().click();
  await expect(nav.locator('.folder.open', { hasText: 'lists' })).toBeVisible();

  // the board, in a folder that is no repository yet
  await page.keyboard.press('Control+2');
  const col = (name: string) => page.getByRole('region', { name, exact: true });
  await expect(page.getByRole('heading', { name: 'Board' })).toBeVisible();
  await expect(page.getByText('has to be a git repository')).toBeVisible();
  await shot('1-empty');
  git('init', '-q', '-b', 'main');
  git('config', 'user.name', 't');
  git('config', 'user.email', 't@t');
  git('add', '-A');
  git('commit', '-qm', 'start');
  await page.reload();
  await nav.getByRole('button', { name: /^Board/ }).click();
  await expect(page.locator('.base')).toContainText('main');

  // said in a sentence, planned with an agent: its conversation opens, and the card fills
  await page.getByRole('textbox', { name: 'New task' }).fill('Accept a trailing comma in lists, carelessly');
  await page.keyboard.press('Enter');
  await expect(page.locator('.session .timeline')).toContainText('I wrote the card', { timeout: 20_000 });
  await shot('2-planner');
  await page.getByRole('button', { name: 'Task 1' }).click();
  await expect(page.getByLabel('Title')).not.toHaveValue('');
  await expect(page.getByLabel('Done when')).not.toHaveValue('');
  await page.getByLabel('Goal').fill('A list may end with a comma. (careless picky)');
  await page.getByLabel('Risks').click();
  await shot('3-draft');

  // approving asks for the checks once: nebula found the project's own test
  await page.getByRole('button', { name: 'Approve' }).click();
  const setup = page.getByRole('dialog', { name: 'Checks and roles' });
  await expect(setup.getByLabel('Command of check 1')).toHaveValue('npm run test');
  await setup.getByLabel('Prepare a fresh copy with').fill('');
  await shot('4-checks');
  await setup.getByRole('button', { name: 'Use these checks' }).click();
  await expect(setup).toBeHidden();
  await expect(col('At work').getByRole('button', { name: /^Task 1/ })).toBeVisible();
  await shot('5-at-work');

  // its checks failed once and the reviewer sent it back once, on its own; then it is the person's turn
  await expect(col('Your turn').getByRole('button', { name: /^Task 1/ })).toBeVisible({ timeout: 60_000 });
  await expect(nav.getByRole('button', { name: /^Board/ })).toContainText('1');
  expect(readFileSync(join(dir, 'src/parse.js'), 'utf8')).toBe('export function list() {}\n');
  await shot('6-your-turn');
  await col('Your turn').getByRole('button', { name: /^Task 1/ }).click();
  await expect(page.locator('.verdict')).toContainText('Approved');
  await expect(page.locator('.criteria .met').first()).toBeVisible();
  await expect(page.locator('.runs')).toContainText('Test');
  await page.locator('.runs button').first().click();
  await expect(page.locator('.runs .out')).toContainText('node --check');
  await shot('7-task');
  await page.getByRole('tab', { name: /^Changes/ }).click();
  await page.locator('.files button', { hasText: 'parse.js' }).first().click();
  await expect(page.getByRole('table')).toContainText('two commas in a row');
  await shot('8-changes');

  // a part of the change sent back, in the person's words
  await page.locator('.diff-pane .ln').first().hover();
  await page.getByRole('button', { name: 'Ask for a change here' }).first().click();
  await expect(page.getByLabel('What should change')).toHaveValue(/```diff/);
  await page.getByLabel('What should change').fill('Say it in a comment too');
  await page.getByRole('button', { name: 'Send it back' }).click();
  await expect(page.locator('.page .stage')).not.toHaveText('Your turn');
  await expect(page.locator('.page .stage')).toHaveText('Your turn', { timeout: 60_000 });

  // merged by the person, and only then in the project
  await page.getByRole('button', { name: 'Merge into main' }).click();
  await page.getByRole('dialog', { name: 'Merge into main' }).getByRole('button', { name: 'Merge', exact: true }).click();
  await expect(page.locator('.page .stage')).toHaveText('Merged');
  expect(readFileSync(join(dir, 'src/parse.js'), 'utf8')).toContain('// as the user asked');
  expect(git('log', '--format=%s').split('\n')).toHaveLength(2);
  await shot('9-merged');

  // one that never passes stops, and says so wherever the person is
  await page.keyboard.press('Escape');
  await page.getByRole('textbox', { name: 'New task' }).fill('A hopeless one');
  await page.getByRole('button', { name: 'Write it myself' }).click();
  await page.getByRole('button', { name: 'Approve' }).click();
  await nav.getByRole('button', { name: 'New agent' }).click();
  await expect(page.locator('.toasts, .toast').first()).toContainText('is blocked', { timeout: 60_000 });
  await page.getByRole('button', { name: 'Open', exact: true }).first().click();
  await expect(page.locator('.page .stage')).toHaveText('Blocked');
  await shot('10-blocked');
  await page.getByRole('button', { name: 'Discard the task' }).click();
  await page.getByRole('dialog').getByRole('button', { name: 'Discard' }).click();
  await expect(col('Your turn').getByRole('button')).toHaveCount(0);
  await expect(col('Done').getByRole('button', { name: /^Task 1/ })).toBeVisible();
  expect(git('branch', '--format=%(refname:short)')).toBe('main');
  // the other specs start with nothing open in Code
  await nav.locator('.folder.open', { hasText: 'lists' }).hover();
  await nav.getByRole('button', { name: 'Close lists' }).click();
  await expect(nav.getByText('No project open.')).toBeVisible();
  await nav.getByRole('radio', { name: /^Investigation/ }).click();
  expect(errors).toEqual([]);
});
