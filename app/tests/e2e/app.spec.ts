// The whole UI, as the examiner uses it: agents created from the dialog, messages that stream back with tool calls,
// live entries and catalog entries the agents write through MCP, context shared between agents, a skill, a permission,
// a playbook, then the Case, Requests, Tests and Review screens, the command palette and keyboard. Against the fake
// opencode (tests/fake-opencode.ts) and the real nebula-core.

import { expect, test, type Page } from '@playwright/test';

const url = () => process.env.NEBULA_E2E_URL!;

async function createAgent(page: Page, name: string, goal: string, first?: string) {
  await page.keyboard.press('Control+Shift+n');
  const dialog = page.getByRole('dialog', { name: 'New agent with options' });
  await expect(dialog).toBeVisible();
  await dialog.getByLabel('Name').fill(name);
  await dialog.getByLabel(/^Goal/).fill(goal);
  if (first) await dialog.getByLabel(/^First message/).fill(first);
  await dialog.getByRole('button', { name: 'Create agent' }).click();
  await expect(dialog).toBeHidden();
}

test.describe.configure({ mode: 'serial' });
// the screenshots need the workspace empty, so with SHOTS set they run alone
test.skip(!!process.env.SHOTS, 'SHOTS runs the screenshots alone');

test('a whole investigation', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  page.on('console', (m) => m.type() === 'error' && errors.push(m.text()));

  await page.goto(url());
  await expect(page.getByRole('heading', { name: 'Open your first agent' })).toBeVisible();
  await expect(page.locator('.server')).toContainText('opencode');

  // --- A: the login, with a first message: it streams back, with a tool call and live entries
  await createAgent(page, 'Login and session', "Why the scraper's refresh returns 401 after ten minutes", 'The scraper refresh fails with 401 after ten minutes. Find out why.');
  const session = page.getByRole('region', { name: 'A · Login and session' });
  await expect(session.locator('.user .body')).toContainText('Find out why');
  await expect(session.locator('.tool').first()).toContainText('rg -n "x-device-sig"');
  await expect(session.locator('.text .md').last()).toContainText('x-device-sig', { timeout: 20_000 });
  await expect(session.locator('.text .md strong').first()).toBeVisible(); // markdown, once the text ended
  const live = page.getByRole('complementary', { name: 'Live working and playbook' });
  await expect(live.locator('.entry', { hasText: 'returns 401' })).toBeVisible({ timeout: 15_000 });
  await expect(live.locator('.entry', { hasText: 'Comparing the refresh' })).toContainText('left open');
  // the agent's model wrote its summary, shown in the sidebar; the answer ended on a question, so A asks for you
  await expect(page.locator('.sidebar .card.on .doing')).toContainText('x-device-sig', { timeout: 20_000 });
  await expect(page.locator('.sidebar .card.on .state')).toContainText('Asked you');
  // the tool call opens to its input and output
  await session.locator('.tool .row').first().click();
  await expect(session.locator('.tool .detail')).toContainText('x-device-sig');

  // --- B and C, and the sidebar order and colors
  await createAgent(page, 'Native library', 'How libsession.so computes x-device-sig (ghidra)');
  await createAgent(page, 'Load and production', 'Success rate before and after the fix (load test, grafana)');
  await expect(page.locator('.sidebar .card')).toHaveCount(3);
  await expect(page.locator('.sidebar .card .name')).toHaveText(['Login and session', 'Native library', 'Load and production']);

  // --- B: A's context shared with the message, then a skill loaded
  await page.keyboard.press('Alt+2');
  const b = page.getByRole('region', { name: 'B · Native library' });
  await expect(b).toBeVisible();
  await b.locator('.chips .share', { hasText: 'Login and session' }).click();
  await expect(b.locator('.with')).toContainText("A's goal, summary");
  await b.getByLabel('Message to B · Native library').fill('Find where x-device-sig is built.');
  await b.getByLabel('Message to B · Native library').press('Enter');
  await expect(b.locator('.context')).toContainText('context from A · Login and session');
  await expect(b.locator('.text .md').last()).toContainText('HMAC-SHA256', { timeout: 20_000 });
  await b.getByRole('button', { name: 'Load skill' }).click();
  await page.getByLabel('Search skills').fill('ghid');
  await page.keyboard.press('Enter');
  await expect(b.locator('.notice')).toContainText('ghidra');

  // --- C: a message that asks for a permission; the examiner allows it once
  await page.keyboard.press('Alt+3');
  const c = page.getByRole('region', { name: 'C · Load and production' });
  await c.getByLabel('Message to C · Load and production').fill('Run the load test, then push the branch (needs permission).');
  await c.getByLabel('Message to C · Load and production').press('Enter');
  const perm = c.getByRole('alert');
  await expect(perm).toContainText('C wants to run', { timeout: 15_000 });
  await expect(perm).toContainText('git push');
  await expect(perm.getByRole('button', { name: 'Always allow' })).toHaveCount(0); // a push is never allowed for good
  await expect(page.locator('.tab', { hasText: 'Agents' }).locator('.count')).toHaveText('2'); // C's permission, and A's question
  await perm.getByRole('button', { name: 'Allow once' }).click();
  await expect(perm).toBeHidden();
  await expect(c.locator('.text .md').last()).toContainText('62%', { timeout: 20_000 });

  // --- a playbook started with A: the agent marks its steps
  await page.keyboard.press('Alt+1');
  await live.getByRole('button', { name: /^Deploy/ }).click();
  await live.getByRole('button', { name: 'Start with A' }).click();
  await expect(live.locator('.warn')).toContainText('changes production'); // asks before a production playbook
  await live.getByRole('button', { name: 'Back' }).click();
  await live.getByRole('button', { name: /^Review/ }).click();
  await live.getByRole('button', { name: 'Start with A' }).click();
  await expect(live.locator('.playbook header .sub')).toContainText('Review');
  await expect(live.locator('.step.s-done')).toHaveCount(1, { timeout: 15_000 });
  await expect(live.locator('.step.s-now')).toContainText('Explain each change');
  await expect(page.locator('.sidebar .card.on .pb')).toContainText('1/4');

  // --- Case: what the agents recorded, grouped; a JWT decoded; a secret masked until shown
  await expect(page.locator('.tabs .count').last()).not.toHaveText('0');
  await page.keyboard.press('Control+2');
  await expect(page.getByRole('heading', { name: 'Case', exact: true })).toBeVisible();
  for (const g of ['Credentials and sessions', 'Tokens', 'Protections', 'Cryptography', 'Routes', 'Hypotheses', 'Measurements']) {
    await expect(page.locator('.gh', { hasText: g })).toBeVisible();
  }
  const entry = (key: string) => page.locator('.row', { has: page.locator('.key', { hasText: new RegExp(`^${key}$`) }) });
  const token = entry('access_token');
  await expect(token).toContainText('u_48213'); // the JWT's subject, in the row itself
  await token.locator('button.line').click();
  await expect(token.locator('.detail .tag').first()).toContainText('JWT · HS256');
  const account = entry('session_id');
  await expect(account).toContainText('(36 chars)');
  await account.locator('button.line').click();
  await account.getByRole('button', { name: 'Show' }).click();
  await expect(account).toContainText('s%3A9f2c7d1e0a8b4c6f2e9d3a1b5c7e41ab');
  await page.getByRole('button', { name: /mark seen/ }).click();
  await expect(page.locator('.row .new')).toHaveCount(0);
  // the examiner adds an entry
  await page.getByRole('button', { name: 'Add entry' }).click();
  const ed = page.getByRole('dialog', { name: 'New catalog entry' });
  await ed.getByLabel('Kind').selectOption('note');
  await ed.getByLabel('Key').fill('scope');
  await ed.getByLabel(/^Fields/).fill('text = Only the staging API is in scope');
  await ed.getByRole('button', { name: 'Save' }).click();
  await expect(page.locator('.row', { hasText: 'Only the staging API is in scope' })).toBeVisible();

  // --- Requests: the flow in order, the request nobody analyzed, sent to an agent
  await page.keyboard.press('Control+3');
  await expect(page.locator('.flow .step')).toHaveCount(4);
  await expect(page.locator('.flow .step').nth(3)).toContainText('/auth/refresh');
  // flow steps with no captured request, and captured requests off the flow, stand out
  await expect(page.locator('.flow .step.missing')).not.toHaveCount(0);
  await expect(page.locator('button.tr', { hasText: '/v2/feed' })).toContainText('step 3');
  await page.getByRole('button', { name: /^Not analyzed/ }).click();
  const row = page.locator('button.tr', { hasText: '/v2/feed' });
  await expect(row).toContainText('nobody yet');
  await row.click();
  // the app's refresh beside the scraper's: the header only one side sends stands out
  await page.getByRole('button', { name: /^All$/ }).click();
  await page.locator('button.tr', { hasText: '401' }).filter({ hasText: '/auth/refresh' }).click();
  await page.getByRole('tab', { name: /^Compare/ }).click();
  await expect(page.locator('.cmp-note')).toContainText('x-device-sig');
  await page.locator('button.tr', { hasText: '/v2/feed' }).click();
  await page.locator('.detail .to', { hasText: 'Native library' }).click();
  // it goes to B's draft and the examiner stays on Requests; the toast opens B
  const added = page.locator('.toast', { hasText: "Added to B · Native library's draft" });
  await expect(added).toBeVisible();
  await expect(page.getByRole('heading', { name: 'Requests' })).toBeVisible();
  await added.getByRole('button', { name: 'Open' }).click();
  const bBox = page.getByLabel('Message to B · Native library');
  await expect(bBox).toHaveValue(/has not been analyzed yet: GET \/v2\/feed/);
  await bBox.fill('');

  // --- Tests: hypotheses with their states; a measurement drawn; a state changed by the examiner
  await page.keyboard.press('Control+4');
  await expect(page.locator('.h')).toHaveCount(4);
  await expect(page.locator('.card', { hasText: /load test 01/i }).first().locator('svg').first()).toBeVisible();
  const open = page.locator('.h', { hasText: 'only from ANDROID_ID' });
  await open.getByRole('radio', { name: 'confirmed' }).click();
  await expect(open.getByRole('radio', { name: 'confirmed' })).toHaveAttribute('aria-checked', 'true');

  // --- Review: the agents' changes; one marked reviewed with R, kept after a reload
  await page.keyboard.press('Control+5');
  await expect(page.locator('.file')).toHaveCount(2);
  await expect(page.locator('.code')).toContainText('x-device-sig');
  await page.keyboard.press('r');
  await expect(page.locator('.files .n').first()).toContainText('1 to review');
  await page.reload();
  await page.keyboard.press('Control+5');
  await expect(page.locator('.files .n').first()).toContainText('1 to review');

  // --- an answer of A forwarded to C, from the answer itself
  await page.keyboard.press('Alt+1');
  const answer = page.getByRole('region', { name: 'A · Login and session' }).locator('.text').last();
  await answer.hover();
  await answer.locator('.fwd button', { hasText: 'C' }).click();
  await page.locator('.toast', { hasText: "Added to C · Load and production's draft" }).getByRole('button', { name: 'Open' }).click();
  await expect(page.getByLabel('Message to C · Load and production')).toHaveValue(/^A \(Login and session\) wrote:\n> /);
  await page.getByLabel('Message to C · Load and production').fill('');

  // --- Ctrl+J goes to the agent waiting for the examiner
  await page.keyboard.press('Alt+2');
  await page.keyboard.press('Control+j');
  await expect(page.locator('.sidebar .card.on .state')).toContainText(/Needs you|Asked you/);
  await expect(page).toHaveTitle(/^\(\d\) nebula — lume$/); // the count of agents waiting, for the taskbar

  // --- a production playbook from the palette opens its preview and asks first
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('playbook deploy');
  await page.keyboard.press('Enter');
  await live.getByRole('button', { name: /^Start with/ }).click();
  await expect(live.locator('.warn')).toContainText('changes production');
  await live.getByRole('button', { name: 'Back' }).click();

  // --- archiving C can be undone
  await page.keyboard.press('Alt+3');
  await page.getByRole('region', { name: 'C · Load and production' }).getByRole('button', { name: 'More' }).click();
  await page.getByRole('menuitem', { name: 'Archive agent' }).click();
  await expect(page.locator('.sidebar .card')).toHaveCount(2);
  await page.locator('.toast', { hasText: 'Archived C' }).getByRole('button', { name: 'Undo' }).click();
  await expect(page.locator('.sidebar .card')).toHaveCount(3);
  await expect(page.locator('.sidebar .card .name')).toContainText(['Load and production']);

  // --- the command palette: an agent by its name
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('native');
  await page.keyboard.press('Enter');
  await expect(page.getByRole('region', { name: 'B · Native library' })).toBeVisible();

  // --- the folder browser: closed, the workspace is chosen among the folders of nebula's machine
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('close the workspace');
  await page.keyboard.press('Enter');
  await expect(page.getByRole('heading', { name: 'Open a workspace' })).toBeVisible();
  const browser = page.locator('.browser');
  const lume = browser.locator('.item', { hasText: 'lume' });
  await expect(lume.locator('.tag')).toHaveText('workspace'); // it starts next to the last workspace
  await page.getByLabel('Filter folders, or type a path').fill('zzz');
  await expect(browser.locator('.empty')).toHaveText('No folder matches.');
  await page.getByLabel('Filter folders, or type a path').fill('');
  await browser.getByRole('button', { name: 'New folder here' }).click();
  await page.getByLabel('New folder name').fill('case-2');
  await page.getByLabel('New folder name').press('Enter');
  await expect(browser.locator('.crumb.here')).toHaveText('case-2');
  await page.keyboard.press('Backspace'); // up again
  await expect(browser.locator('.item', { hasText: 'case-2' })).toBeVisible();
  await lume.hover();
  await lume.getByRole('button', { name: 'Open' }).click();
  await expect(page.locator('.sidebar .card')).toHaveCount(3);

  // --- an agent at once: Ctrl+N, its first message is its task, its goal, and its model names it
  await page.keyboard.press('Control+n');
  const d = page.getByRole('region', { name: 'D · Agent D' });
  await expect(d).toBeVisible();
  const dBox = page.getByLabel('Message to D · Agent D');
  await expect(dBox).toBeFocused();
  await expect(dBox).toHaveAttribute('placeholder', /Its task/);
  await dBox.fill('The scraper refresh fails with 401 after ten minutes. Find out why.');
  await dBox.press('Enter');
  const dCard = page.locator('.sidebar .card', { hasText: 'The scraper refresh fails with 401 after ten minutes.' });
  await expect(dCard.locator('.goal')).toHaveText('The scraper refresh fails with 401 after ten minutes.');
  await expect(dCard.locator('.name')).toHaveText('Refresh 401', { timeout: 20_000 });

  expect(errors, errors.join('\n')).toEqual([]);
});
