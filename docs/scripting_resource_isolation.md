# Resource Isolation on the Server

Every server resource runs in its own Node.js environment: its own isolate,
libuv loop, context and `require` cache. This is the model FiveM's server
uses (`citizen-scripting-node`), and this document is the plan for moving the
framework's server scripting to it.

The client is out of scope. It runs on the standalone V8 engine with one
shared isolate and keeps doing so.

## Why

Today every server resource shares one Node environment. Stopping a resource
has to find and undo everything it created, one kind of thing at a time:

- event handlers, message handlers and state bag subscriptions are dropped by
  name;
- timers are found through a `setTimeout`/`setInterval` shim that records the
  owner of each callback;
- the `require` cache is evicted by path, and ESM imports get a new URL
  identity, so a restart re-reads edited files.

Anything without such a shim outlives its resource. A tester running a large
roleplay server found the first one: worker threads started with
`node:worker_threads` keep running after `stop` or `ensure`, so every reload
leaks a thread. Open sockets, HTTP servers and child processes are the same
class of leak.

With one environment per resource, stopping the resource frees its
environment. `node::FreeEnvironment` stops and joins the environment's
workers and closes its handles, so a resource cannot leak what it started, and
the shims above are no longer needed. Resource environments are created with
`kTrackUnmanagedFds`, so files opened with `fs.open()` are closed with them too.

It also gives every resource a heap of its own, which makes per-resource
memory figures and limits possible, and lets permissions such as worker
spawning be granted per resource.

It does **not** stop one resource from blocking the others. All environments
run on the server's scripting thread, as FiveM's do. (That thread is no longer
the tick thread: see `docs/server_threading.md`. A resource that computes in
JavaScript holds up the other resources, not replication. One that blocks
inside a long native call, such as `fs.readFileSync`, cannot be interrupted
and still holds up both.) Long work still belongs in
a worker thread; what changes is that the worker now dies with its resource.

## The model

- `NodeRuntime` is one environment. The engine initialises the process-wide
  platform once; every runtime is created against it and run on the
  scripting thread.
- A runtime runs only when it has work, in a tick or between two: I/O on its
  loop, a due timer or immediate, or a call into it whose queues wait for the
  tick. A resource with nothing due costs nothing, whatever it holds, so the
  idle cost of a server does not grow with its resources. Between ticks the
  server runs a runtime as soon as it has work (`NodeEngine::RunUntil`), and
  starts nothing in the last millisecond before the tick.
- Each runtime keeps a referenced handle of its own on its loop, as Electron
  does for the loop it embeds, so the loop is always alive and `uv_run` runs
  whatever reaches it. That includes the platform's tasks: V8 posts them to
  the isolate's loop (`uv_async_send`), and its delayed ones become
  unreferenced timers there, which never ran on a loop nothing else kept
  alive (an `Atomics.waitAsync` timeout, for one).
- How the server learns a loop has I/O depends on the platform. On Linux and
  macOS it polls every loop's backend fd at once, libuv's own embedding API.
  A Windows loop is a completion port, which libuv offers no way to wait on
  from outside, so each runtime has a watcher thread blocked on its port, as
  Electron's `NodeBindingsWin` does. The watcher takes a completion, gives it
  back unchanged (libuv reads a completion from its `OVERLAPPED`), signals
  the server and parks until the loop has run. It signals and parks in one
  step (`SignalObjectAndWait`): libuv creates the port for one running
  thread, and a watcher still running when the loop dequeues would hide the
  packet from it (electron/electron#14319).
- The tick's own work goes to the runtimes with work too. V8 reports every
  outermost call into an isolate as it completes
  (`AddCallCompletedCallback`), so a runtime entered since its last tick, by
  any path, is ticked to run what that call queued. Script that runs in a
  tick marks the runtime again, so it gets one more tick for what the loop
  does not show, such as an unreferenced immediate.
- Finding the runtimes with work costs nothing per idle runtime either. A
  busy loop wakes the server thousands of times a second, and asking every
  loop for its next timer on each wake-up cost more than the loop's own work
  (beside 200 idle resources, a third of the round trips were left). Runtimes
  report to a `RuntimeSchedule` instead: their watcher names the loop with a
  completion, and a runtime's due time is read from its loop again only after
  something ran in it or entered it, which is all that can change it. On
  Linux and macOS each wait still polls every loop's fd.
- The engine's first environment is created with the default flags and owns
  the inspector and the process state (working directory, title, signals).
  Every further environment is created with `kNoCreateInspector`: Node allows
  one inspector agent per process and asserts on a second. A sandboxed engine
  applies its sandbox to every resource's environment, not only its own.
- An environment starts from Node's built-in startup snapshot
  (`NodeSetupSource`, `scripting/node_setup.h`), which takes most of the
  bootstrap out of creating it. `libnode.dll` does not export the snapshot's
  class, so on Windows every environment runs the full bootstrap. Elsewhere
  libnode has to be built with its snapshot, as the pinned one is: Node
  aborts when asked for an environment from a snapshot it was built without.
  Node gives every isolate of a process the snapshot blob of the first
  isolate created, because V8 shares its read-only heap between them, and a
  first isolate created without the blob makes a later start from the
  snapshot fatal. So the first environment is made alone and decides for the
  process: if the snapshot gives none that once, all are bootstrapped. Node
  leaves the switch that denies process state out of an environment it
  deserialises, unless the environment is a worker's, so `NodeRuntime::Create`
  applies a copy of it (`kNoProcessStateSwitch` in `node_runtime.cpp`). The
  copy mirrors Node's `does_not_own_process_state.js` and has to be checked
  against it whenever libnode is repinned.
- The next resource's environment is made ahead, on a thread of its own, while
  the server runs: nothing of what making one costs depends on the resource
  that will use it. A resource that starts takes the spare and the thread
  makes another. On every platform, with or without the snapshot.
- A resource's runtime is created when the resource starts and destroyed after
  its `resourceStop` handlers settle. A runtime stopped from inside itself (a
  resource stopping itself, one it is waiting on, or one stopped by another
  resource's event handler) is destroyed at the next tick instead, once no
  script is running at all: native code further up the stack may still hold
  handles into it.
- `process.exit()` stops the resource that calls it, not the server. Node's
  default exit handler would end the process; each resource's environment gets
  one that stops its JavaScript at once. From the next tick the runtime is cut
  off (calls into it throw, what it owed other resources is rejected, its
  handlers are dropped) and the resource is stopped, once any start or stop
  already under way has finished. A resource that exits while it loads fails to
  start. Node's `process.on('exit')` handlers run only when the resource calls
  `process.exit()` itself, not when it is stopped; use `resourceStop`.
- The engine keeps its own runtime too, the host. Native code that runs outside
  any resource builds its values there, and they are copied into each resource
  that receives them.
- `Engine::GetIsolate()` and `GetContext()` name the runtime the thread is
  executing in: a resource's own while inside it, the host otherwise. Native
  code reached from a resource (a binding, an event it emits) therefore works
  in that resource's isolate without being told which one it is.
- A call into a runtime from outside its JavaScript - the host entering through
  `EngineScope` or `Engine::Execute`, another runtime calling an export or a
  handler, a reply or a cross-runtime promise settling - runs inside a Node
  callback scope, as Node's own callbacks do. What it queues with
  `process.nextTick` or a promise runs as the call returns, before the host
  does anything else, and an unhandled rejection or a throwing `nextTick`
  callback reaches the resource's error handling then. Entries that nest (a
  handler emitting to its own runtime, a builtin entering the engine from
  inside a script) drain once, when the outermost returns. A call made through
  raw V8 with no scope has what it queued run at the runtime's next tick
  instead.
- Each runtime gets the same bindings: the engine runs the setup callback
  inside every runtime it creates, and the server module registers the
  framework builtins and the project's SDK callback from it.
- An uncaught error in a runtime belongs to its resource. It is attributed
  directly, not by reading file paths out of the stack.

### What crosses between resources

Values no longer pass between resources by reference. Anything that crosses
(event arguments, export values and calls, message payloads, handler results)
is copied out of one isolate and rebuilt in the other:

| Value | Arrives as |
| --- | --- |
| `undefined`, `null`, booleans, numbers, bigints, strings | the same value |
| arrays, plain objects | copies, with cycles rejected |
| `Date`, `Map`, `Set`, `ArrayBuffer`, typed arrays | copies |
| framework value types (`Vector3`, `Quaternion`, `Color`, ...) | the receiving resource's class of the same name, by value; the components cross as doubles, and an instance of a script's subclass arrives as the base class. One holding a component that is not a number crosses as a plain object |
| framework entities (`Player`, ...) | the same entity, wrapped again: a new object each time, not the one the receiving resource is otherwise given for that entity |
| functions | a callable reference into the owning resource |
| instances of a resource's own classes | plain objects; the prototype does not cross |
| symbols, promises, cycles, weak collections | refused, with the path to the value |
| more than about a million values, or 256 MB of strings and binary data | refused |
| `SharedArrayBuffer` and views on one | refused (see below) |

An object reached twice is copied twice; the bound above is what stops a few
nested references from expanding into a copy without end.

A function reference calls back into the resource that owns the function, with
its arguments and its result copied the same way. A reference whose owner has
stopped throws when called. A resource that receives the same function twice
gets the same reference both times. A function sent as a property of an object
(an exported API's method) runs with the owner's object as `this`, so methods
work across resources and act on the owner's state, not on the caller's copy.

Properties are rebuilt as own data properties: an own `"__proto__"` key arrives
as an own property and never replaces the prototype.

An event or message handler in another resource is called for its outcome
only: what it returns is never copied back, so returning an object that cannot
cross (a timer, a socket) is not an error. A returned `false` still vetoes a
cancellable event, a returned promise is still waited on, and a throw or
rejection still reaches the emitter. It is also logged under the handler's
resource, and an emission nobody awaits is not the emitter's unhandled rejection.

Shared memory cannot be shared between resources. Each environment frees its
array buffers through its own allocator, which dies with the resource, so a
`SharedArrayBuffer` that outlived the resource that made it would crash the
server when its last holder let go. Sharing it with the resource's own worker
threads is unaffected.

### Breaking changes for resources

- An object shared through an export is a copy. Changing it in one resource is
  not seen by the other; share state through exported functions instead.
- Instances of a resource's own classes lose their prototype when they cross.
- `instanceof` against another resource's classes is false, including the
  built-ins (`Error`, `Array`) of another environment.
- `globalThis` is no longer shared. Anything one resource put there for
  another to read is gone.
- Only the first environment owns process state, so calls such as
  `process.chdir()` throw `ERR_WORKER_UNSUPPORTED_OPERATION` inside a
  resource.
- `process.exit()` inside a resource stops that resource instead of ending
  the server process.

Resources that pass plain data through events and exports, and call exported
functions with it, are not affected.

### Changes for projects (C++)

Most project code keeps working, because `GetIsolate()` follows the runtime
that is executing and values built in the host are copied into resources:

- `ModuleRegister` runs once per runtime, not once per server, and registers
  into whichever runtime is being set up.
- Native events keep their shape. Arguments built in the host are copied into
  each resource that handles them, so a project that builds them per isolate
  (kcd2's `EmitReservedEvent`) needs no change.
- A project's own handle types (kcd2's `Horse`, `Npc`, ...) must be registered
  with `Builtins::RegisterHandleTransfer<T>(name)` in `PostInit`, each derived
  class after its base; anything else with `ValueTransfer::RegisterHostType`.
  Unregistered, a handle derived from `Player` or `Entity` arrives as the
  framework base class. The framework's value types and `Entity`, `Player`,
  `TextLabel` and `StateBag` are registered already.
- Per-isolate state must really be per isolate. A class cache held in a single
  static (one `v8pp::class_<T>` for the whole server) breaks the first time a
  resource's runtime registers bindings; key it by isolate.
- A `v8::Global` a project keeps beyond one call is bound to the runtime it was
  made in, which may now be a resource's that is destroyed when the resource
  stops. Drop such handles from `Engine::AddRuntimeDisposingListener`, which
  runs with the isolate still alive, and resolve a pending promise inside the
  isolate it was made in, not the one `GetIsolate()` names at that moment.
- Enter a runtime through `EngineScope`, or run a script through
  `Engine::Execute`, so that what the call queues runs as it returns. A call
  made with only V8's own scopes (`v8::Locker`, `Isolate::Scope`,
  `Context::Scope` and a `Function::Call`) has no Node callback scope: its
  `process.nextTick` callbacks and promise continuations wait for the
  runtime's next tick, or for the next scoped call into it to return.

This is a scripting-layer change and a minor version bump under the versioning
rules.

### Start-up, entity objects and value types

How runtimes start, how an entity reaches a script and how the value types are
bound are all built for speed (figures under "Cost per runtime" below and in
`code/tests/bench/scripting_bench.cpp`). Little of it shows. What does, for a
resource, on the server unless said otherwise. The client, out of scope for
the rest of this document, shares the items on entity objects, on the value
types and what a script can tell of them, on natives that take a vector and on
client timers; the others are Node's and the server's alone.

- **An entity is one object.** Whatever hands a script an entity (an event
  argument, `Players`, a query, `entityStateChange`, `entity.state`) hands it
  the same object each time, per runtime, so `a === b` holds and a property a
  script set on it is still there. The object is kept until the entity is
  destroyed, or on the client until it streams out; an entity that streams
  in again is given a new one. Not covered: a handle that came from another resource (the table
  above), what `new Entity(id)` makes in a script, and a wrapper of an entity
  that is already gone.
- **`Vector2`, `Vector3`, `Vector4`, `Quaternion` and `Color` are JavaScript
  classes**, on the client too. Their components are doubles while they are in
  script (`v.x = 0.1; v.x === 0.1`) and become floats when a native takes
  them. They are own enumerable data fields: `Object.keys(v)` lists them and
  `{...v}` copies them, as a plain object.
- **A native that takes a vector takes an instance of the class**, a script's
  subclass included, and answers a plain `{x, y, z}` with a `TypeError`;
  natives bound with the `glm` types accept any object with the fields. A
  component that is not a number is refused with a `TypeError` when the value
  reaches the native, not when it is assigned. `NaN` and the infinities are
  numbers and pass. Two forms answer differently: a native whose parameter
  is a `std::optional` of a vector refuses a value of another type with a
  plain `Error`, and one whose parameter is a `std::variant` with a vector
  among its alternatives no longer takes the vector at all (a known
  limitation of v8pp, below).
- **What else a script can tell of the value types.** An error a vector's
  method throws has frames of `framework:value_classes` in its stack, above
  the script's own. `console.log(v)` and `util.inspect(v)` on the server show
  the fields (`Vector3 { x: 1, y: 2, z: 3 }`). The methods and `length`
  compute in doubles, so results differ from the float ones in the last
  digits. A frozen vector's mutating methods (`add`, `normalize`, ...) throw
  a `TypeError`, as assigning to its fields does in strict code. Own
  properties a script added to a vector do not cross to another resource:
  only the components do.
- **`process.cwd()`** in a resource is the process's working directory at the
  time of the call, not the one the resource started in. `process.chdir()`
  stays refused there.
- **`UV_THREADPOOL_SIZE`** is set to twice the processors the server may use
  (its affinity and, on Linux, its cgroup's CPU quota counted), no fewer than
  8 and no more than 64, unless the server's environment has the variable
  already, whatever its value. It shows in `process.env` and child processes
  inherit it.
- **`async_hooks.executionAsyncResource()`** inside a call the host makes into
  a runtime (an event handler, an export called from another resource) is one
  object shared by every such call into that runtime, not one per call.
  `AsyncLocalStorage` does not use it, unless Node runs with
  `--no-async-context-frame` (which `NODE_OPTIONS` can carry): there
  `enterWith()` keeps its store on that object, so a store entered in one
  host call would still be there in the next ones into that runtime. The
  flag is not supported.
- **Client timers** behave as before, except that two live timers never share
  an id: not after the id counter wraps, and not after a timer callback
  replaces the context (`V8Engine::ResetContext`).

And for a project's C++:

- **Raise events with the entity's one object.** `Instance::ScriptPlayer(isolate,
  id)` on the server gives the object the Framework's own events carry, which
  is what `WrapScriptPlayer` answered for that player before or answers now.
  For any handle class, `Builtins::Entity::Wrap<T>(isolate, id)` does the
  same. A wrapper built directly (`T::GetClass(isolate).import_external(...)`,
  `v8pp::class_<T>::create_object`) still works and is a new object each time.
- **`WrapScriptPlayer` and `WrapScriptEntity` overrides stay as they are.**
  The Framework keeps what they answer. `WrapScriptPlayer` may be called for
  an object that is then discarded: when a collection wrapped the player
  first, it is asked once, for that player and runtime, to compare classes. An
  override whose class differs from the one the collection wraps replaces the
  kept object each time one follows the other; have both wrap the same class.
- **The value types are not v8pp classes.** This is a source break:
  `Vector3::GetClass` is gone, and `v8pp::class_<Vector3>` (its
  `unwrap_object`, `import_external` and the rest) no longer compiles for the
  five types, with a message naming what to use instead. A bound function
  cannot take a `Vector3 *` or a non-const `Vector3 &`. Take and return the
  types by value (or `const &`), or from a raw callback use
  `ValueClasses::Read` and `Vector3::NewInstance`
  (`scripting/builtins/README.md`, "Value types"). `NewInstance` never
  returns an empty handle: where script cannot run (the stack at its limit,
  an isolate being terminated) it builds the instance without.
- **A `std::variant` parameter with a value type among its alternatives
  still builds and no longer takes it.** For an object, v8pp's variant
  converter tries only the alternatives that are wrapped classes, so a
  vector passed to `std::variant<Vector3, double>` throws `Error: Unable to
  convert argument to variant.`, where it was accepted before. Until
  MafiaHub's v8pp handles it, bind the vector and the other types as
  separate overloads or take a `v8::Local<v8::Value>`. A wrong-typed
  argument for a `std::optional<Vector3>` parameter is v8pp's plain `Error`,
  not a `TypeError`.
- **Isolate data slot 2 is the Framework's.** `Scripting::kIsolateDataSlot`
  (`scripting/isolate_data.h`) names the `v8::Isolate::SetData` slot the
  Framework keeps its own state of an isolate in; v8pp is built to use slot
  3 and Node uses none, so slots 0 and 1 are free for a mod. Setting up an
  isolate aborts if the slot is already taken. `Scripting::IsolateLocal<T>`
  is how that state is keyed: a pointer per isolate, read from the isolate
  itself, so a lookup takes no lock on any thread and costs the same
  whichever isolate the thread asked about last. `Find` reads the isolate,
  so the caller is inside it; `Erase` may be given an isolate that is
  already gone. An isolate the Framework did not create gets its block the
  first time a Framework handle class is used in it. `Builtins::UnregisterAll`
  lets that block go: it is freed there, or, while something is still kept
  in it (a runtime of `FunctionReferences`, a callback scope host), when the
  last of those is taken back. A process may make 256 `IsolateLocal`
  (`IsolateData::kKeys`), handle classes included, and aborts at start past
  that.
- **Open a Node callback scope with `Scripting::CallbackScopeGuard`**
  (`scripting/callback_scope.h`), an object on the stack, where `EngineScope`
  is not used. `OpenCallbackScope(isolate)` still compiles and does the same
  through an allocation of the guard; it now returns a
  `std::unique_ptr<CallbackScopeGuard>`, under the old name `CallbackScope`.
  What an engine of your own used to say how its scope opens no longer
  compiles: `CallbackScopeOpener` is gone, `CallbackScope` is a final class
  nothing derives from, and `RegisterCallbackScope` takes a
  `CallbackScopeHost *` (implement `OpenScope` and `CloseScope`) in place of
  the opener function.

### Monitoring resources

`ResourceMonitor` (`scripting/resource_monitor.h`) charges script time to the
runtime the engine enters: its own tick and its loop runs between ticks
(timers, I/O, `await` continuations), a cross-runtime call or settlement, an
event or message handler, a state bag listener, a message reply. What an entry
queues runs as it returns, and is charged with it. Entering a runtime pauses
the one it was entered from, so a resource is not charged for the resources it
calls. A resource re-entered through another (its handler calls a second
resource, whose code raises an event the first one handles) is charged for
both of its frames, as its own time. The server closes one frame at the top of
each server tick (`NodeEngine::CloseMonitorTick`), so script run between two
ticks counts in the first one's frame. Once a second the monitor also reads
each runtime's heap and its collector's pauses, counted from zero at the
runtime's start, so a resource's startup collections are in its first second.
Its window is the last minute of wall time, however long the ticks in it took.
It runs on the main thread only.

- `NodeEngine::GetRuntimeStats()` returns, per runtime, the mean and worst
  script time per server tick over the last minute, total script time, heap
  used, committed and limit, external memory, collector time per second and
  pause count, and the slow reports below.
- The `resmon` console command prints the time view of them: per runtime, the
  mean and worst script time per tick, heap used and limit, collector time per
  second and slow reports, sorted by script time. `resmon heap` prints the
  memory view: heap used, committed and limit, external memory, collector time
  and pauses, sorted by what each runtime holds.
- An event or message handler, state bag listener, export call, message reply,
  runtime tick or loop run between ticks whose own script time reaches
  `slow-script-ms` (server.json, default 50, 0 turns it off) logs one line
  naming the resource and, for a handler or listener, the event or key, for an
  export call, the function's name and the calling resource; at most once every
  10 s for the same resource, kind and name. Time it spent in other resources
  is theirs and is reported against them.
- With Tracy connected, each runtime's tick is a `Scripting::Runtime` zone
  and each loop run between ticks a `Scripting::RunLoop` zone, both named after
  its resource, and every collector pause of 1 ms or more is a
  message naming the runtime.

  Time a script is parked for a server tick is charged to nobody.

### Limits

A resource that uses more than its share is stopped before it takes the
server's scripts, or the server, with it. Three keys of server.json
(`InstanceOptions::maxScript*`, `NodeEngine::SetLimits`), 0 turning each off:

| Key | Default | What it bounds |
| --- | --- | --- |
| `max-script-ms` | 10000 | how long a script runs without returning |
| `max-script-heap-mb` | 1024 (at least 64) | a resource's JavaScript heap |
| `max-script-workers` | 64 | the Workers a resource has running at once |

- **At the time or heap limit the resource is stopped**, the way
  `process.exit()` stops it, with an error naming the limit in the log and in
  `script.errors`. A script cut off at any instruction ran no `finally` and
  lost the `await`s it was waiting on, so nothing more runs in that runtime,
  its own `resourceStop` handlers included. The other resources hear
  `resourceStop` for it, its dependents stop with it, and a resource that was
  calling it gets an error ("stopped during the call") and carries on.
  `errorBehavior: "restart"` starts it again; `"continue"` cannot apply, and
  stops it. A limit reached before the start has finished fails the start, and
  like any start that fails it is not tried again.
- **Time is the resource's own**, as the monitor charges it: not what it
  spends in the resources it calls, nor what it waits for a server tick, but
  all of one entry (a run of its loop, a handler, a call, its files loading),
  with the promises it settles and the handlers of its own it raises. It is
  noticed at most 100 ms late.
- **V8's loop unrolling is off** (`--no-turboshaft-loop-unrolling`): it drops
  the interrupt check from some loops that never end, `for (;;) new
  Array(1000).fill(0)` for one, and nothing could stop those. Loops with a
  small fixed count, such as a 4x4 matrix product, run up to a third slower.
  V8 also refuses the code cache built into libnode under another flag, so a
  resource takes 2 ms longer to start, and more with each of Node's modules it
  loads (eight large ones: 7 ms, now 20).
- **A script that blocks in native code** (`execSync`, a synchronous read) is
  stopped once that code returns, not before.
- **The heap** is V8's: what `resmon` shows as heap, not the external memory
  of Buffers and ArrayBuffers, which has no limit. Garbage does not count: V8
  collects before it reports the limit. With 0 V8's own limit applies, a few
  gigabytes, and reaching it stops the resource all the same, where it ended
  the process before.
- **Past the Worker limit** `new Worker()` throws, and nothing is stopped. A
  Worker's heap is bounded by `max-script-heap-mb` too; Node ends a Worker
  that fills it with `ERR_WORKER_OUT_OF_MEMORY`. A Worker's own loops hold up
  nobody and have no time limit, and the Workers a Worker starts are not
  counted.
- The engine's own runtime and the client's V8 engine have no limits.

Measured with `FrameworkScriptingBench` on Apple Silicon, the limits add about
0.1 ms to the creation of a runtime, and the flag above takes it from 2.7 to
5 ms. Nothing shows in an event or an export call.

A resource that computes for more than 10 s in one go, at start-up too, has to
move that work to a Worker, or its operator raise `max-script-ms`.

## Plan

1. **Runtime split** - `NodeRuntime` extracted from `NodeEngine`; the engine
   can create further runtimes. No behaviour change. *(done)*
2. **Value transfer** - copy a value out of one isolate and into another, with
   the table above; unit-tested across two runtimes. *(done)*
3. **Function references** - call a function owned by another runtime,
   synchronously, with arguments and results transferred; promises settle
   across runtimes. *(done)*
4. **Per-resource runtimes** - `ResourceManager` creates and destroys a runtime
   with each resource; builtins and the SDK callback register per runtime;
   every runtime is ticked; uncaught errors are attributed by runtime instead
   of by stack. *(done)*
5. **Cross-runtime builtins** - events, exports, imports and messages dispatch
   across runtimes through the transfer and references above; state bag
   subscriptions are per isolate already and go with the runtime. *(done)*
6. **Remove the shims** - the timer-ownership wrapper, module eviction and the
   ESM reload hooks go from the Node engine; a fresh runtime per start does
   their work. The client's V8 engine keeps its own. *(done)*
7. **Projects** - kcd2, m2o, m3o and hogwarts register their handle types and
   drop the handles they keep in a resource's runtime when it stops.
8. **Follow-ups** - a per-resource monitor (time and heap per runtime, slow
   handler warnings) *(done, see "Monitoring resources")*, an opt-in for worker
   threads per resource, and inspector access to a chosen resource.

## Open questions

- **Inspector.** Only one environment can own it. Debugging a resource needs
  either the inspector attached to that resource's environment on demand, or
  Node's worker-style inspector parent handles.
- **Cost per runtime.** Each environment pays for an isolate and, where there
  is no snapshot, Node's bootstrap. Measured on Apple Silicon (RelWithDebInfo,
  `build/bin/FrameworkScriptingBench`, on a machine doing other work):
  creating and destroying a runtime takes 2.65 ms, and 3.10 ms from the
  snapshot without an environment made ahead. Fully bootstrapped it took
  14.37 ms on that machine. Windows still runs the full bootstrap, since
  libnode.dll does not export the snapshot; what a runtime costs there, with
  its environment made ahead, is not measured. Memory per resource has not been
  measured since environments start from the snapshot. Idle, a resource costs
  nothing: on Windows (RelWithDebInfo),
  60 resources holding a timer or nothing add under 3 ms of scripting-thread
  time a second, where ticking every runtime and visiting every live loop each
  millisecond cost about 90 ms. On Windows each runtime also has a watcher
  thread, blocked on its loop's port while there is no I/O. The snapshot API
  (`CommonEnvironmentSetup::CreateFromSnapshot`, `EmbedderSnapshotData`) is
  marked experimental in node.h. Start-up and memory are still to measure on
  Windows and Linux servers.
- **Cost per call.** From the same bench and machine, before and after the
  work described under "Start-up, entity objects and value types":

  | | Before | After |
  | --- | --- | --- |
  | event, handler in the same resource | ~190 ns | ~137 ns |
  | event, handler in another resource | ~650 ns | ~460 ns |
  | export call, two numbers | ~635 ns | ~440 ns |
  | export call, a record | ~1025 ns | ~830 ns |
  | the same entity wrapped again | 163 ns | ~96 ns |
  | `new Vector3(1, 2, 3)` | 158 ns | 4.6 ns |
  | `a.add(b)` | 128 ns | 2.0 ns |
  | reading `v.x` | 55 ns | 0.5 ns |
  | a native returning a `Vector3` | ~165 ns | 44 ns |
  | a native taking a `Vector3` | 57 ns | 85 ns |

  The figures come from several runs on a machine whose runs differ by about
  10%, so only the larger differences mean anything. A native taking a vector
  is slower: it reads three fields where it used to unwrap a pointer. Not
  measured on Windows or Linux.
- **Worker permission.** FiveM refuses workers unless the operator names the
  resource. Whether to do the same is a security decision; adding it later
  breaks servers that already rely on workers.
