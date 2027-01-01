# Devtools

A running server or client can let an agent (Claude Code, OpenCode, anything
that speaks MCP) inspect and change it: query the ECS, read and write
components, run code in a resource, follow events and logs, see where the tick
goes, pause and step it.

```
agent --stdio/MCP--> tools/fwdev-mcp --HTTP 127.0.0.1 + token--> server / client
```

The process holds a table of **commands**. The gateway finds the processes that
run on this machine and turns each of their commands into an MCP tool named
`<process>.<command>`, such as `server.ecs.query`.

## Turning them on

They are off by default, and a build has them only if the mod puts them in it:

```cpp
#ifdef MY_MOD_DEVELOPMENT
#include <integrations/server/devtools/server_commands.h>
options.devtoolsFactory = Framework::Integrations::Server::CreateDevtools;
#endif
```

A client's is `Framework::Integrations::Client::CreateDevtools`
(`integrations/client/devtools/client_commands.h`). Nothing else in the
Framework names them, so the linker leaves the endpoint, the commands and
`script.eval` out of a program that does not. **Do not set the factory in what
you ship.** Asked for in a build without them, they log an error and stay off.

In a build that has them:

- **Server**: start it with `--devtools`, or set `InstanceOptions::devtools`.
  `server.json` cannot turn them on.
- **Client**: set `InstanceOptions::devtools` in the mod's own code. Do not wire
  it to a setting a player or a server controls.

`--devtools-name` (`InstanceOptions::devtoolsName`) names the process for the
agent; the default is `server` or `client`. The gateway numbers processes of one
name (`client`, `client-2`). A process that restarts gets its name back, so a
name says which one is meant now, not which it was before: `fwdev.instances` has
the pids.

Then, once per checkout:

```bash
cd tools/fwdev-mcp && npm ci
```

`.mcp.json` (Claude Code) and `opencode.json` (OpenCode) at the repository root
start the gateway. Tools appear within about a second of a process starting, and
go when it exits. In a mod's own repository, point the agent's configuration at
this directory.

### What it exposes

**Whoever reaches a process's devtools runs code in it**: `script.eval` does so
outright. That is why they are off, and why a process with them on logs a
warning. Never turn them on where players connect.

- The endpoint listens on 127.0.0.1, on a port the system picks.
- Every request needs a random token, new for each run. It is in
  `$FW_DEV_DIR/fwdev/instances/<pid>.json`, or under the temporary directory
  when `FW_DEV_DIR` is not set. The file and its directories are closed to other
  users, and nothing is written into a directory that cannot be.
  On Windows, set `FW_DEV_DIR` only to a directory of your own: the server
  refuses one of another account, but the gateway cannot tell, and would offer
  your agent whatever process that account announces there.
- Any process of the same user can read that file.
- A client with its devtools on also has Chromium answer its own DevTools
  protocol, on a free port of 127.0.0.1 and **with no token**: any program on
  the machine that finds the port controls the web views' pages.

## Commands

Each tool's description and schema say the rest. **R**: only reads.

| Command | | What it does |
| --- | --- | --- |
| `process.info` | R | pid, role, version, uptime |
| `logs.query` | R | the log by level, logger, text or sequence |
| `events.query` | R | what happened, in order |
| `ecs.query` | R | entities matching a flecs query, paged; `near` sorts by distance |
| `ecs.entity`, `ecs.get` | R | one entity, one component |
| `ecs.set` | | change a component; named members only |
| `ecs.components`, `ecs.types` | R | the components, and the registered entity types |
| `ecs.state` | R | an entity's state bag |
| `timing.systems` | R | the slowest flecs systems |
| `net.replication.stats` | R | what replication sent, received, deferred and refused |
| `net.replication.entity` | R | an entity's owner, and who has it now |
| `script.resources`, `script.errors` | R | resources and their state, their last errors |
| `script.start`, `script.stop`, `script.restart` | | a resource's life |
| `script.emit` | | raise an event in every resource |
| `script.eval` | | run JavaScript in a resource |
| `host.info` | R | the mod, the game, their versions; the port and tick rate, or the server a client is on |
| `net.status`, `voice.status` | R | on a server, the session and the relay; on a client, its own |

Servers also have:

| Command | | What it does |
| --- | --- | --- |
| `tick.stats` | R | the tick's phases, with percentiles; overruns |
| `tick.pause`, `tick.resume`, `tick.step` | | hold the tick, and run it a few at a time |
| `tick.setRate` | | change the tick rate until the server stops; connected clients are not told |
| `script.resmon` | R | what each resource costs, and the limits it is held to |
| `net.clients` | R | connections: ping, traffic, loss, avatar |
| `net.kick` | | disconnect a player |
| `net.interest.player`, `net.interest.grid` | R | what a player is sent; how the grid is filled |
| `admission.list`, `admission.stats` | R | who `playerConnecting` handlers still decide on; how requests ended |
| `admission.refuse` | | refuse one that waits |
| `delivery.offer`, `delivery.peers` | R | what clients are told to download; how each one's download goes |
| `delivery.refresh` | | package the resources again, and have clients reload what changed; says what failed, which is offered as it was |
| `chat.status` | R | lines and commands received |
| `chat.broadcast` | | show everyone a line |
| `voice.players` | R | who is heard by whom |
| `voice.crowds` | R | the groups of a crowd mixed into one voice each, who talks in them, and for how many |
| `voice.set` | | a player's tier, range, muted, deaf |

Clients also have:

| Command | | What it does |
| --- | --- | --- |
| `net.replication.entities` | R | the entities this client was sent |
| `delivery.status` | R | the download of the server's resources |
| `chat.say` | | say one as this player |
| `voice.audio.inputs` | R | the microphones there are |
| `voice.audio.set` | | transmit mode, microphone, volume, tier |
| `voice.audio.speak` | | talk for some seconds with no microphone |
| `overlay.state` | R | who has the input, what covers the game |
| `overlay.set` | | show the chat box, type in it |
| `overlay.cef.views` | R | the web views |
| `overlay.cef.media` | R | which pages ask for, use or may use the microphone and camera |
| `overlay.cef.view.set` | | show or focus one |
| `overlay.cef.devtools` | R | the address of Chromium's DevTools: a page's DOM, console, network |
| `nametag.state` | R | what this player sees of name tags |
| `nametag.set` | | change it |

Two ids are easy to mix up:

- An entity is named by its `networkId`, the id scripts use, or by its flecs id
  (`entity`).
- A connection's guid is a **string** of digits everywhere: it does not fit a
  JavaScript number.

A paused server keeps its connections, handles packets and runs scripts, but
sends players nothing. Resume it.

### Events

Both: `entity.spawn`, `entity.despawn`, `entity.owner`, `script.state`,
`script.error`, `voice.talking`. Servers: `player.join`, `player.ready`,
`player.leave`, `admission.request`, `admission.decision`, `chat.said`,
`voice.tier`. Clients: `net.connection` (each phase of joining),
`delivery.finished`, `chat.received`. The log keeps the last 10000
events, and 256 bytes of a chat line. A resource that fails in a loop records at
most 32 `script.error` per second.

## Adding to them

A mod adds its own in `PostInit` or `PostScriptInit`, where `GetDevtools()` is
null unless they are on:

```cpp
void MyServer::PostInit() {
    if (auto *devtools = GetDevtools()) {
        devtools->Commands().Add({"match.status", "The match: its phase and score.", Framework::Devtools::ObjectSchema(),
            Framework::Devtools::Affinity::Tick, Framework::Devtools::Effect::Reads, [this](const nlohmann::json &) -> nlohmann::json {
                return {{"phase", _match.PhaseName()}, {"score", _match.Score()}};
            }});
    }
}
```

- **Affinity** is the thread the handler runs on. `Tick`: between two ticks.
  `Script`: in the script thread's round. `Any`: at once on the devtools' own
  thread, so only for what guards itself. Entities are reached through
  `Replication::World` handles, as everywhere
  ([server threading](server_threading.md)).
- **Effect**: `Reads` lets an agent's client run it without asking its user.
  When in doubt, `Changes`.
- Throw `Framework::Devtools::CommandError` for an error the agent can act on.
- `devtools->Events().Record({.kind = "match.goal", .data = {...}})` adds an
  event, from any thread.

A component shows its values once its members are registered with flecs:

```cpp
world.component<Health>().member(&Health::current, "current").member(&Health::maximum, "maximum");
```

One without them is still listed, under `withoutReflection`. The Framework's own
are described when the devtools attach, and describing a component does not
change the protocol hash.

## Where things are

| | |
| --- | --- |
| `code/framework/src/devtools/` | the registry, the HTTP server, and the commands servers and clients share |
| `code/framework/src/integrations/server/devtools/` | the server's own commands, and `TickControl` |
| `code/framework/src/integrations/client/devtools/` | the client's own commands |
| `tools/fwdev-mcp/` | the gateway (TypeScript) |
| `code/tests/modules/devtools_ut.h`, `server_inspection_ut.h`, `client_inspection_ut.h` | tests: the parts, a whole server, a client without its game |
| `code/tests/devtools_host.cpp` | `FrameworkDevtoolsHost`, a server without a game |

To try them, or to run the gateway's end-to-end test:

```bash
cmake --build build --target FrameworkDevtoolsHost
cd tools/fwdev-mcp && FW_DEVTOOLS_HOST=$PWD/../../build/bin/FrameworkDevtoolsHost npm test
```
