// prestart: rebuild dist/ with tsc when it is missing or older than src/ (or tsconfig/package.json).
// stdout belongs to the MCP JSON-RPC stream, so everything here goes to stderr.
import { spawnSync } from "node:child_process";
import { existsSync, readdirSync, statSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const root = join(dirname(fileURLToPath(import.meta.url)), "..");
const out = join(root, "dist", "index.js");

function newest(p) {
    const s = statSync(p);
    if (!s.isDirectory()) {
        return s.mtimeMs;
    }
    return Math.max(0, ...readdirSync(p).map((e) => newest(join(p, e))));
}

const inputs = ["src", "tsconfig.json", "package.json"].map((p) => join(root, p));
if (existsSync(out) && statSync(out).mtimeMs >= Math.max(...inputs.map(newest))) {
    process.exit(0);
}

const tsc = join(root, "node_modules", "typescript", "bin", "tsc");
if (!existsSync(tsc)) {
    console.error("fwdev-mcp: dist/ is missing or stale and dependencies are not installed; run `npm ci` in tools/fwdev-mcp");
    process.exit(1);
}
console.error("fwdev-mcp: building (dist/ missing or older than src/)");
const r = spawnSync(process.execPath, [tsc, "-p", root], { cwd: root, stdio: ["ignore", process.stderr, process.stderr] });
process.exit(r.status ?? 1);
