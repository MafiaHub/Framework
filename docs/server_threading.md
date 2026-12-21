# Server threading

How a server uses the host's cores, and how game code takes part.

## The rule

There are two rules, one for entities and one for everything else.

**Entities are reached through handles.** Replicated entities are flecs
entities in one flecs world. A replicated entity, and mod state registered
beside the entities, is asked of `Replication::World`, which answers with a
handle that holds the world's lock for as long as the handle lives. This is
the only way to an entity on a server, on every thread: the tick, a script
binding, a packet handler. What is kept across calls is the entity's id
(`EntityId`, its network id), never a `flecs::entity`.

**Everything else belongs to one thread at a time.** What a mod's `Instance`
holds and has not registered is the tick thread's for the length of a tick
and the script thread's whenever it runs anything; the two hand it to each
other (`Utils::WorldLock`). The **packet thread** takes no part in that
handoff. Code that runs there touches entities and registered state by
handle, and anything else only if it guards it itself.

Every other thread either works on data it was handed, or runs while the
tick thread waits for it.

## The threads

| Thread | What it does | Sized by |
| --- | --- | --- |
| Tick | The replication pass (receive, interest, delegation, send), `PostUpdate`, completions | one |
| Packet | Everything that arrives: RPC handlers, inbound entity state, connections opening and closing | one |
| Script | Every resource's runtime, and what the other threads post to scripts | one |
| Network (MafiaNet) | Sockets, reliability, the voice relay | one |
| Replication workers | MafiaNet's interest rebuild in the pass, and a game's own per-tick loops (`ForkJoinPool`) | `replication-threads` |
| Background workers | Blocking work handed off the tick | `background-threads` |
| Script platform | V8 collection and compilation for every resource's isolate | cores |
| Web workers | Downloads, the info endpoint, mod routes | connection slots |

`Utils::ThreadBudget` shares the cores out. Left alone it gives replication
every core but three (tick, network and packet), up to 12, where the pass
stops being bound by its workers; one background worker per four cores, between 1 and 4;
and half the cores to the script platform, between 4 and 8.

`server.json` (or the flags of the same names) pins them:

```json
{
    "replication-threads": -1,
    "background-threads": -1
}
```

`-1` leaves the count to the machine. `0` keeps that work on the tick thread,
which is the setting for a one- or two-core host and for bisecting a problem.
The server logs the layout it chose at start.

## Loops inside a tick: `ForkJoinPool`

For work that has to be finished before the tick moves on and splits into
independent iterations:

```cpp
void MyServer::PostUpdate() {
    auto &npcs = _npcs;
    GetTickWorkers()->Run(static_cast<uint32_t>(npcs.size()), [&](uint32_t i, uint32_t lane) {
        npcs[i].path = FindPath(npcs[i], _scratch[lane]);
    });
}
```

`Run` returns when every iteration has run; the tick thread is one of the
lanes. Nothing else of the tick runs meanwhile, so iterations may read what
only the tick thread and the scripts touch, and write only their own result.
The packet thread does run meanwhile: an iteration that reads an entity
takes a handle on it, like any other code. `lane` is below `Lanes()` and
indexes per-thread scratch without a lock. A loop started from inside an
iteration runs on the thread that started it, under the same lane.

Replication uses these same workers, at a different point of the tick: the
pool is MafiaNet's `ParallelExecutor` (`ecs::ServerConfig::executor`, set by
the server `Instance` before replication starts), and the pass rebuilds its
observers' interest on it. The threads are MafiaNet's `ThreadPoolExecutor`'s;
the pool adds the lanes and `Run`. A second caller of `Run` waits for the
first; a parallel loop of MafiaNet's that finds the pool busy runs on its own
thread instead of waiting. An iteration that throws does not stop the others:
the first exception is rethrown once every iteration has returned.

## Work that blocks: `TaskScheduler`

For work that may take longer than a tick (disk, a database, an HTTP call):

```cpp
Framework::CoreModules::GetTaskScheduler()->Compute(
    [path] {
        return LoadAccount(path); // a background worker: touch nothing the tick thread owns
    },
    [this, guid](Account account) {
        ApplyAccount(guid, std::move(account)); // the tick thread, at the top of a later tick
    });
```

- `RunInBackground(work)` and `RunInBackground(work, done)` run `work` on a
  background worker; `done` runs on the tick thread. Copy what `work` needs
  into it: the objects it was copied from may change or go before it runs.
- `PostToOwner(task)` runs `task` on the tick thread, from any thread.
- The tick drains completions once, before the replication pass. A task
  posted while it drains waits for the next tick.
- A task that throws is logged and dropped, and its completion is skipped.
- At shutdown, queued background work is finished; completions that no tick
  is left to run are dropped. A completion must not be the only place a
  resource is released.

The scheduler is Asio underneath: an `asio::thread_pool` for the workers and
an `asio::io_context` the tick thread polls. Asio stays out of the headers a
project includes.

The FTL job system (`jobs/`) is a different tool and is not used here. Its
tasks run on 512 KB fiber stacks, it drops queued tasks when it is destroyed,
and it switches the thread that owns it onto a fiber, which on a server is
the thread running V8.

## HTTP routes that read the world

A route registered with `RegisterRequest` runs on a web worker, several at
once. It may read only what it guards itself.

A route that reads or changes what the tick thread owns is registered with
`RegisterTickThreadRequest`. The web worker waits while the tick thread runs
the handler:

```cpp
GetWebserver()->RegisterTickThreadRequest("/players", [](const httplib::Request &, httplib::Response &res) {
    res.set_content(std::to_string(Framework::CoreModules::GetReplication()->GetConnectionCount()), "text/plain");
});
```

It answers 503 when the tick thread has not run it within five seconds, and
a handler given up on is never run afterwards; 500 when the handler throws.

## What the framework itself moved

- **Replication.** One pass of the flecs world (`ReplicationManager::Update`)
  runs on the tick thread with the world held for writing: MafiaNet's
  receive phase, the game's systems, the send phase. Change detection,
  interest and delegation are MafiaNet's, inside that pass.
- **Publishing client files.** Packaging a resource, building its asset paks
  and hashing their chunk lists happen on a background worker when a
  resource is hot-reloaded, and on all replication workers at once at boot.
  New files are written beside the ones being served and take their place in
  a tick, so what the server has announced is always what it serves.
- **Script platform.** Node's platform pool is shared by every resource's
  isolate; it now grows with the machine instead of staying at four.

## Scripts on their own thread

Every runtime is created, run and freed on the script thread. This is how
the server works; there is no setting to turn it off. A script that computes for 300 ms holds up the
other scripts and nothing else: the tick asks for the world and takes it at
the script's next **safe point**, replicates, and gives it back.

A safe point is between two tasks of the script thread, or between two
instructions of a running script (V8 interrupts it at a loop edge or a
function call; the script keeps its place and carries on afterwards). So:

- A script's native call is never interrupted. It runs with the world from
  start to end, exactly as it did inside the tick.
- Between two statements of a script, a tick may have run. An entity looked
  up on one line may be gone on the next, as it always could be after an
  `await`. Bindings look entities up by id on every call, so this is a
  stale answer, never a dangling one.
- No safe point is taken while native code that the script called is on the
  stack and has called back into script (an event handler run from
  `Events.emit`, a state-bag listener, an export of another resource, a
  wrapped object's constructor): that native code is in the middle of its
  work. The tick waits for that call to return and keeps asking meanwhile.
  V8 does not report the return, so each such call is remembered by where
  it was made from (how deep the stack was, and which call in which script
  was at the top of it): it is over once the stack is no deeper than that,
  or that place on the stack holds something else. Up to eight are
  remembered at once; past that, or made from deeper than 48 frames, no
  safe point is taken until the outermost call into the isolate returns.
- A script blocked inside a native call that takes long on its own
  (`fs.readFileSync` of a large file, `execSync`) cannot be interrupted
  either. Use the asynchronous forms.

### When ticks leave no time between them

The tick goes first, but not twice in a row past scripts that waited. A
tick-side thread that lets the world go while the script thread is blocked
waiting for it owes the scripts a **turn**: no tick-side thread takes the
world again before the script thread has had it, however soon it asks. A
tick that overran its interval asks at once.

The turn lasts up to 2 ms, the one length that was measured (at 60 Hz; 1 ms
left a queue of events that only grew). Until it is over, the script thread
is not asked for a safe point and does not leave the world at the points
where it otherwise would. It starts with the tasks that queued up during the
tick, then the round, then the runtimes that have work. It ends sooner when
the scripts have nothing left to run. A script that took the world with no
tick around was owed nothing, and still leaves at its first safe point.

What scripts are guaranteed, then, when every tick overruns: one turn of
that length per tick. Timers fire once a tick, an event the tick raised
reaches its handlers after that tick, and `EmitReservedSync` from a packet
handler is answered a tick later. Script time is about turn / (tick + turn)
of the server's: 9% with ticks of 20 ms, 3% with ticks of 60 ms. It never
goes to zero, which it did before on Linux.

What it costs the tick:

- Nothing while ticks keep their interval and come for the world later than
  a turn after they let it go, or while no script is waiting.
- Otherwise the tick waits for what the scripts use of one turn, on top of
  the distance to their next safe point that it always waited: 0.6 to 1.6 ms
  per tick measured with 200 events a second, 2.4 to 2.7 ms with a script
  that never stops computing. One turn at most per time the world is let go:
  only letting it go creates the debt, and the turn pays it. A script inside
  native code that cannot stop holds the tick up exactly as before.
- With scripts that always have work and tick work just under the interval
  (from about 14.6 ms at 60 Hz), the turn pushes the tick past its interval
  and the next one starts at once. The server then settles a little under
  its rate: 57.6 Hz measured with 15 ms of tick work, 54.6 Hz with 16 ms.
  The overrun warning below fires in that state although the tick's own work
  is within budget; `scripts` in its breakdown is the turn.

Every thread on the tick side owes the turn when it lets the world go, a
packet handler entering a resource's runtime included, so two such threads
cannot pass the world between them over the scripts' head. The exception is
`RunOnScriptThread` and `EmitReservedSync` from the tick thread: the world
is let go for that one task in the middle of a tick, and the scripts leave
at their first checkpoint once the tick is back.

### The send at the end of the replication pass

The tick does not keep scripts out for its whole length. The replication
pass ends with MafiaNet's send: visibility, delegation elections, encoding
and the datagrams. For that stretch the tick lends the world to the scripts,
and takes it back (at their next safe point, owing nothing) before the
pass's callbacks, voice and `PostUpdate` run.

What that gives is more script run per tick while the send is long. It does
not shorten the wait of a script call that reaches an entity: the send holds
the replicated world, and the call waits for the send to end. Measured on
macOS with a 10 ms timer, against the same server without the lend, which
leaves the timer one run per tick:

| send in every tick | timer touches no entity | timer reads and writes an entity |
|---|---|---|
| 20 ms | from 52 to 95 runs a second; longest gap from 20 to 19 ms | from 52 to 96 runs a second; longest gap 20 ms, unchanged |
| 30 ms | from 35 to 96 runs a second; longest gap from 30 to 12 ms | from 35 to 68 runs a second; longest gap 30 ms, unchanged |

The second column runs more because one callback starts during the send,
stops at its first entity until the send ends, and finishes then; the gap
between two of its runs is still a whole tick. The tick's period is the
same with and without the lend.

What that rests on, and what a mod has to keep true:

- The send holds the replicated world for writing (`Replication::World`),
  as the whole pass does. A script that reaches an entity during it waits
  for the send to end, like a packet handler does; a script that does not
  (timers, promises, its own data, I/O) runs.
- What the send calls of a mod's is its codecs (`ecs::Codec::write`), which
  with replication workers already ran off the tick thread, and its flecs
  observers and hooks on what the send writes (`NetworkId` set, `OwnedBy`
  added and removed, entities deleted), which packet handlers already set
  off beside scripts. **A codec reads the value it is given and nothing
  else**, and such an observer reaches only the world. One that reads state
  a script writes now races with that script.
- What the pass put off with `World::WhenNoneHeld` (`SetOnEntityDestroyed`,
  `SetOnOwnerChanged`, the disconnect callback) runs after the tick has the
  world back, as before.
- The Framework calls `ecs::Send` itself after the pipeline and disables
  the `SendPhase` phase on a server: a server system of a mod's declared in
  that phase does not run, and the server logs an error that names it when
  replication starts. Use `flecs::OnStore`.

The server says when it is in that state. Ticks that each overran their
interval for a second in a row log, at most every ten seconds:

```
Server ticks have overrun their 16.7 ms budget for 1.0 s (50 in a row), so the server ticks slower than it is set to. The last took 20.1 ms: game 20 ms. Scripts waited up to 20 ms for the world
```

`TickBreakdown::scriptsWaitedMs` (from `GetLastTickBreakdown()`, and the
Tracy plot `server.scriptsWaitedMs`) is the longest stretch the script
thread wanted the world and did not have it since the tick before: waiting
for the tick to let its world go (a wait still going on included, from its
start), or, with the tick's world lent to it, waiting for an entity that the
send or a packet handler held. The warning gives the longest of the ticks
it covers. About one tick is normal: scripts that only compute wait for the
part of the tick before the send, a script that reaches an entity for the
send as well. Many ticks means the scripts are not getting the world. It is
a longest stretch and not a sum, because a sum can never exceed the tick
and so could not show that.

### Raising events off the script thread

Code off the script thread is `PostUpdate` on the tick thread, and RPC
handlers and the `On*` overrides on the packet thread. It raises events the
way it always did:

```cpp
v8::Isolate *isolate = engine->GetIsolate();
v8::Locker locker(isolate);
v8::Isolate::Scope isolateScope(isolate);
v8::HandleScope handleScope(isolate);
v8::Local<v8::Context> context = engine->GetContext();
v8::Context::Scope contextScope(context);
std::vector<v8::Local<v8::Value>> args {ScriptPlayer(isolate, playerId)};
resourceManager->GetEvents().EmitReserved(isolate, context, "playerDied", args);
```

or the same with an `EngineScope`. `Instance::ScriptPlayer` gives the player's
one object in that isolate, the one the Framework's own events carry;
`Builtins::Entity::Wrap<T>` does the same for any handle class. What changed
is underneath:

- Off the script thread, `engine->GetIsolate()` and `GetContext()` name a
  runtime of the calling thread's own (`NodeEngine::CreateOffThreadRuntime`).
  It has the bindings a resource's runtime has, runs no script, and the
  script thread never enters it, so locking it waits for no script. The
  server creates two, `"tick"` and `"packet"`; a thread sees the one it bound
  with `NodeEngine::BindOffThreadRuntime`, and `"tick"` if it bound none, so
  two such threads do not wait for each other's isolate either.
- An emit made there (`EmitReserved`, `EmitReservedTo`, `EmitClient`) copies
  its arguments out of that isolate, the way arguments cross between two
  resources, and posts the dispatch to the script thread. It returns at
  once, with a promise that is already settled: nothing of the handlers
  comes back. An argument that cannot be copied (a promise, a cycle) is
  logged and the event is not raised.
- `EmitReservedSync` runs the dispatch on the script thread and waits for
  the handlers' veto. That waits for whatever script is running there to
  finish its task, so keep it for events whose answer the caller needs. It
  must not be called with a handle held (see "The rules" below). The
  caller lets go of its isolate for the wait, so a handler may call a
  function that was among the arguments. An event that could not be raised
  (an argument that cannot be copied) answers `false`: nothing that might
  have refused it saw it.

For anything else that ends in script, hand it over:

```cpp
PostToScripts([this, guid = data.guid] {
    // The script thread: an EngineScope, a resource's function, anything tick code may do.
    CallResourceHook(guid);
});
```

- `PostToScripts(task)` queues `task` for the script thread and wakes it:
  a script thread that is waiting for its runtimes to have work starts the
  task at once (0.05 ms measured on macOS, on a server with nothing else to
  do). One that is running scripts looks at its
  queue every 2 ms between them. Neither is a deadline: a task waits behind
  the tasks queued before it, behind a script that is in the middle of a
  long callback, and behind a tick that has the world.
- `RunOnScriptThread(task)` waits for it. From the tick thread the world may
  have changed when it returns. Like any wait for scripts, not with a handle
  held.

The framework's own events go the same way: client events
(`Events.onClient`), `playerConnecting` and the admission that follows,
voice events, console commands and resource hot reload.

Starting, stopping or restarting a resource from the tick thread, and
calling a resource's function directly, go into the script side's runtimes.
That first puts the script thread out of whatever it is running
(`Scripting::RuntimeEntry`), which waits for the running script's task.

Two things are not supported:

- Entering a *resource's* isolate from the tick thread with V8's own scopes
  (a `v8::Locker` on an isolate taken from a handler or a stored function
  rather than from `engine->GetIsolate()`). The script thread may be stopped
  in the middle of that runtime.
- Calling into script from a binding that holds a handle. The script it
  calls asks the world for entities on the same thread, which is a nested
  acquire. A binding takes its handle, uses the entity, and lets go before
  it calls a JS function.
- Calling into script from native code while holding a pointer to something
  of the mod's own that the tick may free, without `Scripting::NoSafePoint`
  around the call. The framework's entries (`EngineScope`, calls between
  runtimes) hold safe points off by themselves.

### What it costs

- An event raised by the tick or by a packet handler reaches its handlers
  when the script thread next has the world: at once when it is idle and no
  tick is running, within 2 ms behind other scripts, and later than that
  behind a long callback. Its arguments are copied once more on the way.
- A handler's answer to an asynchronous emit can no longer be read where it
  was raised; a synchronous emit waits for the script thread.
- Two more runtimes (`"tick"` and `"packet"`) are kept for the life of the
  server.
- The resource monitor charges a script for the time it stood at a safe
  point, so a script that was interrupted reads slower than it ran.
- `tick.scriptsMs` in the slow-tick warning is now the time the tick waited
  for scripts to reach a safe point, or to use the turn they were owed.

## Packets on their own thread

The tick thread handles no packet. The packet thread
(`Networking::PacketThread`, owned by the server `Instance`) sleeps until
MafiaNet has something, then receives until nothing waits and handles each
packet as it comes. This is how the server works; there is no setting to
turn it off and no handler chooses its thread.

### What runs where

| Arrives | Runs on | Notes |
| --- | --- | --- |
| RPC, typed and raw | Packet | The handler is given the `Framework::Networking::Sender` and the `Framework::Networking::Replication::World` |
| Inbound entity state (owner-written components) | Tick | Applied by MafiaNet's receive phase in the replication pass; flecs observers on those components run there |
| Connect, join, ready, disconnect | Packet | `OnPlayerConnect`, `OnPlayerReady`, `OnPlayerDisconnect` are called there with the `Framework::Networking::Replication::World` |
| Chat | Packet | `OnChatMessage`, `OnChatCommand`, with the `Framework::Networking::Replication::World` |
| Client script event (`Events.emitServer`) | Packet, then script | Decoded on the packet thread; `OnClientEvent` and the handlers run on the script thread |
| Connection request | Packet, then script | `playerConnecting` handlers run on the script thread |
| Voice frames | MafiaNet's thread | As before; `VoiceServer`'s public functions are safe from any thread |

There is one packet thread, so handlers run one at a time, in the order
their packets arrived. A slow handler delays the packets behind it and
nothing else: the tick keeps its rate and scripts keep running. A handler
that takes at least `slow-packet-handler-ms` (`server.json`, default 10, 0
turns it off) is logged, at most once a second, with the digest of its RPC
identifier; the name is not in the binary.

A typed handler is not called for a payload that was cut short: one whose
`T::Serialize` read past the end of what the client sent. The packet is
dropped, counted (`NetworkServer::ShortPayloadsDropped()`) and logged, at
most once a second. Only the read decides: `Serialize` runs once, reading;
quantized fields and bits left unread after the payload are fine. A
`Serialize` that reads optional fields "if there are any left" is cut short
by this rule when they are absent; send them always, or use a raw handler. A
raw handler (`RegisterRawRPC`) decodes the stream itself and answers for
what a short one decodes to. One limit: a single read of a megabyte or more
past the end (a length taken off the wire and believed) is not noticed, so a
payload that reads such a length checks it itself.

Handlers are registered before the packet thread starts, in `PostInit` or
`PostScriptInit`, on the `NetworkServer`
(`GetNetworkingEngine()->GetNetworkServer()`). The table they go in is read
on the packet thread without a lock, so registering later logs a critical
line and aborts. The client's handler form, which is given the packet, does
not exist on a server: it is `NetworkClient`'s.

Sends (`SendRPC`, `BroadcastRPC`, `Framework::Networking::Sender::Reply`) are
callable from any thread, with or without a handle held.

At shutdown the packet thread is stopped first. The handler in progress
finishes; RPCs still queued behind it are dropped unhandled.

### Entity handles

`ReplicationManager::GetWorld()` gives the `Replication::World`
(`networking/replication/world.h`). An RPC handler and the packet-thread
`On*` overrides are passed it.

```cpp

net->RegisterRPC<VehicleHorn>([](const VehicleHorn &msg, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
    auto [player, vehicle] = world.Write<Human, Vehicle>(sender.Avatar(), msg.vehicleId);
    if (!player || !vehicle) {
        return;
    }
    vehicle.Modify<VehicleState>([&](VehicleState &state) {
        state.horn = msg.on;
    });
});
```

- `world.Read<T>(id)` returns a `ConstRef<T>`, `world.Write<T>(id)` a
  `Ref<T>`. `T` is an entity type registered with `EntityRegistry`. A
  handle is empty (`false`) when the id does not resolve or the entity is
  not a `T`; the match is on the entity's `EntityType`.
  `Read<AnyEntity>(id)` (or `Read(id)`) gives the entity whatever its type.
- A handle is the flecs entity with the world's lock held. `Get<C>()` and
  `Has<C>()` read a component; on a `Ref`, `Set(value)`, `Modify<C>(fn)`,
  `Add<C>()` and `Remove<C>()` change it. `Entity()` gives the
  `flecs::entity` for anything else, for as long as the handle lives.
- A write replicates only if flecs sees it: `Set`, `Modify`, or `ensure()`
  followed by `modified()`. Changing a component through a pointer without
  `modified()` changes the server and nothing else.
- A handle holds the world until it goes out of scope, or until `Reset()`
  lets go of it early. Readers share the world; a writer has it alone.
  Handles move and do not copy. Keep one in the scope that took it; what is
  kept across calls is the id.
- `handle.Id()` is the entity's id (its network id), on a `Ref` and a `ConstRef`
  alike, and 0 for an empty handle. `handle.TypeId()` is its registered type.
- `world.Write<A, B>(a, b)` and `world.Read<A, B>(a, b)` take several at
  once and return a tuple of handles. Each is empty or not on its own.
- `world.ForEach<T>(fn)` visits every `T` by ascending id with the world
  held for writing. `fn` is given a `Ref<T> &`.
  `world.ForEachRead<T>(fn)` is the same walk with a `ConstRef<T> &`, with
  the world held for reading. In both, `fn` returns nothing, or a
  `Replication::Walk`: `Walk::Stop` ends the walk there.
- `world.Exists(id)`, `world.Is<T>(id)`, `world.TypeIdOf(id)`,
  `world.IdsOf<T>()` and `world.Count<T>()` answer about ids. Each entity
  carries the local pair `(OfType, type)`, so these, the walks and
  `ClientEntities::ForEach<T>` are cached flecs queries on the type. The answer may be old by the time it
  is read once the thread has let go of the world.
- `world.Create<T>()` creates an entity, runs its type's `Init`, and returns
  it held: no other thread reaches it, and the pass does not send it, before
  the creator lets go. Set it up inside that scope. `world.Create(typeId)`
  does the same for a type known only at run time. Both are empty for a type
  that is not registered.
- `world.Destroy(id)` returns `false` if the id did not resolve. When it
  returns `true` the flecs entity is gone and its despawn is sent with the
  next pass. A handle on it taken before the call is left pointing at a dead
  entity: let go of it.
- `world.WithFlecs(fn)` runs `fn` with the world held for writing and hands
  it the `flecs::world`, for queries, observers and singletons the handles
  do not cover.

An entity made on the packet thread belongs to no resource, so no resource
stop destroys it. One made by a script belongs to the resource whose script
made it, as before.

The `ReplicationManager` functions that take an id (`SetOwner`,
`ForceState`, `SetVirtualWorld`, `SetVisibleTo`, `SetViewerFilter`,
`SetDelegation`) take the world themselves, and may be
called with a handle held as long as it is a write handle. `SetOwner` and
`ForceState` also take a `flecs::entity`, for code that already holds one.
`GetViewerId(guid)` and `GetViewerIds()` answer from a map of their own and
are safe from any thread, inside a handle's scope or not.

### Registered state

Mod state that is not an entity and that a packet handler touches (a
destruction registry, a seat table) is registered with the world, one object
per type, before the server handles packets (`PostInit` or `PostScriptInit`):

```cpp
void MyServer::PostInit() {
    auto &world = Framework::CoreModules::GetReplication()->GetWorld();
    world.RegisterState(std::make_unique<DestructionRegistry>());
}
```

`world.EmplaceState<DestructionRegistry>(args...)` does the same and builds
the state in place.

It is then reached like an entity, without an id, alone or in the same call
as entities:

```cpp
if (auto registry = world.Write<DestructionRegistry>()) {
    registry->Forget(msg.propId);
}

auto [player, registry] = world.Write<Human, DestructionRegistry>(sender.Avatar());
```

The world owns the object and keeps it for its own life. A type that was
not registered gives an empty handle. State that only the tick thread and
the scripts touch does not have to be registered: the handoff between those
two still protects it, everywhere but in a codec (scripts run during the
pass's send, see "The send at the end of the replication pass"). State that lives naturally on the world, rather than
beside it, can also be a flecs singleton reached through `WithFlecs`.

### `Framework::Networking::Sender`

An RPC handler is given the connection its packet came from
(`networking/sender.h`):

- `sender.Guid()` is the connection as a `MafiaNet::PeerGuid`, what
  `SetOwner` and `SetViewer` use; `sender.Connection()` is the same
  connection as a `MafiaNet::RakNetGUID`, what `SendRPC` takes and what
  `BroadcastRPC` skips.
- `sender.Avatar()` is the id of the entity the connection controls
  (its viewer), 0 when it has none. No entity has id 0, so passing it to
  `Read` or `Write` gives an empty handle.
- `sender.Reply(payload)` sends to this connection only.
- `sender.Drop(reason)` closes the connection. The reason is sent to the
  client as written. Packets the connection had already sent are still
  queued; their handlers may run after `Drop` returns.

A `Framework::Networking::Sender` is valid for the length of the handler. What is kept beyond it
is the guid.

### The rules

**One lock, taken in one order.** The flecs world is one piece of state, so
there is one lock over it. A thread that holds the world may take more
handles, nested, with no lock-order rules between entities. What it may not
do is ask to write while it holds only a read: a shared lock cannot be
upgraded without deadlocking, so that logs a critical line and aborts the
server, in every build type. A scope that will write takes its write handle
first.

```cpp
// Aborts: a write asked for while `vehicle` is held only for reading.
auto vehicle = world.Read<Vehicle>(msg.vehicleId);
auto driver  = world.Write<Human>(vehicle.Get<Seats>()->driver);

// Take the write first; reads under it are fine.
auto vehicle = world.Write<Vehicle>(msg.vehicleId);
auto driver  = world.Read<Human>(vehicle.Get<Seats>()->driver);
```

**Hold the world briefly.** While any thread holds it for writing, every
other thread that asks for a handle waits, and so does the tick's pass.
Read what you need into plain values, let go, and do the slow part after.

**A thread that waits for the world gets it before the thread that let it
go.** Every thread passes a gate (a `std::mutex`) to take the world's
`std::shared_mutex`, and keeps the gate while it waits. The tick holds the
world for writing for its whole pass and asks again within microseconds; a
packet handler that waited through the pass has the gate, so the tick
queues behind it, whatever the platform. With the standard library's lock
alone it did not: measured with a 20 ms pass taken back to back, a waiting
writer got the lock 0 to 4 times a second on Linux, and a waiting reader
and writer 0 to 9 times a second on macOS. With the gate, each of the two
got it 31 to 50 times a second for the pass's 50 (Linux, on 2 and on 12
processors; macOS), and waited two passes at worst: between several threads
at the gate the order is `std::mutex`'s, which promises none, so one waiter
can be served a pass after another. It follows that a thread holding a handle must not
wait for another thread that takes one (a loop on the tick workers started
inside a handle's scope, whose iterations take handles): a writer that
queued in between is waiting for the first thread, and the workers queue
behind the writer.

**These abort when called with a handle held**, because they wait for
another thread that may need the world:

- `Events::EmitReservedSync`. The handlers that would answer ask the world
  for entities. A handler that needs a veto lets go of its handles, asks,
  and takes them again.
- `Instance::RunOnScriptThread`, for the same reason: the task it waits
  for runs where scripts run and may need the world. Let go first
  (`handle.Reset()`), or use `PostToScripts`, which does not wait.

An asynchronous emit (`EmitReserved`, `EmitReservedTo`, `EmitClient`),
`PostToScripts` and `TaskScheduler::PostToOwner` are fine with a handle
held: they copy and queue. So is building the arguments: the scripting
wrapper of an entity (`Builtins::Entity` and what derives from it, so
`WrapScriptPlayer`, `WrapScriptEntity` and a mod's own handles) keeps the
id and asks the world for nothing when it is constructed.
`Instance::ScriptPlayer` and `Builtins::Entity::Wrap<T>` ask it which entity
the id names, as `World::Exists` does: a read, which nests in the handles
already held. A handler may
raise an event about the entities it holds:

```cpp
auto [player, vehicle] = world.Write<Human, Vehicle>(sender.Avatar(), msg.vehicleId);
if (!player || !vehicle) {
    return;
}
vehicle.Modify<Seats>([&](Seats &seats) {
    seats.ids[msg.seat] = sender.Avatar();
});
EventVehiclePlayerEntering(msg.vehicleId, sender.Avatar(), msg.seat); // wraps both ids for scripts
```

A wrapper made for an id whose entity is gone is not an error either: its
methods resolve when they are called and answer with nothing. Only a script
writing `new Entity(id)` itself is refused an id that names no entity
(`Entity::ConstructFromScript`, for a mod's own handle classes too).

**Convert what a script passed in before taking a handle.** A binding that
receives script values (`v8pp::from_v8`, reading a property of an options
object) runs script when it converts them: a getter, a `toString`, a proxy.
That script may ask the world for a write handle while the binding holds a
read. Read every argument into plain C++ values first, then take the handle.

**A cache of your own needs a lock of its own.** A map a handler fills and
the tick or a script binding reads (a per-isolate class table, a lookup by
name) is reached from several threads. Guard it with a mutex, held for the
lookup only and never while script runs, or register it with the world. A
mod mutex that is ever held while taking a handle must never be taken
inside a handle's scope elsewhere.

**Systems and observers run with the world held.** A flecs system or
observer the game registers runs inside the tick's pass, or inside the
handle whose write triggered it, with the world already held. It works on
the world it is given and does not ask `Framework::Networking::Replication::World` for handles. What must wait
until nothing is held (an emit that waits, a task run on the script thread)
it hands to `Framework::Networking::Replication::World::WhenNoneHeld`, which runs it on the same thread once
that thread lets go of its last handle. Capture ids, not entities: the
entity may be gone when the task runs.

**Callbacks are told by id.** A state-change handler
(`AddStateChangeHandler`) is called with `StateChange::entity`, the
entity's id. An owner-changed callback (`SetOnOwnerChanged`) is called with
the id when `SetOwner` or a delegation election changes the owner. Both may
run with the world held by the thread that made the change: they ask the
world for nothing that would wait, and hand anything else to
`Framework::Networking::Replication::World::WhenNoneHeld`. A script's listener (`entity.state.onChange`, the
`entityStateChange` event) is not one of these: it always runs on the script
thread, later, whoever wrote the bag.

A change written off the script thread is delivered to a script's listener
after the write has returned. Writes to one key from different threads (a
packet handler and the tick, say) may therefore reach the listener in
another order than they were made in. When the order matters, the listener
reads the bag's current value (`entity.state.get(key)`) rather than trusting
the value it was called with.

**A handler that throws loses its packet, not the server.** An exception
out of an RPC handler, or out of `OnPlayerConnect`, `OnPlayerReady` or
`OnPlayerDisconnect`, is logged with the RPC's digest (or the override's
name) and the sender, and the packet thread goes on with the next packet.
Handles are let go by the unwinding. The sender is not dropped; a handler
that wants that calls `sender.Drop`.

**Client script events are rate-limited** on the packet thread, before they
reach scripts: 50 a second with bursts of 200 for each connection
(`InstanceOptions::clientEventRate`, `clientEventBurst`). An event over
that is dropped and counted (`Instance::ClientEventsDropped()`). A client
that keeps at it past the flood limit (`clientEventFloodRate` 75,
`clientEventFloodBurst` 300) is dropped with "Reliable network event
overflow.". A rate of 0 turns a limit off.

**A handler does not capture a mod object by pointer and use it bare.**
What it touches is an entity, registered state, or something that guards
itself (a mutex of its own, an atomic). `this` captured to call
`PostToScripts` is fine; `this->_registry` read on the packet thread while
`PostUpdate` writes it is a data race.

### Consistency

A handler that writes a vehicle and a player holds the world while it does,
so no other thread sees one changed and not the other, and the pass sends
both changes in the same pass.

### What it costs

- Every entity access takes the world's lock. A writer, the tick's pass
  included, has the whole world alone: a handler that holds a write handle
  delays the pass, and the pass delays every handle. Keep scopes short.
- Handlers run one at a time. One slow handler delays every packet behind
  it, from every connection.
- The automatic replication worker count is one lower than before on the
  same host: the packet thread has a core.
- One more scripting runtime, and the hop to the script thread now applies
  to events raised by RPC handlers.
- Nothing here has been measured under load yet.

## What still runs on the tick thread

Completions and tick-thread routes, voice and text-label upkeep, the
replication pass (with MafiaNet's interest and delegation inside it) and
`PostUpdate`. Code there reaches entities through handles like everyone
else.

Each resource has its own isolate, and all of them share the script thread,
as in FiveM and MTA:SA: one slow script still delays the other scripts.
Long script work belongs in a `worker_threads` worker.

## Measuring

`FrameworkReplicationBench` reports the replication half of a tick.
`FW_BENCH_WORKERS=0,3,12` picks the worker counts:

```
FW_BENCH_WORKERS=0,3,-1 build/bin/FrameworkReplicationBench 250 500 1000
```

On a live server the slow-tick warning says where a tick's time went
(no packet is handled in a tick), `ReplicationManager::LastPassMs()` is the
last pass of the flecs world, and Tracy shows `Server::TickThreadTasks` and
the pass. The packet thread is the Tracy thread `Packets`; a handler
that holds it is reported by the slow-handler warning.

The packet thread has not been measured under load. The tests check that
the tick keeps its cadence while a handler sleeps for 900 ms (the longest
gap between two ticks must stay under 300 ms), and that connect and disconnect storms
leave nothing behind. They print timings and assert no throughput.
