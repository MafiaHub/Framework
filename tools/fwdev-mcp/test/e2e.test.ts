// End-to-end: a real Framework server (FrameworkDevtoolsHost) <-> gateway (node dist/index.js) <-> MCP SDK client.
// Runs only when FW_DEVTOOLS_HOST points at a built FrameworkDevtoolsHost (CI sets it after the C++ build).

import { type ChildProcess, spawn } from "node:child_process";
import { createSocket } from "node:dgram";
import { once } from "node:events";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";

const BIN = process.env.FW_DEVTOOLS_HOST;
const GATEWAY = join(dirname(fileURLToPath(import.meta.url)), "..", "dist", "index.js");
const TRANSFORM = "Framework.Networking.Replication.FrameworkProtocol.Transform";

async function waitFor(fn: () => Promise<boolean>, timeoutMs: number, what: string): Promise<void> {
    const deadline = Date.now() + timeoutMs;
    while (!(await fn())) {
        if (Date.now() > deadline) {
            throw new Error(`timed out waiting for ${what}`);
        }
        await new Promise((r) => setTimeout(r, 100));
    }
}

/** A port free for both the game (UDP) and the server's HTTP (TCP): the host uses one number for the two. */
async function freePort(): Promise<number> {
    for (let attempt = 0; attempt < 20; attempt++) {
        const tcp = createServer();
        const udp = createSocket("udp4");
        try {
            tcp.listen(0, "127.0.0.1");
            await once(tcp, "listening");
            const { port } = tcp.address() as { port: number };
            udp.bind(port, "127.0.0.1");
            await once(udp, "listening"); // rejects when the bind fails
            return port;
        } catch {
            // another program has the UDP port
        } finally {
            await new Promise((r) => tcp.close(r));
            try {
                udp.close();
            } catch {
                // never bound
            }
        }
    }
    throw new Error("no port is free for both TCP and UDP");
}

describe.skipIf(!BIN)("e2e: a Framework server through the gateway", () => {
    let dir: string;
    let host: ChildProcess;
    let exited: Promise<number | null>;
    let client: Client;

    beforeAll(async () => {
        dir = mkdtempSync(join(tmpdir(), "fwdev-e2e-"));
        const demo = join(dir, "resources", "demo");
        mkdirSync(demo, { recursive: true });
        writeFileSync(join(demo, "package.json"), JSON.stringify({ name: "demo", version: "1.0.0", main: "server.js", mafiahub: { server: "server.js", client: "client.js" } }));
        writeFileSync(join(demo, "client.js"), "");
        writeFileSync(join(demo, "server.js"), "globalThis.answer = 42;\nEvents.on('fail', () => { throw new Error('from the demo'); });\n");
        const env = { ...process.env, FW_DEV_DIR: dir };
        host = spawn(BIN!, ["--port", String(await freePort())], { cwd: dir, env, stdio: ["ignore", "inherit", "inherit"] });
        exited = new Promise((r) => host.on("exit", (code) => r(code)));
        client = new Client({ name: "e2e", version: "0.0.0" });
        await client.connect(new StdioClientTransport({ command: process.execPath, args: [GATEWAY], env: env as Record<string, string>, stderr: "inherit" }));
    }, 30_000);

    afterAll(async () => {
        await client?.close();
        if (host && host.exitCode === null && host.signalCode === null) {
            host.kill("SIGKILL");
            await exited;
        }
        if (dir) {
            rmSync(dir, { recursive: true, force: true });
        }
    });

    const hasTools = async () => (await client.listTools()).tools.some((t) => t.name === "server.ecs.query");
    const call = async (name: string, args: Record<string, unknown> = {}): Promise<any> => {
        const answer = (await client.callTool({ name: `server.${name}`, arguments: args })) as { isError?: boolean; content: { text?: string }[] };
        const text = answer.content[0]?.text ?? "";
        if (answer.isError) {
            throw new Error(text);
        }
        return JSON.parse(text);
    };
    const read = async (uri: string) => JSON.parse((await client.readResource({ uri: `fwdev://server/${uri}` })).contents[0].text as string);

    it("inspects and drives the server, and drops its tools when it exits", async () => {
        await waitFor(hasTools, 20_000, "the server's tools");
        const tools = (await client.listTools()).tools;
        expect(tools.find((t) => t.name === "server.tick.stats")?.annotations?.readOnlyHint).toBe(true);
        expect(tools.find((t) => t.name === "server.script.eval")?.annotations?.readOnlyHint).toBe(false);
        expect(await call("process.info")).toMatchObject({ role: "server", name: "server", pid: host.pid });

        // The world, as a tool and as a resource whose query values the schema types.
        await waitFor(async () => (await call("ecs.query", { expr: TRANSFORM })).total === 10, 10_000, "the host's ten entities");
        expect((await read(`ecs.query?expr=${TRANSFORM}&limit=3&offset=8`)).results).toHaveLength(2);
        const near = await call("ecs.query", { expr: TRANSFORM, near: { component: "Transform", at: [9, 0, 0], radius: 1.5 } });
        expect(near.results.map((r: { distance: number }) => r.distance)).toEqual([0, 1]);
        const networkId = near.results[0].networkId;
        expect((await call("ecs.set", { networkId, component: "Transform", value: { position: { x: 50 } } })).replicated).toBe(true);
        expect((await call("ecs.get", { networkId, component: "Transform" })).position.x).toBe(50);
        expect((await call("events.query", { kinds: ["entity."] })).events).toHaveLength(10);

        // Scripts.
        expect((await call("script.eval", { name: "demo", code: "answer" })).value).toBe(42);
        await call("script.emit", { name: "fail" });
        expect((await call("script.errors", { name: "demo" })).errors[0].message).toContain("from the demo");
        expect((await call("logs.query", { contains: "from the demo" })).records[0]).toMatchObject({ level: "error" });
        await expect(client.readResource({ uri: "fwdev://server/tick.pause" })).rejects.toThrow(/not a reading command/);

        // The tick.
        await call("tick.pause");
        const held = (await call("tick.stats")).ticks;
        await call("tick.step", { count: 3 });
        await waitFor(async () => (await call("tick.stats")).ticks === held + 3, 5_000, "three ticks");
        expect(await read("tick.stats")).toMatchObject({ paused: true, ticks: held + 3 });
        await call("tick.resume");
        expect((await call("timing.systems")).systems.length).toBeGreaterThan(0);
        expect((await call("tick.setRate", { hz: 120 })).rateHz).toBeCloseTo(120);

        // The session, with nobody in it.
        expect(await call("host.info")).toMatchObject({ role: "server", mod: "Devtools host", listening: true });
        expect(await read("admission.stats")).toMatchObject({ admitted: 0, refused: 0 });
        expect((await read("delivery.offer")).resources).toHaveLength(1);
        expect(await call("chat.broadcast", { text: "anyone?" })).toEqual({ connections: 0 });
        await expect(call("voice.set", { player: "12", muted: true })).rejects.toThrow(/no player has that guid/);

        if (process.platform === "win32") {
            host.kill(); // Windows has no signal to ask with
            await exited;
        } else {
            host.kill("SIGTERM");
            expect(await exited).toBe(0);
            const instances = join(dir, "fwdev", "instances");
            expect(existsSync(instances) ? readdirSync(instances) : []).toEqual([]);
        }
        await waitFor(async () => !(await hasTools()), 15_000, "the server's tools to go");
    }, 60_000);
});
