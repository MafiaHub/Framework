# Scripting performance on V1

## Intent

V2 is where scripting is going, but existing mods run on V1 and will for a while. This work makes V1's
scripting faster for those mods without asking them to rewrite scripts, and with at most a recompile of
their C++. It borrows what V2 proved (`FrameworkV2/docs/scripting.md`, `scripting-dependencies.md`) wherever
V1's design allows it. Both repositories pin the same libnode (26.12.1).

## Goals

- A resource starts and restarts faster, and takes less of the script thread while it does.
- A call into script (an event handler, an export, a timer turn) costs less fixed overhead.
- A call from script into the API costs less, most of all where it returns or takes a vector, a
  quaternion, a colour or an entity.
- Every change is measured: the PR description carries before and after numbers from a benchmark that is
  part of the PR.

## Non-goals

- V1's threading model stays: the script thread, `WorldLock`, `ScriptGate`.
- What `Events.emit`, `Exports` and `ValueTransfer` mean stays: handlers of other resources are still
  called synchronously, functions and promises still cross.
- The client keeps one shared context for its resources.
- No V8 fast API calls and no snapshot of our own (V2 measured both as not worth it).
- No per-resource heap cap: it is a behaviour change with its own design.

## Anti-goals

- A script that runs today and breaks, or silently behaves differently in a way its author would call a
  bug. The two visible changes below are stated and tested.
- A mod that compiles today and needs more than mechanical edits. A mod that binds `Builtins::Vector3` and
  the other value types by value in v8pp signatures, and wraps its own entity classes with
  `import_external`, must build unchanged.
- A speed-up claimed without a number.

## Constraints

- AGENTS.md of this repository: fully qualified names, no using-directives, C++23 within the three
  toolchains, `Utils::Result` at API boundaries, comment density of the surrounding code, atomic commits
  named `Module: description`, the canonical build tree only.
- Built and measured on macOS arm64 (`cmake --build build`). Windows paths are compiled by CI and not
  measured here; the PR says so.
- Node's built-in snapshot is not reachable on Windows (`libnode.dll` does not export
  `node::EmbedderSnapshotData`), and every environment of a process must start the same way: all from the
  snapshot or none.

## Approaches

**Runtime level (start, entry, lookups).** One sensible way: take V2's techniques as they are. They do not
touch what scripts see.

**Value types (Vector2/3/4, Quaternion, Color).** Three ways were considered:

1. *Plain JavaScript classes, C++ types converted by value.* The classes are defined by a script each
   runtime runs once; a vector is an ordinary object with `x`, `y`, `z` fields and methods the JIT inlines.
   The C++ types `Builtins::Vector3` and the others stay as value types, with `v8pp::convert`
   specializations that read and build the JS object, so a bound function taking or returning one still
   compiles. Math in script never leaves script; a native that returns a vector allocates nothing in C++.
   Cost: `Vector3::GetClass` and `v8pp::class_<Vector3>::unwrap_object` go away (a source break for a mod
   that uses them), and components become doubles in script.
2. *Keep the v8pp classes, make them cheaper* (lock-free class lookup, pooled C++ objects). No break, but
   every `v.x` and every `add` still crosses into C++, which is where the time goes.
3. *Typed-array backed vectors.* Fast to pass, but `v.x = 1` needs accessors and each vector carries an
   `ArrayBuffer`; slower to create than a plain object.

Picked: 1, as the only one that removes the crossings. The user chose the "go further" scope and left the
how to the builder.

**Entity wrappers.** Two ways: cache the v8pp wrapper per isolate, class and id (picked), or move entities
to JS classes holding an id as V2 does. The second would break every mod's `inherit<Entity>()` classes.

## Design

One PR against `develop`, one commit per numbered item, in this order. Items 1 to 8 change nothing a
script or a mod can see. Items 9 and 10 do, and come last so they can be split off in review.

### 1. Benchmark

`code/tests/bench/scripting_bench.cpp`, target `FrameworkScriptingBench`, beside
`FrameworkValueTransferBench` and built the same way. It times, through the real engine:

- creating and destroying a resource runtime;
- an event with one handler in the emitting resource, and with one handler in another resource;
- an export call between two resources with number arguments, and with a small record;
- from a script loop: `new Vector3`, `a.add(b)`, reading `v.x`, a native returning a `Vector3`, a native
  taking one, and receiving the same entity wrapper repeatedly.

Method as V2's: a loop of many iterations, warm-up rounds, the best of several timed rounds, nanoseconds
per operation. It prints a table. Run before any other commit for the baseline.

### 2. Node's built-in snapshot

`NodeRuntime::Create` uses `node::EmbedderSnapshotData::BuiltinSnapshotData()` and
`CommonEnvironmentSetup::CreateFromSnapshot` when not on Windows and the blob exists. If the first
environment cannot be created from it, log once and start every environment without it from then on, as
V2's `Platform::State::NewSetup` does. The engine's own runtime, resource runtimes and off-thread runtimes
all take this path.

### 3. An environment made ahead

A thread of the engine builds the next `CommonEnvironmentSetup` (nothing else: no script, no registration)
after one is taken, as V2's `nodejs::Spare` does; `NodeRuntime::Create` takes it or builds its own.
Everything `Create` does after the setup stays on the calling thread. The thread stops with the engine.
On Windows the loop watcher (`StartWatching`) starts when the runtime joins the schedule, as today.

One thing a script can see, accepted: an environment made ahead has its `performance.timeOrigin` at its
making, so `performance.now()` does not start near zero when the resource starts. Differences between two
readings are unaffected, and Node gives an embedder no way to reset the origin.

### 4. Cheaper entry into a runtime

- `OpenCallbackScope`'s global map and mutex go: what opens a scope is reached from the isolate (an
  isolate data slot holding the runtime) and the scope lives on the caller's stack. The resource object
  `node::CallbackScope` needs is one persistent object per runtime, not a new one per entry.
- `NodeRuntime::OnCallCompleted` finds its runtime the same way, without the global mutex.
- A run of calls into the same runtime with nothing between them (several handlers of one resource for
  one event, a settlement following a call) holds the `Locker` and the isolate scope once.

One thing a script can see, accepted: `async_hooks.executionAsyncResource()` inside an entry made by the
host is the same object every time, where it was a new one per entry. `AsyncLocalStorage` does not keep its
store there in this Node.

Draining rules do not change: the nextTick queue and microtasks still run when the outermost scope on a
runtime closes.

### 5. Lock-free lookups

`ClassCache::Find`, `NodeEngine::GetIsolate`/`GetContext` and `FunctionReferences::FindRuntime` answer
from per-isolate data or a thread-local last-isolate cache checked against a generation counter, the
pattern `script_gate.cpp`'s `Find` already uses. The locks stay for the miss path and for writers.

### 6. Arguments and strings

- Arguments of a call into script are built in a fixed stack array with a heap spill, as V2's `Arguments`.
  `Events::InvokeHandler` stops copying the argument vector per handler.
- Reading a string: one-byte ASCII through `v8::String::ValueView`, short strings without the UTF-8 length
  pass (`value_transfer.cpp`'s `WriteUtf8`, `engine_helpers.h`'s `ToUtf8`).

### 7. libuv's thread pool

Before Node starts, set `UV_THREADPOOL_SIZE` to twice the hardware threads, between 8 and 64, unless the
process environment already has it. V2's `Platform::IoThreadsFor`.

### 8. Client timers

`V8Engine::ProcessTimers` and `CancelTimer` stop scanning every timer every tick and re-finding each by id
twice: timers are found by id through a map and due ones through an ordered structure. Order of firing
(by fire time, then by creation) and behaviour when a callback adds or cancels timers stay as tested.

### 9. Entity wrappers are cached (visible)

`Builtins::Entity` gains a static helper that returns the wrapper for an id in an isolate, reusing the one
made before. The cache is keyed by id per isolate and holds the wrapper strongly until the entity is
destroyed (on a client, until it streams out) or its runtime goes; a wrapper whose incarnation no longer
matches, or that is not of the class asked for, is replaced. Everything the framework hands to script goes
through it: `entity_collection.h`, what `Instance::WrapScriptPlayer` returns (a mod's override included),
`TextLabel`, event arguments the framework builds, and `StateBag::NewInstance` for `entity.state` (its own
cache, same rules). Wrappers a mod makes itself with `import_external` keep working uncached; the helper is
public so a mod can adopt it.

Visible change: the same entity is now the same object (`a === b`) where the framework made both, and a
property a script sets on a wrapper is still there next time it sees that entity. `new Entity(id)` from
script still makes a new object.

### 10. Value types are JavaScript classes (visible)

- A script, compiled once per engine and reused through V8's code cache, defines `Vector2`, `Vector3`,
  `Vector4`, `Quaternion` and `Color` in each runtime, with the constructors, properties, methods, statics,
  `toJSON` and `toString` output the v8pp classes have today. The existing tests of those classes
  (`js_features_ut.h` and the client scripting tests) are the contract: they pass unchanged, except where
  they assert float rounding.
- The C++ types keep their constructors, accessors, `vec()`/`quat()` and `NewInstance(isolate, glm)`.
  `GetClass`, `Register`'s v8pp class and `UnregisterIsolate`'s class cache are replaced by the per-isolate
  constructor handles. `v8pp::convert<T>` is specialized for the five types (and `is_wrapped_class<T>` is
  false for them); the existing `glm` converters build the same JS objects. From script, an argument is
  accepted when it is an instance of the class; the `glm` converters keep accepting any object with the
  fields, as today.
- Framework code that called `unwrap_object` on these types (`entity.cpp`, `chat.cpp`, `text_label.cpp`)
  uses the converters.
- `ValueTransfer` recognizes instances of the five classes (by their constructor, per isolate) and carries
  their components as doubles, so a vector crosses between resources as the same vector.
- Fields are plain: `v.x = "5"` no longer throws at the assignment. A vector with a component that is not
  a number is refused with a `TypeError` when it reaches the API.
- The scripting catalog keeps declaring the five classes with the same members and documentation, so the
  generated type files do not change.

Visible change: components are doubles in script. `v.x = 0.1; v.x` gives `0.1`, where it gave
`0.10000000149011612`; C++ still receives floats. Methods that mutate keep returning `this`.

### Version and documents

MINOR bump (scripting layer changes). `docs/scripting_resource_isolation.md`'s "Cost per runtime" is
updated with the measured numbers and the snapshot's status; the README of `scripting/builtins` is updated
where it describes how a value type is bound and how an entity is wrapped.

## Testing

- Existing suites pass: `cmake --build build --target RunFrameworkTests`.
- New tests: the snapshot fallback; a runtime built from a spare setup runs timers, file I/O and a
  recursion that ends in `RangeError`; nested entries still drain once at the outermost; wrapper identity
  and replacement on a new incarnation; each value class against a table of operations; a vector crossing
  between two resources; the catalog's output for the five classes equals what it was.
- The benchmark is run before and after, and its tables go in the PR.

## Left to the builder

- Names, file layout and the exact data structures.
- Whether a JS-constructor call or another way builds a value object fastest from C++: measure both.
- How wide to make the "same runtime" batching of item 4: take what the benchmark rewards.
- Dropping any item whose measured gain is within noise, saying so in the PR.

## Calls made by the author, for the reader to check

- Doubles in script for vector components, rather than rounding to float on every write.
- Strong caching of entity wrappers until destroy, so a property set on one persists reliably.
- The cache covers what a mod's `WrapScriptPlayer` override returns; wrappers a mod builds elsewhere are
  its own to move to the helper.
- Plain vector fields, validated at the API boundary; doubles across resources too.
- `GetClass` of the five value types is removed rather than kept as a shim.
- One PR, ordered so that items 9 and 10 can be split off.
