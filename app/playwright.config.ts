import { defineConfig } from '@playwright/test';

// The UI in Chrome against nebula-core and the fake opencode (tests/e2e/setup.ts starts both)
export default defineConfig({
  testDir: 'tests/e2e',
  timeout: 150_000,
  expect: { timeout: 10_000 },
  fullyParallel: false,
  workers: 1,
  retries: 0,
  reporter: [['list']],
  globalSetup: './tests/e2e/setup.ts',
  use: {
    // one that is not there says so before the whole test runs out
    actionTimeout: 15_000,
    channel: 'chrome',
    viewport: { width: 1480, height: 920 },
    colorScheme: 'dark',
    trace: 'retain-on-failure',
  },
});
