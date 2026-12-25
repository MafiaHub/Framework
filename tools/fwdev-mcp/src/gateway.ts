import type { Server } from "@modelcontextprotocol/sdk/server/index.js";
import {
    CallToolRequestSchema,
    type CallToolResult,
    ErrorCode,
    ListResourcesRequestSchema,
    ListResourceTemplatesRequestSchema,
    ListToolsRequestSchema,
    McpError,
    ReadResourceRequestSchema,
    type Resource,
    type ResourceTemplate,
    type Tool,
} from "@modelcontextprotocol/sdk/types.js";
import { type Instance, listInstances } from "./discovery.js";
import { hasRequired, INSTANCES_URI, parameterNames, parseUri, resourceTemplate, resourceUri, typedParams } from "./resources.js";

export interface Command {
    name: string;
    description: string;
    paramsSchema: unknown;
    affinity: string;
    /** Absent from a process older than the field: treated as changing. */
    effect?: "reads" | "changes";
}

export interface GatewayOptions {
    dir: string;
    /** Reconcile period (ms). */
    intervalMs?: number;
    /** Commands are refetched when the instance file mtime changes, or at least this often (ms). */
    refreshMs?: number;
    /** Timeout for POST /call (ms). */
    requestTimeoutMs?: number;
    /** Timeout for GET /commands (ms); short so one hung instance cannot stall discovery. */
    commandsTimeoutMs?: number;
    /** Consecutive failed /commands fetches after which a registered instance is dropped. */
    maxFailures?: number;
}

type FetchResult = { kind: "ok"; commands: Command[] } | { kind: "unauthorized" } | { kind: "failed" };

interface Live {
    inst: Instance;
    alias: string;
    commands: Command[];
    fetchedAt: number;
    failures: number;
    tools: string[]; // names this instance owns in Gateway.tools
}

interface ToolEntry {
    def: Tool;
    run: (args: Record<string, unknown>) => Promise<CallToolResult> | CallToolResult;
}

/** Instance schemas are forwarded verbatim; anything that is not an object schema is wrapped permissively. */
function inputSchema(schema: unknown): Tool["inputSchema"] {
    if (schema && typeof schema === "object" && (schema as { type?: unknown }).type === "object") {
        return schema as Tool["inputSchema"];
    }
    return { type: "object" };
}

function text(t: string, isError = false): CallToolResult {
    return { content: [{ type: "text", text: t }], ...(isError ? { isError: true } : {}) };
}

const INSTANCES_DESCRIPTION = "List live MafiaHub dev processes (name, role, pid, port, startedAt, commandCount).";
const JSON_MIME = "application/json";

function refused(message: string): McpError {
    return new McpError(ErrorCode.InvalidParams, message);
}

/** How a call of a command ended: its result, its own error, or no answer from the process (it is gone, it timed out, or it answered something else). */
type Outcome = { kind: "ok"; result: unknown } | { kind: "error"; message: string } | { kind: "unreachable"; message: string };

/** True when a URI can be written for the alias: `encodeURIComponent` refuses a lone surrogate. */
function encodable(alias: string): boolean {
    try {
        encodeURIComponent(alias);
        return true;
    } catch {
        return false;
    }
}

export class Gateway {
    private live = new Map<number, Live>(); // by pid
    private tools = new Map<string, ToolEntry>(); // tools/list order = insertion order
    private timer: NodeJS.Timeout | undefined;
    private started = false;
    private running: Promise<void> | undefined;
    private readonly intervalMs: number;
    private readonly refreshMs: number;
    private readonly timeoutMs: number;
    private readonly commandsTimeoutMs: number;
    private readonly maxFailures: number;

    constructor(
        private readonly server: Server,
        private readonly opts: GatewayOptions,
    ) {
        this.intervalMs = opts.intervalMs ?? 1000;
        this.refreshMs = opts.refreshMs ?? 10_000;
        this.timeoutMs = opts.requestTimeoutMs ?? 30_000;
        this.commandsTimeoutMs = opts.commandsTimeoutMs ?? 2000;
        this.maxFailures = opts.maxFailures ?? 3;
        // Low-level Server: tools/list returns each instance's JSON Schema as-is (McpServer would round-trip it via zod).
        // Resources are derived from the reading commands; there is no subscription: a client reads again for a newer value.
        server.registerCapabilities({ tools: { listChanged: true }, resources: { listChanged: true } });
        this.tools.set("fwdev.instances", {
            def: {
                name: "fwdev.instances",
                description: INSTANCES_DESCRIPTION,
                inputSchema: { type: "object" },
                annotations: { readOnlyHint: true },
            },
            run: () => {
                const instances = this.instances();
                return { content: [{ type: "text", text: JSON.stringify(instances) }], structuredContent: { instances } };
            },
        });
        server.setRequestHandler(ListToolsRequestSchema, () => ({ tools: [...this.tools.values()].map((t) => t.def) }));
        server.setRequestHandler(CallToolRequestSchema, async (req) => {
            const t = this.tools.get(req.params.name);
            if (!t) {
                return text(`fwdev: unknown tool ${req.params.name}`, true);
            }
            return t.run(req.params.arguments ?? {});
        });
        server.setRequestHandler(ListResourcesRequestSchema, () => ({ resources: this.resources() }));
        server.setRequestHandler(ListResourceTemplatesRequestSchema, () => ({ resourceTemplates: this.resourceTemplates() }));
        server.setRequestHandler(ReadResourceRequestSchema, async (req) => {
            const uri = req.params.uri;
            return { contents: [{ uri, mimeType: JSON_MIME, text: await this.read(uri) }] };
        });
    }

    start(): void {
        this.started = true;
        const tick = () => {
            this.reconcile()
                .catch((e: unknown) => {
                    console.error(`fwdev-mcp: reconcile failed: ${e instanceof Error ? e.stack : String(e)}`);
                })
                .finally(() => {
                    // stop() may have come while the pass was in flight.
                    if (this.started) {
                        this.timer = setTimeout(tick, this.intervalMs);
                    }
                });
        };
        tick();
    }

    stop(): void {
        this.started = false;
        if (this.timer) {
            clearTimeout(this.timer);
        }
        this.timer = undefined;
    }

    /** One reconcile pass; concurrent callers share the pass in flight. */
    reconcile(): Promise<void> {
        this.running ??= this.doReconcile().finally(() => (this.running = undefined));
        return this.running;
    }

    private async doReconcile(): Promise<void> {
        const found = listInstances(this.opts.dir);
        const byPid = new Map(found.map((i) => [i.pid, i]));
        let changed = false;
        const forget = (l: Live) => {
            this.drop(l);
            this.live.delete(l.inst.pid);
            changed = true;
        };

        // Gone, or the file now names a different process (port/token changed): forget it.
        for (const l of [...this.live.values()]) {
            const inst = byPid.get(l.inst.pid);
            if (!inst || inst.port !== l.inst.port || inst.token !== l.inst.token) {
                forget(l);
            }
        }

        // Fetch /commands concurrently for new instances and for those due a refresh.
        const now = Date.now();
        const due = found.filter((inst) => {
            const l = this.live.get(inst.pid);
            return !l || l.inst.mtimeMs !== inst.mtimeMs || now - l.fetchedAt >= this.refreshMs;
        });
        const results = await Promise.allSettled(due.map((inst) => this.fetchCommands(inst)));

        // Apply in pid order so alias allocation is deterministic.
        due.forEach((inst, i) => {
            const r = results[i];
            const fetched = r.status === "fulfilled" ? r.value : { kind: "failed" as const };
            const l = this.live.get(inst.pid);
            if (!l) {
                if (fetched.kind !== "ok") {
                    return; // not serving yet (or not ours); retry next pass
                }
                const nl: Live = {
                    inst,
                    alias: this.allocAlias(inst.name),
                    commands: fetched.commands,
                    fetchedAt: now,
                    failures: 0,
                    tools: [],
                };
                this.live.set(inst.pid, nl);
                this.register(nl);
                changed = true;
                return;
            }
            l.fetchedAt = now;
            l.inst = inst;
            if (fetched.kind === "unauthorized") {
                return forget(l); // token mismatch: a different process
            }
            if (fetched.kind === "failed") {
                if (++l.failures >= this.maxFailures) {
                    forget(l); // e.g. pid reused after a crash
                }
                return;
            }
            l.failures = 0;
            if (JSON.stringify(fetched.commands) !== JSON.stringify(l.commands)) {
                this.drop(l);
                l.commands = fetched.commands;
                this.register(l);
                changed = true;
            }
        });
        if (changed && this.server.transport) {
            // The resources are the reading commands: both lists change together.
            for (const sent of [this.server.sendToolListChanged(), this.server.sendResourceListChanged()]) {
                sent.catch((e: unknown) => {
                    console.error(`fwdev-mcp: list_changed failed: ${(e as Error).message}`);
                });
            }
        }
    }

    private instances(): Record<string, unknown>[] {
        return [...this.live.values()].map((l) => ({
            name: l.alias,
            role: l.inst.role,
            pid: l.inst.pid,
            port: l.inst.port,
            startedAt: l.inst.startedAt,
            commandCount: l.commands.length,
        }));
    }

    /** Every reading command of every live instance, with what describes it as a resource. An instance whose name no URI can be written for has none: it keeps its tools. */
    private reading(): { l: Live; c: Command; about: { name: string; description: string; mimeType: string } }[] {
        return [...this.live.values()].filter((l) => encodable(l.alias)).flatMap((l) => l.commands.filter((c) => c.effect === "reads").map((c) => ({ l, c, about: { name: `${l.alias}.${c.name}`, description: c.description, mimeType: JSON_MIME } })));
    }

    /** A reading command that can be called without a parameter is a resource. */
    private resources(): Resource[] {
        const commands = this.reading().filter(({ c }) => !hasRequired(c.paramsSchema));
        return [{ uri: INSTANCES_URI, name: "fwdev.instances", description: INSTANCES_DESCRIPTION, mimeType: JSON_MIME }, ...commands.map(({ l, c, about }) => ({ uri: resourceUri(l.alias, c.name), ...about }))];
    }

    /** A reading command with parameters is a template that lists them; one with only optional parameters is a resource too. */
    private resourceTemplates(): ResourceTemplate[] {
        return this.reading().flatMap(({ l, c, about }) => {
            const names = parameterNames(c.paramsSchema);
            return names.length > 0 ? [{ uriTemplate: resourceTemplate(l.alias, c.name, names), ...about }] : [];
        });
    }

    /** The JSON text a reading command answers. A refusal or the command's own error is an MCP error the request can be blamed for (InvalidParams); a process that does not answer is an InternalError. */
    private async read(uri: string): Promise<string> {
        if (uri === INSTANCES_URI) {
            return JSON.stringify(this.instances());
        }
        const parsed = parseUri(uri);
        if (!parsed) {
            throw refused(`fwdev: ${uri} is not a fwdev resource`);
        }
        const l = [...this.live.values()].find((x) => x.alias === parsed.alias);
        if (!l) {
            throw refused(`fwdev: no live instance named ${parsed.alias}`);
        }
        const c = l.commands.find((x) => x.name === parsed.command);
        if (!c) {
            throw refused(`fwdev: ${l.alias} has no command ${parsed.command}`);
        }
        if (c.effect !== "reads") {
            throw refused(`fwdev: ${l.alias}.${c.name} is not a reading command: call the tool`);
        }
        let params: Record<string, unknown>;
        try {
            params = typedParams(c.paramsSchema, parsed.query);
        } catch (e) {
            throw refused(`fwdev: ${l.alias}.${c.name}: ${(e as Error).message}`);
        }
        const outcome = await this.invoke(l.inst.pid, c.name, params);
        if (outcome.kind === "unreachable") {
            throw new McpError(ErrorCode.InternalError, outcome.message);
        }
        if (outcome.kind === "error") {
            throw refused(outcome.message);
        }
        return JSON.stringify(outcome.result ?? null);
    }

    /** First instance named X keeps "X"; later live ones get "X-2", "X-3"... (stable per pid). */
    private allocAlias(name: string): string {
        const taken = new Set([...this.live.values()].map((l) => l.alias));
        if (!taken.has(name)) {
            return name;
        }
        for (let n = 2; ; n++) {
            if (!taken.has(`${name}-${n}`)) {
                return `${name}-${n}`;
            }
        }
    }

    private drop(l: Live): void {
        for (const name of l.tools) {
            this.tools.delete(name);
        }
        l.tools = [];
    }

    private register(l: Live): void {
        const pid = l.inst.pid;
        for (const c of l.commands) {
            const name = `${l.alias}.${c.name}`;
            if (this.tools.has(name)) {
                // e.g. name collision with fwdev.instances; skip this one tool, keep the rest.
                console.error(`fwdev-mcp: cannot register ${name}: tool already exists`);
                continue;
            }
            this.tools.set(name, {
                def: { name, description: c.description, inputSchema: inputSchema(c.paramsSchema), annotations: { readOnlyHint: c.effect === "reads" } },
                run: (args) => this.call(pid, c.name, args),
            });
            l.tools.push(name);
        }
    }

    private async http(inst: Instance, path: string, body: unknown, timeoutMs: number): Promise<{ status: number; json: unknown }> {
        const res = await fetch(`http://127.0.0.1:${inst.port}${path}`, {
            method: body === undefined ? "GET" : "POST",
            headers: { "X-Fw-Token": inst.token, ...(body === undefined ? {} : { "content-type": "application/json" }) },
            body: body === undefined ? undefined : JSON.stringify(body),
            signal: AbortSignal.timeout(timeoutMs),
        });
        const raw = await res.text();
        let json: unknown;
        try {
            json = JSON.parse(raw);
        } catch {
            json = raw;
        }
        return { status: res.status, json };
    }

    private async fetchCommands(inst: Instance): Promise<FetchResult> {
        try {
            const { status, json } = await this.http(inst, "/commands", undefined, this.commandsTimeoutMs);
            if (status === 401) {
                return { kind: "unauthorized" };
            }
            if (status !== 200 || !Array.isArray(json)) {
                return { kind: "failed" };
            }
            return { kind: "ok", commands: (json as Command[]).filter((c) => c && typeof c.name === "string") };
        } catch {
            return { kind: "failed" };
        }
    }

    /** A tool call: every failure is a result with `isError`, which the model reads. */
    private async call(pid: number, name: string, params: unknown): Promise<CallToolResult> {
        const outcome = await this.invoke(pid, name, params);
        if (outcome.kind !== "ok") {
            return text(outcome.message, true);
        }
        const result = outcome.result;
        const structured = result !== null && typeof result === "object" && !Array.isArray(result) ? (result as Record<string, unknown>) : { value: result };
        return { content: [{ type: "text", text: JSON.stringify(result) }], structuredContent: structured };
    }

    private async invoke(pid: number, name: string, params: unknown): Promise<Outcome> {
        const l = this.live.get(pid);
        if (!l) {
            return { kind: "unreachable", message: `fwdev: instance ${pid} is no longer running` };
        }
        const label = `${l.alias} (pid ${pid}, port ${l.inst.port})`;
        let status: number;
        let json: unknown;
        try {
            ({ status, json } = await this.http(l.inst, "/call", { name, params }, this.timeoutMs));
        } catch (e) {
            return { kind: "unreachable", message: `fwdev: request to ${label} failed: ${(e as Error).message}` };
        }
        const body = json as { ok?: boolean; result?: unknown; error?: unknown };
        if (body && typeof body === "object" && body.ok === true) {
            return { kind: "ok", result: body.result };
        }
        if (body && typeof body === "object" && body.ok === false) {
            return { kind: "error", message: typeof body.error === "string" ? body.error : JSON.stringify(body.error) };
        }
        return { kind: "unreachable", message: `fwdev: ${label} returned HTTP ${status}: ${typeof json === "string" ? json : JSON.stringify(json)}` };
    }
}
