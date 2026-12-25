/** What the gateway tells a client at initialization: how to find and use the tools of the live dev processes. */
export const INSTRUCTIONS: string = [
    "fwdev exposes the commands of the MafiaHub dev processes running on this machine (servers started with --devtools, clients with InstanceOptions::devtools, in builds that set InstanceOptions::devtoolsFactory).",
    "Call `fwdev.instances` first: it lists the live processes.",
    "Tools are named `<instance>.<command>` (`server.ecs.query`); they appear within about a second as processes start and go away when they exit.",
    "Commands marked read-only change nothing; each is also a resource at `fwdev://<instance>/<command>`.",
    "Call `tick.pause` before `tick.step`: stepping fails unless the server is paused. Call `tick.resume` when done: players receive nothing meanwhile.",
    "Use `events.query` and `logs.query` for what happened, and `timing.systems` for what is slow.",
    "The command table is in `docs/devtools.md`.",
].join("\n");
