import { defineConfig } from '@playwright/test';

// The desktop app over its webview's debugging port (see desktop.spec.ts); nothing is started here
export default defineConfig({ testDir: '.', timeout: 120_000, expect: { timeout: 15_000 }, workers: 1, reporter: [['list']] });
