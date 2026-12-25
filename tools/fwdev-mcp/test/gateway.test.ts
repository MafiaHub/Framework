import { spawn } from "node:child_process";
import { chmodSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { createServer, type Server } from "node:http";
import type { AddressInfo } from "node:net";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { Server as McpLowServer } from "@modelcontextprotocol/sdk/server/index.js";
import { ToolListChangedNotificationSchema } from "@modelcontextprotocol/sdk/types.js";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { listInstances } from "../src/discovery.ts";
import { Gateway } from "../src/gateway.ts";
import { INSTRUCTIONS } from "../src/instructions.ts";

const TOKEN = "secret-token";

interface Fake {
    server: Server;
    port: number;
    calls: { name: string; params: unknown; token: string | undefined }[];
}

async function startFake(): Promise<Fake> {
    const fake: Fake = { server: undefined as unknown as Server, port: 0, calls: [] };
    fake.server = createServer((req, res) => {
        const reply = (status: number, body: unknown) => {
            res.writeHead(status, { "content-type": "application/json" });
            res.end(JSON.stringify(body));
        };
        const token = req.headers["x-fw-token"] as string | undefined;
        if (token !== TOKEN) {
            return reply(401, { ok: false, error: "unauthorized" });
        }
        if (req.method === "GET" && req.url === "/commands") {
            return reply(200, [
                { name: "echo", description: "Echo params", affinity: "any", effect: "reads", paramsSchema: { type: "object", properties: { msg: { type: "string" } } } },
                { name: "fail", description: "Always fails", affinity: "tick", effect: "changes", paramsSchema: { type: "object" } },
                { name: "count", description: "Returns a number", affinity: "any", effect: "reads", paramsSchema: { type: "object" } },
                { name: "rich", description: "Keywords zod drops", affinity: "any", paramsSchema: RICH_SCHEMA },
                { name: "need", description: "Needs an id", affinity: "any", effect: "reads", paramsSchema: { type: "object", properties: { id: { type: "integer" } }, required: ["id"] } },
            ]);
        }
        if (req.method === "POST" && req.url === "/call") {
            let data = "";
            req.on("data", (c) => (data += c));
            req.on("end", () => {
                const body = JSON.parse(data) as { name: string; params: unknown };
                fake.calls.push({ ...body, token });
                if (body.name === "echo") {
                    return reply(200, { ok: true, result: { echoed: body.params } });
                }
                if (body.name === "count") {
                    return reply(200, { ok: true, result: 42 });
                }
                if (body.name === "need") {
                    if ((body.params as { id?: unknown }).id === 0) {
                        return reply(200, { ok: false, error: "no entity 0" });
                    }
                    return reply(200, { ok: true, result: { got: body.params } });
                }
                return reply(200, { ok: false, error: "boom" });
            });
            return;
        }
        reply(404, {});
    });
    await new Promise<void>((r) => fake.server.listen(0, "127.0.0.1", r));
    fake.port = (fake.server.address() as AddressInfo).port;
    return fake;
}

async function startHung(): Promise<Fake> {
    const fake: Fake = {
        server: createServer(() => {
            /* never answers */
        }),
        port: 0,
        calls: [],
    };
    await new Promise<void>((r) => fake.server.listen(0, "127.0.0.1", r));
    fake.port = (fake.server.address() as AddressInfo).port;
    return fake;
}

async function deadPid(): Promise<number> {
    const child = spawn(process.execPath, ["-e", ""]);
    await new Promise((r) => child.on("exit", r));
    return child.pid!;
}

const RICH_SCHEMA = {
    type: "object",
    $comment: "kept verbatim by the gateway",
    properties: {
        level: { type: "integer", minimum: 1, examples: [1, 5], $comment: "nested comment" },
        mode: { enum: ["a", "b"], default: "a" },
    },
    required: ["level"],
    additionalProperties: false,
    examples: [{ level: 2, mode: "b" }],
};

let dir: string;
let fakes: Fake[];
let gateway: Gateway;
let client: Client;

function writeInstance(pid: number, name: string, port: number, token = TOKEN) {
    writeFileSync(join(dir, `${pid}.json`), JSON.stringify({ pid, role: "server", name, port, token, startedAt: "2026-11-18T00:00:00Z" }));
}

async function toolNames(): Promise<string[]> {
    return (await client.listTools()).tools.map((t) => t.name).sort();
}

beforeEach(async () => {
    dir = mkdtempSync(join(tmpdir(), "fwdev-mcp-test-"));
    fakes = [];
    const server = new McpLowServer({ name: "fwdev", version: "0.0.0" }, { instructions: INSTRUCTIONS });
    gateway = new Gateway(server, { dir });
    const [a, b] = InMemoryTransport.createLinkedPair();
    await server.connect(a);
    client = new Client({ name: "test", version: "0.0.0" });
    await client.connect(b);
});

afterEach(async () => {
    gateway.stop();
    await client.close();
    for (const f of fakes) {
        f.server.close();
    }
    rmSync(dir, { recursive: true, force: true });
});

describe("fwdev gateway", () => {
    it("exposes instance tools", async () => {
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await gateway.reconcile();
        const tools = (await client.listTools()).tools;
        const names = tools.map((t) => t.name).sort();
        expect(names).toEqual(["fwdev.instances", "srv.count", "srv.echo", "srv.fail", "srv.need", "srv.rich"]);
        const echo = tools.find((t) => t.name === "srv.echo")!;
        expect(echo.description).toBe("Echo params");
        expect(echo.inputSchema.properties).toMatchObject({ msg: { type: "string" } });

        const inst = await client.callTool({ name: "fwdev.instances", arguments: {} });
        expect(inst.structuredContent).toMatchObject({
            instances: [{ name: "srv", role: "server", pid: process.pid, port: f.port, commandCount: 5 }],
        });
    });

    it("forwards calls with token", async () => {
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await gateway.reconcile();
        const r = await client.callTool({ name: "srv.echo", arguments: { msg: "hi" } });
        expect(r.isError).toBeFalsy();
        expect(r.structuredContent).toEqual({ echoed: { msg: "hi" } });
        expect(r.content).toEqual([{ type: "text", text: JSON.stringify({ echoed: { msg: "hi" } }) }]);
        expect(f.calls).toEqual([{ name: "echo", params: { msg: "hi" }, token: TOKEN }]);

        const n = await client.callTool({ name: "srv.count", arguments: {} });
        expect(n.structuredContent).toEqual({ value: 42 });
    });

    it("removes tools when instance dies", async () => {
        const f = await startFake();
        fakes.push(f);
        const child = spawn(process.execPath, ["-e", "setInterval(()=>{},1000)"]);
        try {
            writeInstance(child.pid!, "srv", f.port);
            await gateway.reconcile();
            expect(await toolNames()).toContain("srv.echo");
        } finally {
            child.kill();
            await new Promise((r) => child.on("exit", r));
        }
        await gateway.reconcile();
        expect(await toolNames()).toEqual(["fwdev.instances"]);
    });

    it("skips stale file with dead pid", async () => {
        const f = await startFake();
        fakes.push(f);
        const pid = await deadPid();
        writeInstance(pid, "srv", f.port);
        writeFileSync(join(dir, "garbage.json"), "{not json");
        expect(listInstances(dir)).toEqual([]);
        await gateway.reconcile();
        expect(await toolNames()).toEqual(["fwdev.instances"]);
    });

    it("skips instance files not owned by current user", async () => {
        // Foreign uids cannot be created without root; cover the symlink/mode rejections, which share the
        // same lstat-based check (regular file + uid === process.getuid()).
        if (process.platform === "win32") {
            return;
        }
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        expect(listInstances(dir)).toHaveLength(1);
        // A symlinked instance file is skipped.
        const other = mkdtempSync(join(tmpdir(), "fwdev-other-"));
        try {
            writeFileSync(join(other, "x.json"), JSON.stringify({ pid: process.pid, name: "evil", port: f.port, token: TOKEN }));
            symlinkSync(join(other, "x.json"), join(dir, "evil.json"));
            expect(listInstances(dir).map((i) => i.name)).toEqual(["srv"]);
            // A symlinked instances dir is not trusted.
            const link = join(other, "link");
            symlinkSync(dir, link);
            expect(listInstances(link)).toEqual([]);
            // A group/other-accessible dir is not trusted.
            chmodSync(dir, 0o777);
            expect(listInstances(dir)).toEqual([]);
            chmodSync(dir, 0o700);
            expect(listInstances(dir)).toHaveLength(1);
        } finally {
            rmSync(other, { recursive: true, force: true });
        }
    });

    it("disambiguates duplicate names", async () => {
        const f1 = await startFake();
        const f2 = await startFake();
        fakes.push(f1, f2);
        const child = spawn(process.execPath, ["-e", "setInterval(()=>{},1000)"]);
        try {
            writeInstance(process.pid, "srv", f1.port);
            await gateway.reconcile();
            writeInstance(child.pid!, "srv", f2.port);
            await gateway.reconcile();
            expect(await toolNames()).toContain("srv-2.echo");
            await client.callTool({ name: "srv-2.echo", arguments: { msg: "x" } });
            expect(f2.calls).toHaveLength(1);
            expect(f1.calls).toHaveLength(0);
            await gateway.reconcile(); // stable while it lives
            expect(await toolNames()).toContain("srv-2.echo");
            expect(await toolNames()).toContain("srv.echo");
        } finally {
            child.kill();
            await new Promise((r) => child.on("exit", r));
        }
    });

    it("tools/list returns instance schemas verbatim", async () => {
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await gateway.reconcile();
        const served = (await (await fetch(`http://127.0.0.1:${f.port}/commands`, { headers: { "X-Fw-Token": TOKEN } })).json()) as { name: string; paramsSchema: unknown }[];
        const tools = (await client.listTools()).tools;
        for (const c of served) {
            expect(tools.find((t) => t.name === `srv.${c.name}`)?.inputSchema).toStrictEqual(c.paramsSchema);
        }
        expect(tools.find((t) => t.name === "srv.rich")?.inputSchema).toStrictEqual(RICH_SCHEMA);
    });

    it("marks reading commands read-only and the others not", async () => {
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await gateway.reconcile();
        const tools = (await client.listTools()).tools;
        const hint = (name: string) => tools.find((t) => t.name === name)?.annotations?.readOnlyHint;
        expect(hint("srv.echo")).toBe(true);
        expect(hint("srv.count")).toBe(true);
        expect(hint("srv.fail")).toBe(false);
        expect(hint("srv.rich")).toBe(false); // no effect given: treated as changing
        expect(hint("fwdev.instances")).toBe(true);
    });

    it("gives instructions at initialization", () => {
        const instructions = client.getInstructions() ?? "";
        expect(instructions).toBe(INSTRUCTIONS);
        // What an agent must be told: where to start, how tools are named, to pause before
        // stepping, what to ask for what happened and for what is slow, and where the command table is.
        for (const point of ["`fwdev.instances` first", "`<instance>.<command>`", "read-only", "`tick.pause` before `tick.step`", "`events.query`", "`logs.query`", "`timing.systems`", "`docs/devtools.md`"]) {
            expect(instructions, point).toContain(point);
        }
        // Every client pays for them in each session.
        expect(instructions.split(/\s+/).filter((word) => word !== "").length).toBeLessThan(150);
    });

    it("maps errors to isError", async () => {
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await gateway.reconcile();
        const r = await client.callTool({ name: "srv.fail", arguments: {} });
        expect(r.isError).toBe(true);
        expect(JSON.stringify(r.content)).toContain("boom");

        f.server.close();
        f.server.closeAllConnections();
        await new Promise((r) => setTimeout(r, 20));
        const r2 = await client.callTool({ name: "srv.echo", arguments: {} });
        expect(r2.isError).toBe(true);
        expect(JSON.stringify(r2.content)).toMatch(/srv/);
    });

    it("removes tools of unresponsive instance", async () => {
        const f = await startFake();
        fakes.push(f);
        gateway.stop();
        const server = new McpLowServer({ name: "fwdev", version: "0.0.0" });
        const g = new Gateway(server, { dir, refreshMs: 0, commandsTimeoutMs: 200 });
        const [a, b] = InMemoryTransport.createLinkedPair();
        await server.connect(a);
        const c = new Client({ name: "t2", version: "0.0.0" });
        await c.connect(b);
        const names = async () => (await c.listTools()).tools.map((t) => t.name);
        writeInstance(process.pid, "srv", f.port); // our own pid: alive forever, like a reused pid
        await g.reconcile();
        expect(await names()).toContain("srv.echo");
        f.server.close();
        f.server.closeAllConnections();
        await g.reconcile();
        await g.reconcile();
        expect(await names()).toContain("srv.echo"); // two failures tolerated
        await g.reconcile();
        expect(await names()).toEqual(["fwdev.instances"]);
        await c.close();
    });

    it("token change re-registers", async () => {
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await gateway.reconcile();
        writeInstance(process.pid, "srv", f.port, "other-token"); // new process: token differs
        await gateway.reconcile();
        expect(await toolNames()).toEqual(["fwdev.instances"]); // 401 from fake: dropped, not kept stale
        writeInstance(process.pid, "srv", f.port, TOKEN);
        await gateway.reconcile();
        await client.callTool({ name: "srv.echo", arguments: {} });
        expect(f.calls.at(-1)?.token).toBe(TOKEN);
    });

    it("hung instance does not block others", async () => {
        const hung = await startHung();
        const f = await startFake();
        fakes.push(hung, f);
        const child = spawn(process.execPath, ["-e", "setInterval(()=>{},1000)"]);
        try {
            writeInstance(child.pid!, "hung", hung.port);
            writeInstance(process.pid, "srv", f.port);
            gateway.stop();
            const server = new McpLowServer({ name: "fwdev", version: "0.0.0" });
            const g = new Gateway(server, { dir, refreshMs: 0, commandsTimeoutMs: 300 });
            const [a, b] = InMemoryTransport.createLinkedPair();
            await server.connect(a);
            const c = new Client({ name: "t3", version: "0.0.0" });
            await c.connect(b);
            await g.reconcile(); // ends with the 300 ms timeout of the hung one's /commands; the test's own timeout bounds it
            expect((await c.listTools()).tools.map((t) => t.name)).toContain("srv.echo");
            await c.close();
        } finally {
            child.kill();
            await new Promise((r) => child.on("exit", r));
        }
    }, 10_000);

    it("says that a command may still be running when its process stops answering", async () => {
        const f = await startFake();
        fakes.push(f);
        gateway.stop();
        const server = new McpLowServer({ name: "fwdev", version: "0.0.0" });
        const g = new Gateway(server, { dir, requestTimeoutMs: 200 });
        const [a, b] = InMemoryTransport.createLinkedPair();
        await server.connect(a);
        const c = new Client({ name: "t4", version: "0.0.0" });
        await c.connect(b);
        writeInstance(process.pid, "srv", f.port);
        await g.reconcile();
        f.server.removeAllListeners("request"); // it accepts the connection and never answers, like a process stopped in a debugger

        const silent = await c.callTool({ name: "srv.count", arguments: {} });
        expect(silent.isError).toBe(true);
        expect(JSON.stringify(silent.content)).toMatch(/srv .*0\.2 s.*may still be running/);
        f.server.closeAllConnections();
        await c.close();
    });

    it("does not start again when stopped during a pass", async () => {
        const g = new Gateway(new McpLowServer({ name: "fwdev", version: "0.0.0" }), { dir, intervalMs: 1 });
        let passes = 0;
        const pass = g.reconcile.bind(g);
        g.reconcile = () => {
            passes++;
            return pass();
        };
        g.start();
        g.stop(); // the first pass is still in flight
        await new Promise((r) => setTimeout(r, 50));
        expect(passes).toBe(1);
    });

    it("tells the client when the tools changed, and only then", async () => {
        let seen = 0;
        client.setNotificationHandler(ToolListChangedNotificationSchema, () => {
            seen++;
        });
        // Waits for the notifications of a pass, then makes a request: a notification too many would come before its answer.
        const pass = async (expected: number) => {
            await gateway.reconcile();
            await vi.waitFor(() => expect(seen).toBe(expected));
            await client.listTools();
            expect(seen).toBe(expected);
        };

        await pass(0); // nothing changed
        const f = await startFake();
        fakes.push(f);
        writeInstance(process.pid, "srv", f.port);
        await pass(1); // an instance came
        await pass(1);
        rmSync(join(dir, `${process.pid}.json`));
        await pass(2); // and went
    });
});
