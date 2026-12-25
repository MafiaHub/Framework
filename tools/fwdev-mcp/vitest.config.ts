import { defineConfig } from "vitest/config";

export default defineConfig({
    test: {
        // dist/ is built once, before any test file runs: two of them start `node dist/index.js`.
        globalSetup: ["test/global-setup.ts"],
    },
});
