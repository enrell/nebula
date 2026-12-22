// The whole UI, as the examiner uses it: agents created from the dialog, messages that stream back with tool calls,
// the overview of what was asked, catalog entries the agents write through MCP, context shared between agents, a skill, a permission,
// a playbook, then the Case, Requests, Tests and Review screens, the command palette and keyboard. Against the fake
// opencode (tests/fake-opencode.ts) and the real nebula-core.

import { mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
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

// a call to nebula-core from the page, as the UI makes it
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

test.describe.configure({ mode: 'serial' });
// the screenshots need the workspace empty, so with SHOTS set they run alone
test.skip(!!process.env.SHOTS, 'SHOTS runs the screenshots alone');

test('a whole investigation', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', (e) => errors.push(e.message));
  page.on('console', (m) => m.type() === 'error' && errors.push(m.text()));

  await page.goto(url());
  await expect(page.getByRole('heading', { name: 'What should we work on?' })).toBeVisible();
  await expect(page.locator('.server')).toContainText('opencode');

  // --- A: the login, with a first message: it streams back, with a tool call
  await createAgent(page, 'Login and session', "Why the scraper's refresh returns 401 after ten minutes", 'The scraper refresh fails with 401 after ten minutes. Find out why.');
  const session = page.getByRole('region', { name: 'A · Login and session' });
  await expect(session.locator('.user .body')).toContainText('Find out why');
  await expect(session.locator('.user')).toHaveCount(1); // shown once, though the server announces it too
  await expect(session.locator('.tool').first()).toContainText('rg -n "x-device-sig"');
  await expect(session.locator('.text .md').last()).toContainText('x-device-sig', { timeout: 20_000 });
  await expect(session.locator('.text .md strong').first()).toBeVisible(); // markdown, once the text ended
  // the overview: what was asked, how it was answered and what it took; a click goes to the message
  const overview = page.getByRole('complementary', { name: 'Overview' });
  const turn = overview.locator('.turn').first();
  await expect(turn.locator('.q')).toContainText('Find out why');
  await expect(turn.locator('.meta')).toContainText('took');
  await expect(turn.locator('.meta')).toContainText('1 step');
  await expect(turn.locator('.a')).toContainText('x-device-sig');
  await turn.click();
  await expect(session.locator('.found')).toContainText('Find out why');
  // how its answer opens, in the sidebar; the answer ended on a question, so A asks for you
  await expect(page.locator('.nav .agent.on')).toHaveAttribute('title', /x-device-sig/, { timeout: 20_000 });
  await expect(page.locator('.nav .agent.on .needs')).toHaveText('Asked you');
  // the tool call opens to its input and output
  await session.locator('.tool .row').first().click();
  await expect(session.locator('.tool .detail')).toContainText('x-device-sig');

  // --- B and C, and the sidebar order and colors
  await createAgent(page, 'Native library', 'How libsession.so computes x-device-sig (ghidra)');
  await createAgent(page, 'Load and production', 'Success rate before and after the fix (load test, grafana)');
  await expect(page.locator('.nav .agent')).toHaveCount(3);
  await expect(page.locator('.nav .agent .name')).toHaveText(['Login and session', 'Native library', 'Load and production']);

  // --- B: A's context shared with the message, then a skill loaded
  await page.keyboard.press('Alt+2');
  const b = page.getByRole('region', { name: 'B · Native library' });
  await expect(b).toBeVisible();
  await b.getByRole('button', { name: 'Add to the message' }).click();
  await page.getByRole('menuitemcheckbox', { name: /Login and session/ }).click();
  await b.getByLabel('Message to B · Native library').click(); // closes the menu
  await expect(b.locator('.with')).toContainText("Login and session's context");
  await b.getByLabel('Message to B · Native library').fill('Find where x-device-sig is built.');
  await b.getByLabel('Message to B · Native library').press('Enter');
  await expect(b.locator('.context')).toContainText('context from A · Login and session');
  await expect(b.locator('.text .md').last()).toContainText('HMAC-SHA256', { timeout: 20_000 });
  await b.getByRole('button', { name: 'Add to the message' }).click();
  await page.getByRole('menuitem', { name: /Load skill/ }).click();
  await page.getByLabel('Search skills').fill('ghid');
  await page.keyboard.press('Enter');
  await expect(b.locator('.notice')).toContainText('ghidra');

  // --- C: a message that asks for a permission; the examiner allows it once
  await page.keyboard.press('Alt+3');
  const c = page.getByRole('region', { name: 'C · Load and production' });
  await c.getByLabel('Message to C · Load and production').fill('Run the load test, then push the branch (needs permission).');
  await c.getByLabel('Message to C · Load and production').press('Enter');
  const perm = c.getByRole('alert');
  await expect(perm).toContainText('wants to run', { timeout: 15_000 });
  await expect(perm).toContainText('git push');
  await expect(perm.getByRole('button', { name: 'Always allow' })).toHaveCount(0); // a push is never allowed for good
  await expect(page).toHaveTitle(/^\(2\) nebula/); // C's permission, and A's question
  await expect(page.locator('.nav .agent', { hasText: 'Load and production' }).locator('.needs')).toHaveText('Needs you');
  await perm.getByRole('button', { name: 'Allow once' }).click();
  await expect(perm).toBeHidden();
  await expect(c.locator('.text .md').last()).toContainText('62%', { timeout: 20_000 });

  // --- a playbook started with A: the agent marks its steps
  await page.keyboard.press('Alt+1');
  await overview.getByRole('button', { name: /^Deploy/ }).click();
  await overview.getByRole('button', { name: /^Start with [A-Z]/ }).click();
  await expect(overview.locator('.warn')).toContainText('changes production'); // asks before a production playbook
  await overview.getByRole('button', { name: 'Back' }).click();
  await overview.getByRole('button', { name: /^Review/ }).click();
  await overview.getByRole('button', { name: /^Start with [A-Z]/ }).click();
  await expect(overview.locator('.playbook header .sub')).toContainText('Review');
  await expect(overview.locator('.step.s-done')).toHaveCount(1, { timeout: 15_000 });
  await expect(overview.locator('.step.s-now')).toContainText('Explain each change');
  await expect(page.locator('.nav .agent.on')).toHaveAttribute('title', /1 of 4 steps/);

  // --- Case: what the agents recorded, grouped; a JWT decoded; a secret masked until shown
  await page.keyboard.press('Control+2');
  await expect(page.getByRole('tab', { name: 'Case', selected: true })).toBeVisible();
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
  await page.getByRole('button', { name: /^Mark \d+ seen/ }).click();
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
  await page.getByRole('radio', { name: /^Not analyzed/ }).click();
  const row = page.locator('button.tr', { hasText: '/v2/feed' });
  await expect(row).toContainText('nobody yet');
  await row.click();
  // the app's refresh beside the scraper's: the header only one side sends stands out
  await page.getByRole('radio', { name: /^All$/ }).click();
  await page.locator('button.tr', { hasText: '401' }).filter({ hasText: '/auth/refresh' }).click();
  await page.getByRole('tab', { name: /^Compare/ }).click();
  await expect(page.locator('.cmp-note')).toContainText('x-device-sig');
  await page.locator('.detail').getByRole('button', { name: 'Close' }).click(); // beside the agent it stands over the list
  await page.locator('button.tr', { hasText: '/v2/feed' }).click();
  await page.locator('.detail .to', { hasText: 'Native library' }).click();
  // it goes to B's draft and the examiner stays on Requests; the toast opens B
  const added = page.locator('.toast', { hasText: "Added to B · Native library's draft" });
  await expect(added).toBeVisible();
  await expect(page.getByRole('tab', { name: 'Requests', selected: true })).toBeVisible();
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
  await expect(page.locator('.nav .agent.on .needs')).toHaveText(/Needs you|Asked you/);
  await expect(page).toHaveTitle(/^\(\d\) nebula — lume$/); // the count of agents waiting, for the taskbar

  // --- a production playbook from the palette opens its preview and asks first
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('playbook deploy');
  await page.keyboard.press('Enter');
  await overview.getByRole('button', { name: /^Start with [A-Z]/ }).click();
  await expect(overview.locator('.warn')).toContainText('changes production');
  await overview.getByRole('button', { name: 'Back' }).click();

  // --- archiving C can be undone
  await page.keyboard.press('Alt+3');
  await page.getByRole('region', { name: 'C · Load and production' }).getByRole('button', { name: 'More' }).click();
  await page.getByRole('menuitem', { name: 'Archive agent' }).click();
  await expect(page.locator('.nav .agent')).toHaveCount(2);
  await page.locator('.toast', { hasText: 'Archived C' }).getByRole('button', { name: 'Undo' }).click();
  await expect(page.locator('.nav .agent')).toHaveCount(3);
  await expect(page.locator('.nav .agent .name')).toContainText(['Load and production']);

  // --- the command palette: an agent by its name
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('native');
  await page.keyboard.press('Enter');
  await expect(page.getByRole('region', { name: 'B · Native library' })).toBeVisible();

  // --- the folder browser: closed, the workspace is chosen among the folders of nebula's machine
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('close the workspace');
  await page.keyboard.press('Enter');
  await expect(page.getByRole('heading', { name: 'What should we work on?' })).toBeVisible();
  await page.getByRole('button', { name: /Choose a folder/ }).click();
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
  await expect(page.locator('.nav .agent')).toHaveCount(3);

  // --- an agent from the start screen: Ctrl+N, its task typed there; the task is its goal, and its model names it
  await page.keyboard.press('Control+n');
  const task = page.getByLabel('The task');
  await expect(task).toBeFocused();
  // the model new agents start with, picked under the task
  const homeModel = page.locator('.home .picker .trigger');
  await homeModel.click();
  await page.getByLabel('Search models').fill('pickle');
  await page.locator('.home .picker .pop button', { hasText: 'Big Pickle' }).click();
  await expect(homeModel).toContainText('Big Pickle');
  await task.fill('The scraper refresh fails with 401 after ten minutes. Find out why.');
  await task.press('Enter');
  const d = page.getByRole('region', { name: /^D · / });
  // it starts with that model, and the composer changes it
  const dModel = d.locator('.composer .picker .trigger');
  await expect(dModel).toContainText('Big Pickle');
  await dModel.click();
  await d.locator('.composer .picker .pop button', { hasText: 'Claude Sonnet 5.5' }).click();
  await expect(dModel).toContainText('Claude Sonnet 5.5');
  await expect(d.locator('h1.name')).toHaveAttribute('title', /Goal: The scraper refresh fails with 401 after ten minutes\./);
  await expect(d.locator('.user .body')).toContainText('Find out why');
  await expect(page.locator('.nav .agent').nth(3).locator('.name')).toHaveText('The scraper refresh fails with 401', { timeout: 20_000 });

  // --- subagents: launched by D, each a row with its state; one opens to its own conversation
  const dSession = page.getByRole('region', { name: 'D · The scraper refresh fails with 401' });
  await page.getByLabel('Message to D · The scraper refresh fails with 401').fill('Launch two subagents to dig into it.');
  await page.getByLabel('Message to D · The scraper refresh fails with 401').press('Enter');
  const rows = dSession.locator('.subrow');
  await expect(rows).toHaveCount(2, { timeout: 15_000 });
  await expect(rows.first()).toContainText('Find the signing key');
  await expect(rows.first()).toContainText('General');
  await expect(rows.first().locator('.substate')).toHaveText('Completed', { timeout: 20_000 });
  await expect(rows.nth(1).locator('.substate')).toHaveText('Completed', { timeout: 20_000 });
  await expect(dSession.locator('.received')).toHaveCount(3);
  await expect(dSession.locator('.received').filter({ hasText: 'Received result for' })).toHaveCount(2);
  // a command left running in the background: one line however long, and the conversation never scrolls sideways
  const bgCommand = dSession.locator('.received', { hasText: 'Background command completed' });
  await expect(bgCommand).toBeVisible();
  expect(await dSession.locator('.timeline').evaluate((e) => e.scrollWidth - e.clientWidth)).toBeLessThanOrEqual(0);
  expect((await bgCommand.boundingBox())!.height).toBeLessThan(30);
  await bgCommand.click();
  await expect(dSession.locator('.ctx', { hasText: 'RECYCLE_SAME_DEVICE' })).toBeVisible();
  expect(await dSession.locator('.timeline').evaluate((e) => e.scrollWidth - e.clientWidth)).toBeLessThanOrEqual(0);
  await rows.first().click();
  const sub = page.getByRole('region', { name: 'Subagent Find the signing key' });
  await expect(sub.locator('.here')).toContainText('General: Find the signing key');
  await expect(sub.locator('.text .md')).toContainText('sha256(ANDROID_ID');
  await expect(sub.locator('.tool').first()).toContainText('rizin');
  await sub.getByRole('button', { name: 'Subagent menu' }).click();
  await expect(sub.getByRole('menuitem', { name: 'Copy as Markdown' })).toBeVisible();
  await page.keyboard.press('Escape');
  await sub.locator('.crumb').first().click();
  await expect(dSession).toBeVisible();

  // --- the composer: / for opencode's commands, @ for files, an image attached, the model's effort
  const dBox = page.getByLabel('Message to D · The scraper refresh fails with 401');
  await dBox.fill('/nre');
  const commandList = dSession.getByRole('listbox', { name: 'Commands' });
  await expect(commandList.getByRole('option')).toHaveText([/\/nreview.*Review a file the nebula way/]);
  await dBox.press('Enter');
  await expect(dBox).toHaveValue('/nreview ');
  await dBox.pressSequentially('src/auth/refresh.ts');
  await dBox.press('Enter');
  await expect(dSession.locator('.user .body').last()).toHaveText('Review src/auth/refresh.ts carefully, the way the case asks.');
  await dBox.fill('Compare @refr');
  const fileList = dSession.getByRole('listbox', { name: 'Files and agents' });
  await expect(fileList.getByRole('option', { name: /src\/auth\/refresh\.ts/ })).toBeVisible();
  await fileList.getByRole('option', { name: /src\/auth\/refresh\.ts/ }).click();
  await expect(dBox).toHaveValue('Compare @src/auth/refresh.ts ');
  await dBox.pressSequentially('with this screenshot');
  const png = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');
  await dSession.locator('input[type=file]').setInputFiles({ name: 'login.png', mimeType: 'image/png', buffer: png });
  await expect(dSession.locator('.with .att.file')).toHaveCount(1);
  await expect(dSession.locator('.composer .thumb')).toHaveCount(1);
  // a model that does not read images is caught before sending
  const dModel2 = dSession.locator('.composer .picker .trigger');
  await dModel2.click();
  await dSession.locator('.composer .picker .pop button', { hasText: 'Big Pickle' }).click();
  await expect(dModel2).toContainText('Big Pickle');
  await dBox.press('Enter');
  await expect(page.locator('.toast', { hasText: 'Big Pickle does not read images' })).toBeVisible();
  await expect(dSession.locator('.composer .thumb')).toHaveCount(1);
  await dModel2.click();
  await dSession.locator('.composer .picker .pop button', { hasText: 'DeepSeek V4.1 Flash' }).click();
  await expect(dModel2).toContainText('DeepSeek V4.1 Flash');
  // its effort, among the model's own
  const effort = dSession.locator('.effort .trigger');
  await expect(effort).toHaveText('Default');
  await effort.click();
  await dSession.getByRole('menuitemradio', { name: 'high' }).click();
  await expect(effort).toHaveText('high');
  await dBox.press('Enter');
  const sent = dSession.locator('.user').last();
  await expect(sent.locator('.body')).toHaveText('Compare @src/auth/refresh.ts with this screenshot');
  await expect(sent.locator('.fchip')).toHaveText('src/auth/refresh.ts');
  await expect(sent.locator('.shot img')).toHaveCount(1);
  await expect(dSession.locator('.with')).toHaveCount(0);

  // --- what an agent leaves running in the background: seen, its output read as it comes, and stopped
  await dBox.fill('Run the ramp in the background and tell me when it ends.');
  await dBox.press('Enter');
  const bgJob = dSession.locator('.bg .job').first();
  await expect(bgJob).toContainText('Background command', { timeout: 15_000 });
  await expect(bgJob.locator('.cmd')).toContainText('run_ramp.py');
  await expect(page.locator('.nav .agent', { hasText: 'The scraper refresh fails with 401' }).locator('.spin')).toBeVisible();
  await bgJob.getByRole('button', { name: 'Output' }).click();
  await expect(bgJob.locator('.out')).toContainText('stage 200 rpm · minute 1');
  await expect(bgJob.locator('.out')).toContainText('minute 4', { timeout: 10_000 });
  await bgJob.getByRole('button', { name: 'Stop' }).click();
  // the output being read stays until it is hidden
  await expect(bgJob).toContainText('stopped', { timeout: 10_000 });
  await expect(bgJob.locator('.out')).toContainText('minute 4');
  await bgJob.getByRole('button', { name: 'Hide output' }).click();
  await expect(dSession.locator('.bg')).toContainText('1 finished in the background');
  await expect(dSession.locator('.bg .job')).toHaveCount(0);
  await dSession.locator('.bg .more').click();
  await expect(dSession.locator('.bg .job').first()).toContainText('stopped');
  // one whose opencode died: opencode has it as running for ever and a cancel does nothing; Stop says what is true
  // --- a command that holds the agent: a hint beside it, only while it runs; Ctrl+B, or the palette, and it goes on by
  // itself while the agent does too
  const waiting = dSession.locator('.tool.s-running', { has: page.locator('.hint') });
  await expect(waiting).toHaveCount(0);
  for (const how of ['key', 'palette']) {
    await dBox.fill('Wait for the build.');
    await dBox.press('Enter');
    await expect(waiting.locator('.hint')).toHaveText('Ctrl+B to background', { timeout: 15_000 });
    await expect(waiting.locator('.ttitle')).toContainText('make -C firmware all');
    if (how === 'key') await dBox.press('Control+b');
    else {
      await page.keyboard.press('Control+k');
      await page.getByPlaceholder(/./).last().fill('waits for');
      await page.keyboard.press('Enter');
    }
    await expect(waiting).toHaveCount(0);
    await expect(dSession.locator('.text').last()).toContainText('The build goes on by itself');
    await expect(dSession.locator('.notice').last()).toContainText('You moved what it was waiting for to the background');
    const moved = dSession.getByLabel('In the background').locator('.job.s-running');
    await expect(moved.locator('.cmd')).toContainText('make -C firmware all');
    await moved.getByRole('button', { name: 'Stop' }).click();
    await expect(moved).toHaveCount(0);
  }

  await dBox.fill('Run the lost probe in the background.');
  await dBox.press('Enter');
  const lost = dSession.locator('.bg .job.s-running');
  await expect(lost.locator('.cmd')).toHaveText('python3 /tmp/opencode/probe.py', { timeout: 15_000 });
  await lost.getByRole('button', { name: 'Stop' }).click();
  await expect(page.getByText('It had already ended: python3 /tmp/opencode/probe.py')).toBeVisible();
  await expect(lost).toHaveCount(0);
  await expect(dSession.locator('.bg .job').first()).toContainText('ended with its opencode');
  // one whose end was never told: it leaves by itself
  await dBox.fill('Run the missed probe in the background.');
  await dBox.press('Enter');
  await expect(lost).toHaveCount(1, { timeout: 15_000 });
  await expect(lost).toHaveCount(0, { timeout: 25_000 });
  await expect(dSession.locator('.bg')).toContainText('5 finished in the background');

  // --- the tools beside the agent: Files (Ctrl+P), a terminal, a side chat, pull requests, a page, the whole window
  const tools = page.getByRole('complementary', { name: 'Tools' });
  await page.keyboard.press('Control+p');
  await expect(page.getByLabel('Go to file')).toBeFocused();
  await page.keyboard.type('refr');
  await expect(tools.locator('.found button').first()).toContainText('src/auth/refresh.ts');
  await page.keyboard.press('Enter');
  await expect(tools.locator('.code')).toContainText("headers: { 'x-device-sig': sign(session) }");
  await tools.getByRole('button', { name: 'Add to message' }).click();
  await expect(page.getByLabel(/^Message to D · /)).toHaveValue(/Look at src\/auth\/refresh\.ts/);
  await page.getByLabel(/^Message to D · /).fill('');

  await page.keyboard.press('Control+`');
  await expect(tools.locator('.xterm')).toBeVisible();
  await tools.locator('.xterm').click();
  await page.keyboard.type('echo nebula-$((40+2))');
  await page.keyboard.press('Enter');
  await expect(tools.locator('.xterm-rows')).toContainText('nebula-42', { timeout: 10_000 });

  await page.keyboard.press('Control+Alt+s');
  const ask = page.getByLabel(/^Ask about /);
  await expect(ask).toBeEnabled({ timeout: 10_000 });
  await ask.fill('What did you try first?');
  await ask.press('Enter');
  await expect(tools.locator('.chat .user')).toContainText('What did you try first?');
  await expect(tools.locator('.chat .text').last()).toBeVisible({ timeout: 20_000 });

  await tools.getByRole('button', { name: 'Open a tool' }).click();
  await expect(tools.getByRole('heading', { name: 'Recent' })).toBeVisible();
  await tools.locator('.card', { hasText: 'Pull requests' }).click();
  await expect(tools.locator('.prs')).toContainText(/No repository to ask|open/, { timeout: 20_000 });
  await tools.getByRole('button', { name: 'Open a tool' }).click();
  await tools.locator('.card', { hasText: 'Browser' }).click();
  await tools.getByLabel('Address').fill(url());
  await tools.getByLabel('Address').press('Enter');
  await expect(tools.locator('iframe')).toHaveAttribute('src', url());
  await tools.getByRole('button', { name: 'Use the whole window' }).click();
  await expect(page.locator('.shell.expanded')).toBeVisible();
  await tools.getByRole('button', { name: 'Back beside the agent' }).click();
  await expect(page.locator('.shell.expanded')).toHaveCount(0);

  // --- Settings, as a page: the theme changes at once; Escape goes back
  await page.keyboard.press('Control+,');
  await expect(page.getByRole('heading', { name: 'General' })).toBeVisible();
  await page.getByRole('button', { name: 'Appearance' }).click();
  await page.getByRole('button', { name: 'Light' }).click();
  await expect(page.locator('html')).toHaveAttribute('data-theme', 'light');
  await page.getByRole('button', { name: 'Dark' }).click();
  await expect(page.locator('html')).toHaveAttribute('data-theme', 'dark');
  await page.getByRole('button', { name: 'Keyboard' }).click();
  await expect(page.locator('.page')).toContainText('A terminal in the workspace');
  // the look: tool calls folded, a color of one's own, the type larger, diffs side by side; all of it saved
  await page.getByRole('button', { name: 'Appearance' }).click();
  await page.getByLabel('Tool calls').selectOption('compact');
  await expect(page.locator('html')).toHaveAttribute('data-density', 'compact');
  await page.getByLabel('Background hex').fill('#101820');
  await page.getByLabel('Background hex').press('Enter');
  await expect.poll(() => page.evaluate(() => document.documentElement.style.getPropertyValue('--bg-1'))).toBe('#101820');
  await page.getByRole('button', { name: 'Advanced' }).click();
  await page.getByLabel('Code font size').fill('14');
  await page.getByLabel('Code font size').dispatchEvent('change');
  await expect.poll(() => page.evaluate(() => document.documentElement.style.getPropertyValue('--text-code'))).toBe('14px');
  await page.getByLabel('Diff view').selectOption('split');
  await page.getByRole('button', { name: 'Grid' }).click();
  await expect.poll(async () => ((await core(page, 'app.snapshot')) as { settings: { appearance: Record<string, unknown> } }).settings.appearance).toMatchObject({ density: 'compact', background: '#101820', codeSize: 14, diffView: 'split', home: 'grid' });
  // the zoom: Ctrl + and Ctrl −, Ctrl 0 back
  await page.keyboard.press('Control+=');
  await page.keyboard.press('Control+=');
  await expect.poll(() => page.evaluate(() => document.documentElement.style.zoom)).toBe('1.2');
  await page.keyboard.press('Control+-');
  await expect.poll(() => page.evaluate(() => document.documentElement.style.zoom)).toBe('1.1');
  await page.keyboard.press('Control+0');
  await expect.poll(() => page.evaluate(() => document.documentElement.style.zoom)).toBe('');
  // Session history: opencode's sessions, one archived in opencode and back
  await page.getByRole('button', { name: 'Session history' }).click();
  const histRow = page.locator('.htable .tr', { hasText: 'The scraper refresh fails with 401' });
  await expect(histRow).toContainText('Open');
  await histRow.getByRole('button', { name: /^More for/ }).click();
  await histRow.getByRole('menuitem', { name: 'Archive', exact: true }).click();
  await expect(histRow).toHaveCount(0);
  await page.getByRole('tab', { name: 'Archived' }).click();
  await page.locator('.htable .tr', { hasText: 'The scraper refresh fails with 401' }).getByRole('button', { name: /^More for/ }).click();
  await page.getByRole('menuitem', { name: 'Unarchive' }).click();
  await expect(page.locator('.htable .tr', { hasText: 'The scraper refresh fails with 401' })).toHaveCount(0);
  await page.getByRole('tab', { name: 'Active' }).click();
  await expect(page.locator('.htable .tr', { hasText: 'The scraper refresh fails with 401' })).toBeVisible();
  await page.keyboard.press('Escape');
  await expect(page.getByRole('heading', { name: 'General' })).toHaveCount(0);

  // --- Automations: one from a template, then run now: it opens an agent with its task
  await page.locator('.nav').getByRole('button', { name: 'Automations' }).click();
  await expect(page.getByRole('heading', { name: 'Automations', exact: true })).toBeVisible();
  await page.getByRole('button', { name: 'Browse templates' }).click();
  await page.locator('.tpls button', { hasText: 'Morning recap' }).click();
  await expect(page.getByLabel('Name')).toHaveValue('Morning recap');
  await page.getByRole('button', { name: 'Save' }).click();
  const recap = page.locator('.list .row', { hasText: 'Morning recap' });
  await expect(recap).toContainText('Weekdays at 09:00');
  const before = await page.locator('.nav .agent').count();
  await recap.getByRole('button', { name: 'Run now' }).click();
  await expect(page.locator('.nav .agent')).toHaveCount(before + 1);
  await expect(recap).toContainText(/last .*agent [A-Z]/);

  // --- Code Review: the hosts and their state
  await page.locator('.nav').getByRole('button', { name: 'Code Review' }).click();
  await expect(page.getByRole('heading', { name: /Review pull requests/ })).toBeVisible();
  await expect(page.locator('.hosts .host')).toHaveCount(2);

  // --- a new investigation from a template: its folder, opened, with the template's agent started on the task
  await page.locator('.nav').getByRole('button', { name: 'New investigation' }).click();
  const ni = page.getByRole('dialog', { name: 'New investigation' });
  await ni.getByRole('radio', { name: /Load test/ }).click();
  await ni.getByRole('button', { name: 'Continue' }).click();
  await ni.getByLabel(/^Name/).fill('case-3');
  await ni.getByLabel(/^What it is about/).fill('Measure the refresh fix before it ships.');
  await ni.getByRole('button', { name: 'Create investigation' }).click();
  await expect(ni).toBeHidden({ timeout: 15_000 });
  await expect(page.locator('.nav .ws:not(.away) .folder.open')).toContainText('case-3');
  await expect(page.locator('.nav .ws:not(.away) .agent .name')).toHaveText(['Load test']);

  // --- opencode sessions started elsewhere (its own window, a terminal) resumed as agents, from here and another folder
  const fake = process.env.NEBULA_E2E_FAKE!;
  const case3 = (await page.locator('.nav .ws:not(.away) .folder.open').getAttribute('title'))!;
  const oldSession = async (title: string, directory: string) => {
    const r = await (await fetch(`${fake}/api/session`, { method: 'POST', body: JSON.stringify({ location: { directory } }) })).json();
    await fetch(`${fake}/api/session/${r.data.id}`, { method: 'PATCH', body: JSON.stringify({ title }) });
    return r.data.id as string;
  };
  await oldSession('Old test: token expiry', case3);
  const elsewhere = await oldSession('Scraper elsewhere', '/srv/other-repo');
  await page.keyboard.press('Control+n');
  const resumeRow = page.locator('.resume .rrow', { hasText: 'Old test: token expiry' });
  await expect(resumeRow).toBeVisible();
  await resumeRow.click();
  await expect(page.getByRole('region', { name: 'B · Old test: token expiry' })).toBeVisible();
  await page.keyboard.press('Control+k');
  await page.getByLabel('Search commands').fill('resume a session');
  await page.keyboard.press('Enter');
  const resumeDialog = page.getByRole('dialog', { name: 'Resume a session' });
  await resumeDialog.getByRole('radio', { name: 'Every folder' }).click();
  const elsewhereRow = resumeDialog.locator('.row', { hasText: 'Scraper elsewhere' });
  await expect(elsewhereRow).toContainText('/srv/other-repo');
  await elsewhereRow.getByRole('button', { name: 'Move here' }).click();
  await expect(resumeDialog).toBeHidden();
  await expect(page.getByRole('region', { name: 'C · Scraper elsewhere' })).toBeVisible();
  expect((await (await fetch(`${fake}/api/session/${elsewhere}`)).json()).data.location.directory).toBe(case3);

  // --- an agent moved to another folder: the session goes there, and that folder becomes the workspace
  const focus = join(dirname(case3), 'focus');
  mkdirSync(focus);
  const cSession = page.getByRole('region', { name: 'C · Scraper elsewhere' });
  await cSession.getByRole('button', { name: 'More' }).click();
  await cSession.getByRole('menuitem', { name: /Move to another folder/ }).click();
  const moveDialog = page.getByRole('dialog', { name: /Move C · Scraper elsewhere/ });
  await moveDialog.getByLabel('Filter folders, or type a path').fill(focus); // no Enter: the path typed is where it goes, not the folder listed
  await moveDialog.getByRole('button', { name: /Move it here/ }).click();
  await expect(moveDialog).toBeHidden({ timeout: 15_000 });
  await expect(page.locator('.nav .ws:not(.away) .folder.open')).toContainText('focus');
  await expect(page.locator('.nav .ws:not(.away) .agent .name')).toHaveText(['Scraper elsewhere']);
  await expect(page.getByRole('region', { name: 'A · Scraper elsewhere' }).locator('.notice').last()).toContainText(`Moved from ${case3} to ${focus}`);
  expect((await (await fetch(`${fake}/api/session/${elsewhere}`)).json()).data.location.directory).toBe(focus);

  expect(errors, errors.join('\n')).toEqual([]);
});
