# Scripting Performance Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make V1's Node and V8 scripting faster to start, to enter and to call into, without changing what scripts mean.

**Architecture:** Runtime-level changes borrowed from FrameworkV2 (snapshot start, a spare environment, lock-free per-isolate lookups, cheaper entries), then two binding-level changes: entity wrappers cached per id, and the five value types as JavaScript classes converted by value. A benchmark lands first and is run after every task.

**Tech Stack:** C++23, libnode 26.12.1 (V8 14.6), v8pp (MafiaHub fork), flecs, the repository's `unit.h` test framework.

**Spec:** `docs/superpowers/specs/2026-12-20-scripting-performance-design.md`

## Global Constraints

- Read `AGENTS.md` and `LICENSE.txt` first. Fully qualified names; no `using namespace`, using-declarations or namespace aliases; `_` prefix on private members; `final` classes; `#pragma once`; file header as in neighbouring files.
- Match the comment density and voice of the file being edited. No comment that restates code.
- Build only with `cmake --build build --target <target> -j 12`. The tree is configured `RelWithDebInfo`. Never create another build directory.
- Tests: `build/bin/FrameworkTests` (set `FW_TEST_FILTER=<substring,...>` to narrow) and `build/bin/FrameworkClientScriptingTests`. A new test module is a header in `code/tests/modules/` included from `code/tests/framework_ut.cpp`; copy the shape of `node_runtime_ut.h`.
- Never write outside the repository.
- One commit per task, `Scripting: <description>`, wrapped at 72 columns, no co-author trailer. Commit only the files the task names.
- Code compiled for Windows must keep compiling: anything using `node::EmbedderSnapshotData` is inside `#ifndef _WIN32`.
- Nothing in Tasks 1 to 7 may change what a script or a mod's C++ can observe.
- After each task, run `build/bin/FrameworkScriptingBench` and paste its table in the task report.

## Review Focus

- A resource restarted many times in a row while the spare thread is mid-build: every start gets a working runtime and shutdown never hangs (Task 3 test).
- A runtime disposed while a thread-local lookup still remembers its isolate, then a new isolate allocated at the same address: the lookup must not return the old entry (Task 4 test).
- An entity destroyed and its id's wrapper asked for again in the same tick, from the packet thread's runtime: a fresh wrapper, never the destroyed one's (Task 8 test).
- A script passing a plain `{x, y, z}` object, or a vector with a `NaN`/string component, to a native that takes a `Vector3` (Task 9 test: the first is accepted by `glm` parameters and refused by `Vector3` parameters with a `TypeError`; the second throws `TypeError`).
- A script that subclasses `Vector3` or adds a method to `Vector3.prototype`: instances still convert, and still cross between resources as `Vector3` (Task 9 test).

---

### Task 1: Benchmark

**Files:**
- Create: `code/tests/bench/scripting_bench.cpp`
- Modify: `code/tests/CMakeLists.txt` (target `FrameworkScriptingBench`, declared exactly like `FrameworkValueTransferBench`)

**Interfaces:**
- Produces: executable `build/bin/FrameworkScriptingBench`, printing one line per row: `<name padded to 44> <value> <unit>`.

- [ ] **Step 1:** Read `code/tests/bench/value_transfer_bench.cpp` and `code/tests/modules/resource_isolation_ut.h` for how an engine, a `ResourceManager`, resources on disk and builtins are set up in-process.
- [ ] **Step 2:** Write the bench. Rows, each the best of 15 timed rounds after 10 warm-up rounds, reported in ns per operation unless noted:
  - `runtime create+destroy` (ms; 20 `CreateResourceRuntime`/`DestroyResourceRuntime` pairs, mean)
  - `event, handler in same resource` and `event, handler in other resource` (`Events.emit` from a script loop of 100,000)
  - `export call, 2 numbers` and `export call, small record` (through `Imports`, loop of 100,000)
  - script loops of 1,000,000: `new Vector3(1,2,3)`, `a.add(b)`, `v.x read`, `native returning Vector3`, `native taking Vector3`
  - `same entity wrapped again` (a native that returns the wrapper for id 1 through whatever the framework uses today: `Entity::GetClass(isolate).import_external(isolate, new Entity(1))`)
  The two natives are bound on a `Bench` object in the bench itself with `v8pp::wrap_function`.
- [ ] **Step 3:** Build and run. Expected: a table with every row filled, no crash on exit.
- [ ] **Step 4:** Save the output as the baseline in the task report. Commit `Tests: Benchmark the scripting hot paths`.

### Task 2: Node's built-in snapshot

**Files:**
- Create: `code/framework/src/scripting/node_setup.h`, `node_setup.cpp` (add to the same CMake target as `node_runtime.cpp`)
- Modify: `node_runtime.h/.cpp`, `node_engine.h/.cpp`, `code/tests/bench/value_transfer_bench.cpp` if it calls `CreateRuntime` (signature unchanged)
- Test: `code/tests/modules/node_runtime_ut.h`

**Interfaces:**
- Produces:
  ```cpp
  namespace Framework::Scripting {
      class NodeSetupSource final {
        public:
          NodeSetupSource(node::MultiIsolatePlatform *platform, std::vector<std::string> args, std::vector<std::string> execArgs);
          ~NodeSetupSource();
          // Thread-safe. From Node's built-in snapshot where there is one, else CommonEnvironmentSetup::Create.
          std::unique_ptr<node::CommonEnvironmentSetup> Make(node::EnvironmentFlags::Flags flags, std::string &error);
          bool UsesSnapshot() const;
          void DisableSnapshotForTesting(); // before the first Make
      };
  }
  ```
  `NodeRuntime::Create(NodeSetupSource &source, node::MultiIsolatePlatform *platform, node::EnvironmentFlags::Flags flags, std::string_view bootstrap, std::string &error)` replaces the overload taking args. `NodeEngine` owns one static `NodeSetupSource` beside `_platform`.

- [ ] **Step 1: Failing tests** in `node_runtime_ut.h`: (a) on non-Windows, after `engine.Init()`, the engine's source reports `UsesSnapshot() == true`; (b) a resource runtime created from it evaluates `require('node:os').platform().length > 0`, fires a `setTimeout(…, 5)` after ticking, and `process.version` is a string; (c) with a second `NodeSetupSource` built over the same platform and `DisableSnapshotForTesting()`… is not possible in one process (all environments must start the same way), so instead unit-test the fallback decision as a free function `bool ShouldFallBack(bool snapshotProven, bool made)` returning true only for `(!proven, !made)`.
- [ ] **Step 2:** Run with `FW_TEST_FILTER=node_runtime`; expect failures to compile.
- [ ] **Step 3: Implement** following `FrameworkV2/code/script/src/nodejs/script_nodejs_platform.cpp` `Platform::State::NewSetup`: `node::EmbedderSnapshotData::BuiltinSnapshotData()` once; `CreateFromSnapshot`; on failure before any success, log one warning through `Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)` and never try again; on failure after a success, return the error. `#ifndef _WIN32` around all of it. The engine's own runtime (created first, `kDefaultFlags`) goes through the same path.
- [ ] **Step 4:** Full `FrameworkTests` pass. Bench: `runtime create+destroy` must drop; report both numbers.
- [ ] **Step 5:** Commit `Scripting: Start Node environments from the built-in snapshot`.

### Task 3: An environment made ahead

**Files:**
- Modify: `node_setup.h/.cpp`, `node_runtime.cpp`, `node_engine.cpp`
- Test: `code/tests/modules/node_runtime_ut.h`

**Interfaces:**
- Produces, on `NodeSetupSource`:
  ```cpp
  // The spare when one is ready and was made with `flags`, else Make(). Asks the thread for the next spare.
  std::unique_ptr<node::CommonEnvironmentSetup> Take(node::EnvironmentFlags::Flags flags, std::string &error);
  void KeepSpare(node::EnvironmentFlags::Flags flags); // which flags the spare is made with; starts the thread on first Take
  void StopSpare();                                     // joins the thread and frees an untaken spare
  ```
  `NodeRuntime::Create` calls `Take`. `NodeEngine` calls `KeepSpare` with the resource-runtime flags after its own runtime exists, and `StopSpare` in the last engine's `Shutdown` before V8 could be torn down.

- [ ] **Step 1: Failing tests:** a runtime built from a taken spare (assert the source's `SparesTaken()` counter is 1 after the second resource runtime) runs a timer, `await fs.promises.readFile(__filename…)` of a temp file under the build tree, and `(function f(){ f(); })()` throws `RangeError`; 20 create/destroy pairs in a row succeed; destroying the engine immediately after a `Take` does not hang (test completes).
- [ ] **Step 2:** Verify they fail.
- [ ] **Step 3: Implement** after `FrameworkV2/code/script/src/nodejs/script_nodejs_spare.cpp`: a thread with a 4 MiB stack (`uv_thread_create_ex`), a mutex and condition variable, `Take` waits for a build in progress rather than building a second one. The spare thread makes the `CommonEnvironmentSetup` only.
- [ ] **Step 4:** Full tests; bench `runtime create+destroy` reported.
- [ ] **Step 5:** Commit `Scripting: Build the next Node environment ahead of its resource`.

### Task 4: Per-isolate lookups without a lock

**Files:**
- Create: `code/framework/src/scripting/isolate_table.h`
- Modify: `callback_scope.h`, `class_cache.h`, `node_runtime.cpp` (`RuntimesByIsolate`), `node_engine.h/.cpp` (`_runtimeByIsolate`), `function_references.cpp` (`runtimeByIsolate`/`FindRuntime`), every caller of `OpenCallbackScope`
- Test: create `code/tests/modules/isolate_table_ut.h`

**Interfaces:**
- Produces:
  ```cpp
  namespace Framework::Scripting {
      // isolate -> T*, written rarely under a mutex, read without one by a thread that asks for the
      // isolate it asked for last. A generation makes a remembered answer worthless once any entry leaves.
      template <typename T>
      class IsolateTable final {
        public:
          void Set(v8::Isolate *isolate, T *value);
          void Erase(v8::Isolate *isolate);
          T *Find(v8::Isolate *isolate) const;
      };

      // Replaces OpenCallbackScope: on the stack, no allocation. Empty for an isolate with no opener.
      class CallbackScopeGuard final {
        public:
          explicit CallbackScopeGuard(v8::Isolate *isolate);
          ~CallbackScopeGuard();
      };
      class CallbackScopeHost { // what a runtime registers; node.h stays out of this header
        public:
          virtual void OpenScope(void *storage) = 0;  // placement-constructs into kCallbackScopeStorage bytes
          virtual void CloseScope(void *storage) = 0;
      };
      void RegisterCallbackScope(v8::Isolate *isolate, CallbackScopeHost *host);
      void UnregisterCallbackScope(v8::Isolate *isolate);
  }
  ```
  `NodeRuntime` implements `CallbackScopeHost`, keeps one `v8::Global<v8::Object>` as the resource of every `node::CallbackScope` it opens (also in `DrainTaskQueues`), and still calls `ScheduleChanged()` after a scope closes.

- [ ] **Step 1: Failing tests** in `isolate_table_ut.h` (no V8 needed; use fake pointers): Set/Find/Erase; Find after Erase returns null on the same thread that cached it; Erase of A then Set of another value at the same key returns the new value; two threads each alternating between two keys get right answers over 100,000 lookups.
- [ ] **Step 2:** Verify failure.
- [ ] **Step 3: Implement** `IsolateTable` after `script_gate.cpp`'s `Find` (thread-local last key, last value, last generation, plus the table's address since the cache is per type). Move the five lookups onto it. Replace `const auto x = OpenCallbackScope(isolate);` with `const Framework::Scripting::CallbackScopeGuard x(isolate);` everywhere.
- [ ] **Step 4:** Full tests including `server_script_thread`, `resource_isolation`, `function_references`. Bench rows for events and exports reported.
- [ ] **Step 5:** Commit `Scripting: Look runtimes up by isolate without a lock`.

### Task 5: Fewer locks and copies on the way into a handler

**Files:**
- Modify: `builtins/events.cpp`, `function_references.cpp`, `value_transfer.cpp`, `engine_helpers.h`
- Test: `code/tests/modules/value_transfer_ut.h`, `function_references_ut.h`

**Interfaces:**
- Produces in `engine_helpers.h`:
  ```cpp
  // A string's UTF-8 into `out`, replacing its contents. One-byte ASCII is read in place; a string of at
  // most 4096 units skips the length pass.
  void WriteUtf8(v8::Isolate *isolate, v8::Local<v8::String> string, std::string &out);
  ```
  `ToUtf8` and `value_transfer.cpp` use it.

- [ ] **Step 1: Failing tests:** `WriteUtf8` round-trips `""`, `"abc"`, a 4096-char ASCII string, a 5000-char ASCII string, `"é"` (one-byte, not ASCII), `"日本"`, a lone surrogate `"\uD800"` (becomes U+FFFD), and a string with an embedded NUL.
- [ ] **Step 2:** Verify failure.
- [ ] **Step 3: Implement** `WriteUtf8` with `v8::String::ValueView` as in `FrameworkV2/code/script/src/js/script_js_instance.cpp` (`CopyAscii`). In `Events::InvokeHandler` pass `args` straight to `Call` (no per-handler vector). In `Events::DispatchHandlers` and `EmitReservedSync`, while consecutive handlers belong to the same other isolate, hold one `v8::Locker` and `v8::Isolate::Scope` for the run (`std::optional`, released before a handler of a different isolate and before `ReleaseEmission`). In `FunctionReferences::State::Invoke`, build `argv` in a `std::array<v8::Local<v8::Value>, 8>` with a vector only beyond 8.
- [ ] **Step 4:** Full tests; bench event and export rows reported. If the held-locker run shows no gain on `event, handler in other resource`, remove it and say so.
- [ ] **Step 5:** Commit `Scripting: Enter a handler's runtime with fewer locks and copies`.

### Task 6: libuv's thread pool

**Files:**
- Modify: `node_engine.h/.cpp`
- Test: `code/tests/modules/node_runtime_ut.h`

**Interfaces:**
- Produces: `static int NodeEngine::IoThreadsFor(unsigned hardwareThreads) noexcept;` returning `clamp(max(hardwareThreads, 4 when 0) * 2, 8, 64)`.

- [ ] **Step 1: Failing test:** `IoThreadsFor(0) == 8`, `(2) == 8`, `(8) == 16`, `(18) == 36`, `(64) == 64`.
- [ ] **Step 2:** Verify failure.
- [ ] **Step 3: Implement.** In `InitializeNode`, before `node::InitializeOncePerProcess`: if `uv_os_getenv("UV_THREADPOOL_SIZE")` finds nothing, `uv_os_setenv` it to `IoThreadsFor(std::thread::hardware_concurrency())`.
- [ ] **Step 4:** Full tests.
- [ ] **Step 5:** Commit `Scripting: Size libuv's thread pool from the machine`.

### Task 7: Client timers

**Files:**
- Modify: `v8_engine.h/.cpp`, `v8_engine_callbacks.h` if it touches `_timers`
- Test: `code/tests/client_scripting_ut.cpp`

**Interfaces:**
- Unchanged public API: `AddTimer`, `CancelTimer`, `ClearResourceTimers`, `ProcessTimers`, `kMaxTimers`.

- [ ] **Step 1: Failing tests** (they should pass today for ordering; add them first to pin behaviour, then one that fails): timers due in the same tick fire in creation order, whichever was due first; a callback that cancels a later due timer prevents it; a callback that adds a 0 ms timer does not run it in the same `ProcessTimers`; an interval re-arms; cancelling inside its own callback stops an interval. Failing one: with 4,000 pending far-future timers and one due, `ProcessTimers` visits at most 2 entries (expose `size_t V8Engine::GetLastTimerVisits() const` for the test).
- [ ] **Step 2:** Verify the last fails.
- [ ] **Step 3: Implement:** `std::unordered_map<uint32_t, std::unique_ptr<TimerEntry>>` by id and a `std::set<std::tuple<time_point, uint64_t /*sequence*/, uint32_t /*id*/>>` of pending timers; collect the due ids first, then run each, looking it up by id.
- [ ] **Step 4:** `build/bin/FrameworkClientScriptingTests` passes.
- [ ] **Step 5:** Commit `Scripting: Find due client timers without scanning them all`.

### Task 8: Entity wrappers are cached

**Files:**
- Create: `code/framework/src/scripting/builtins/wrapper_cache.h`, `wrapper_cache.cpp`
- Modify: `builtins/entity.h/.cpp`, `entity_collection.h`, `state_bag.cpp` (`NewInstance`), `text_label.cpp` (where it wraps a label for script), `builtins.cpp` (`UnregisterAll`), `integrations/server/instance.cpp` (`WrapScriptPlayer` call sites and the destroy callback), the client's stream-out path, `code/tests/bench/scripting_bench.cpp` (the entity row uses `Entity::Wrap`)
- Test: `code/tests/modules/entity_handle_ut.h`

**Interfaces:**
- Produces:
  ```cpp
  namespace Framework::Scripting::Builtins {
      class WrapperCache final {
        public:
          enum class Family : uint8_t { Entity, StateBag };
          // The cached object for (family, id) in `isolate`, or what `make` returns, cached. `fits` says
          // whether a cached object can stand for this request (right class, right incarnation).
          static v8::Local<v8::Value> Get(v8::Isolate *isolate, Family family, uint64_t id, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make);
          static void Forget(uint64_t id);              // any thread; each isolate drops its handles when next entered
          static void UnregisterIsolate(v8::Isolate *isolate); // with the isolate held
      };
  }
  // On Entity:
  template <typename T> static v8::Local<v8::Value> Wrap(v8::Isolate *isolate, uint64_t networkId);
  ```
  `Entity::Wrap<T>` fits a cached object when `v8pp::class_<T>::unwrap_object` gives a handle whose incarnation equals `IncarnationOf(networkId)`; it makes with `T::GetClass(isolate).import_external(isolate, new T(networkId))`.

- [ ] **Step 1: Failing tests:** two `Entity::Wrap<Entity>(isolate, id)` are `StrictEquals`; a property set on the first is read on the second after `isolate->LowMemoryNotification()`; after `WrapperCache::Forget(id)` the next wrap is a different object; a wrap asked as `Player` after one made as `Entity` replaces it and later `Entity` requests get the `Player` object; a new incarnation of the same id gets a new object; `entity.state === entity.state`; `Forget` called from another thread while the isolate is unlocked, then a wrap, gives a new object and does not crash; two isolates never share an object; `new Entity(id)` from script is not the cached object.
- [ ] **Step 2:** Verify failure.
- [ ] **Step 3: Implement.** Per isolate (`IsolateTable`), a map from `(family, id)` to `v8::Global<v8::Object>` and a mutex-guarded list of ids to forget, drained at the top of `Get`. `Forget` appends to every isolate's list. Hook `Forget` to entity destruction: find how `Networking::Replication::World::SetOnEntityDestroyed` is used today and add the call without taking the slot from a mod (chain, or call from where the framework already reacts to a destroyed entity); on the client, call it where an entity streams out. Route `WrapScriptPlayer`'s result through `WrapperCache::Get` at its call sites, with `fits` checking the incarnation through `v8pp::class_<Entity>::unwrap_object`.
- [ ] **Step 4:** Full tests; bench `same entity wrapped again` reported.
- [ ] **Step 5:** Commit `Scripting: Give an entity the same script object each time`.

### Task 9: Value types are JavaScript classes

**Files:**
- Create: `code/framework/src/scripting/builtins/value_classes.h`, `value_classes.cpp` (the classes' JavaScript source as a raw string, compiled once per process and reused through `v8::ScriptCompiler::CreateCodeCache` / `kConsumeCodeCache`)
- Modify: `builtins/vector2.h/.cpp`, `vector3.h/.cpp`, `vector4.h/.cpp`, `quaternion.h/.cpp`, `color.h/.cpp`, `v8pp_types.h`, `builtins.cpp`, `entity.cpp`, `chat.cpp`, `text_label.cpp`, `value_transfer.cpp` only if the host-type hook needs it, `scripting/builtins/README.md`
- Test: create `code/tests/modules/value_classes_ut.h`; existing `js_features_ut.h`, `value_transfer_ut.h`, `scripting_catalog_ut.h`, `client_scripting_ut.cpp`

**Interfaces:**
- Produces:
  ```cpp
  namespace Framework::Scripting::Builtins::ValueClasses {
      enum class Kind : uint8_t { Vector2, Vector3, Vector4, Quaternion, Color };
      void Install(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> global); // defines the five globals, records the catalog entries
      void Uninstall(v8::Isolate *isolate);
      v8::Local<v8::Object> New(v8::Isolate *isolate, Kind kind, const double *components);
      // False when `value` is not an instance of the class. Throws TypeError and returns false when a component is not a number.
      bool Read(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind, double *components);
      bool IsInstance(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind);
  }
  ```
  Component order: `x, y[, z[, w]]`; Quaternion `w, x, y, z` as its constructor takes them today; Color `r, g, b, a`.
  Each C++ type keeps its constructors, accessors, math methods, `vec()`/`quat()`, `Register(isolate, global)` (now a no-op kept for callers, `ValueClasses::Install` does the work once per isolate) and `NewInstance(isolate, glm)`. `GetClass` and `UnregisterIsolate` are removed. `v8pp::convert<T>` is specialized for each (`from_type = T`, by value; `is_valid` is `IsInstance`; `from_v8` throws `std::invalid_argument` when not an instance) and `v8pp::is_wrapped_class<T>` is `std::false_type`.

- [ ] **Step 1: Golden first.** Before changing anything, add a test to `scripting_catalog_ut.h` that exports the catalog's declarations for the five classes and compares them to a string literal captured from today's output. It passes now and must keep passing.
- [ ] **Step 2: Failing tests** in `value_classes_ut.h`, run on a Node runtime and (in `client_scripting_ut.cpp`) on the bare V8 engine. For each class, a table of script expressions and expected values covering every member the v8pp class has today (read each `*.cpp` for the list): constructor defaults, each property, each method's result and that mutators return `this`, statics, `toJSON`, `toString` text equal to today's for `new Vector3(1, 2.5, -3)`, `instanceof`. Plus: `v.x = 0.1; v.x === 0.1`; a native bound with `v8pp::wrap_function` taking `Vector3` by value, by `const &`, returning one, and taking `glm::vec3`; a plain `{x,y,z}` is accepted by the `glm::vec3` native and refused by the `Vector3` one with `TypeError`; `v.x = "5"` then passing `v` throws `TypeError`; a subclass instance and an instance after `Vector3.prototype.foo = …` convert; a `Vector3(0.1, 0.2, 0.3)` sent through an export to another resource arrives `instanceof Vector3` with `x === 0.1`; `entity.position` and `entity.rotation` still work (`entity_handle_ut.h`).
- [ ] **Step 3:** Verify failure.
- [ ] **Step 4: Implement.** Write the classes as plain ES classes with data fields set in the constructor in a fixed order. Measure two ways of `New` with the bench (`ctor->NewInstance(context, n, args)` versus calling a small factory function kept per isolate) and keep the faster. Host-type transfer: copy writes the components as doubles; rebuild calls `New`. Replace every `unwrap_object<Vector3|Quaternion|Color>` in framework code with `ValueClasses::Read`. Catalog: record the same symbols `GetClass` recorded.
- [ ] **Step 5:** Full `FrameworkTests` and `FrameworkClientScriptingTests`. Where an existing test asserts a float-rounded component, change the expectation and list each in the report. Bench vector rows reported.
- [ ] **Step 6:** Commit `Scripting: Make the value types plain JavaScript classes`.

### Task 10: Version, documents

**Files:**
- Modify: the version file (find it from `utils/version.h`'s generator), `docs/scripting_resource_isolation.md` ("Cost per runtime"), `code/framework/src/scripting/builtins/README.md`, `AGENTS.md` only if a statement in it became false

- [ ] **Step 1:** MINOR bump following the last `Release:` commit's diff as the model, unless releases are cut separately from PRs (check `git log` for how versions change; if only `Release:` commits touch it, leave the version alone and say so).
- [ ] **Step 2:** Update the documents with the measured numbers from the final bench run, the snapshot's status per platform, the wrapper cache's rule, and how a value type is bound now.
- [ ] **Step 3:** `cmake --build build --target RunFrameworkTests -j 12` passes.
- [ ] **Step 4:** Commit `Docs: Scripting start-up, wrapper identity and value classes`.
