#!/usr/bin/env node
import { Server } from "@modelcontextprotocol/sdk/server/index.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { instancesDir } from "./discovery.ts";
import { Gateway } from "./gateway.ts";
import { INSTRUCTIONS } from "./instructions.ts";

const server = new Server({ name: "fwdev", version: "0.1.0" }, { capabilities: { tools: { listChanged: true } }, instructions: INSTRUCTIONS });
const gateway = new Gateway(server, { dir: instancesDir() });
await server.connect(new StdioServerTransport());
gateway.start();

const shutdown = () => {
    gateway.stop();
    void server.close().finally(() => process.exit(0));
};
process.on("SIGINT", shutdown);
process.on("SIGTERM", shutdown);
process.stdin.on("close", shutdown);
