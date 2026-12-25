// Runs once, in vitest's own process, before the workers of the test files are created: dist/ is what the tests of the
// entry point start (index.test.ts, e2e.test.ts), and none of them sees it half written.

import { spawnSync } from "node:child_process";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");

// The most the build may take, in milliseconds: a bound against a compiler that hangs, far above what it takes.
const BUILD_TIMEOUT_MS = 120_000;

export function setup(): void {
    // Built when it is missing or older than src/, as `npm start` does.
    const built = spawnSync(process.execPath, [join(ROOT, "scripts", "ensure-build.mjs")], { cwd: ROOT, stdio: ["ignore", "inherit", "inherit"], timeout: BUILD_TIMEOUT_MS });
    if (built.error) {
        throw new Error(`fwdev-mcp: dist/ was not built: ${built.error.message}`, { cause: built.error });
    }
    if (built.status !== 0) {
        throw new Error(`fwdev-mcp: dist/ was not built: scripts/ensure-build.mjs ended with ${built.status === null ? `signal ${built.signal}` : `status ${built.status}`}`);
    }
}
