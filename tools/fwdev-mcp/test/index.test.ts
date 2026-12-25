// The real entry point (node dist/index.js) over stdio, against a process played by this test: what index.ts itself wires,
// the instructions and the tools' annotations, without a running server.

import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createServer, type Server } from "node:http";
import type { AddressInfo } from "node:net";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { afterAll, beforeAll, describe, expect, it, vi } from "vitest";
import { INSTRUCTIONS } from "../src/instructions.js";

const ROOT = join(dirname(fileURLToPath(import.meta.url)), "..");
const TOKEN = "entry-token";

describe("the gateway's entry point", () => {
    let dir: string;
    let fake: Server;
    let client: Client;

    beforeAll(async () => {
        // dist/ is what runs: built before every test file (test/global-setup.ts).
        fake = createServer((req, res) => {
            const reply = (status: number, body: unknown) => {
                res.writeHead(status, { "content-type": "application/json" });
                res.end(JSON.stringify(body));
            };
            if (req.headers["x-fw-token"] !== TOKEN) {
                return reply(401, { ok: false, error: "unauthorized" });
            }
            if (req.method === "GET" && req.url === "/commands") {
                return reply(200, [
                    { name: "tick.stats", description: "Reads", affinity: "any", effect: "reads", paramsSchema: { type: "object" } },
                    { name: "tick.pause", description: "Changes", affinity: "tick", effect: "changes", paramsSchema: { type: "object" } },
                ]);
            }
            req.resume();
            reply(200, { ok: true, result: { paused: false } });
        });
        await new Promise<void>((r) => fake.listen(0, "127.0.0.1", r));

        // The directory the gateway trusts: ours, and closed to the others.
        dir = mkdtempSync(join(tmpdir(), "fwdev-entry-"));
        const instances = join(dir, "fwdev", "instances");
        mkdirSync(instances, { recursive: true, mode: 0o700 });
        writeFileSync(join(instances, `${process.pid}.json`), JSON.stringify({ pid: process.pid, role: "server", name: "server", port: (fake.address() as AddressInfo).port, token: TOKEN, startedAt: "2026-12-19T00:00:00Z" }));

        client = new Client({ name: "entry", version: "0.0.0" });
        await client.connect(new StdioClientTransport({ command: process.execPath, args: [join(ROOT, "dist", "index.js")], env: { ...process.env, FW_DEV_DIR: dir } as Record<string, string>, stderr: "inherit" }));
    }, 60_000);

    afterAll(async () => {
        await client?.close();
        fake?.close();
        fake?.closeAllConnections();
        if (dir) {
            rmSync(dir, { recursive: true, force: true });
        }
    });

    it("gives the instructions and each tool's hint from the process's effect", async () => {
        expect(client.getInstructions()).toBe(INSTRUCTIONS);
        expect(client.getServerCapabilities()).toMatchObject({ tools: { listChanged: true }, resources: { listChanged: true } });

        // The gateway finds the process within a pass or two of its own timer.
        const tools = await vi.waitFor(
            async () => {
                const listed = (await client.listTools()).tools;
                expect(listed.map((t) => t.name)).toContain("server.tick.stats");
                return listed;
            },
            { timeout: 15_000, interval: 100 },
        );
        expect(tools.find((t) => t.name === "fwdev.instances")?.annotations?.readOnlyHint).toBe(true);
        expect(tools.find((t) => t.name === "server.tick.stats")?.annotations?.readOnlyHint).toBe(true);
        expect(tools.find((t) => t.name === "server.tick.pause")?.annotations?.readOnlyHint).toBe(false);
        // A reading command is a resource, read through the same process.
        expect(JSON.parse((await client.readResource({ uri: "fwdev://server/tick.stats" })).contents[0].text as string)).toEqual({ paused: false });
    }, 30_000);
});
