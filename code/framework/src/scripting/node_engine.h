/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// CRITICAL: Include <cerrno> BEFORE any Node.js/libuv headers on Windows.
// Node.js/libuv headers interfere with Windows SDK errno definitions,
// causing EINVAL, ERANGE to be undefined when later headers need them.
#include <cerrno>

#include "engine.h"
#include "function_references.h"
#include "isolate_data.h"
#include "node_runtime.h"
#include "resource_monitor.h"
#include "script_gate.h"
#include "script_watchdog.h"

#include <node.h>
#include <uv.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Framework::Scripting {

    /**
     * What a resource may use before the engine stops it (docs/scripting_resource_isolation.md, "Limits"). 0 leaves one
     * out.
     */
    struct ScriptLimits {
        // How long a resource's script may run without returning, in its own time: what it spends in the resources it
        // calls is theirs, and what it waits for a server tick is nobody's.
        int32_t timeMs = 0;
        // The most a resource's JavaScript heap may hold. Without one V8's own limit applies, a few gigabytes; a
        // resource that reaches either is stopped, where V8 would end the process.
        uint64_t heapBytes = 0;
        // How many Workers a resource may have running at once.
        int32_t workers = 0;
    };

    /**
     * Configuration options for NodeEngine.
     */
    struct NodeEngineOptions {
        /**
         * Enable sandbox mode for client-side usage.
         * When enabled, dangerous APIs are disabled:
         * - fs (filesystem access)
         * - net, dgram, tls, http, https, http2 (network access)
         * - child_process (process spawning)
         * - worker_threads (threading)
         * - cluster (process clustering)
         * - os (most methods disabled)
         * - process.env (environment variables hidden)
         * - process.exit, process.kill, process.abort (process control)
         * - require.resolve paths are restricted
         */
        bool sandboxed = false;

        /**
         * Threads of Node's platform pool, which every isolate in the process shares for collection and
         * compilation. With an isolate per resource a server sizes it to its cores. Read once, by the first
         * engine initialised in the process.
         */
        int platformThreads = 4;

        /**
         * Process name shown in Node.js (argv[0]).
         */
        std::string processName = "mafiahub";

        /**
         * Enable the Node.js inspector agent for debugging.
         * Only effective when compiled with FW_NODE_INSPECTOR define.
         */
        bool enableInspector = false;

        /**
         * Port for the inspector agent to listen on.
         */
        int inspectorPort = 9229;

        /**
         * Host for the inspector agent to bind to.
         */
        std::string inspectorHost = "127.0.0.1";

        /**
         * If true, pause execution at start until a debugger connects.
         */
        bool inspectorWaitForDebugger = false;
    };

    /**
     * Node.js embedded engine for scripting.
     * Can run in full mode (server) or sandboxed mode (client).
     *
     * Full mode provides complete Node.js APIs including require(), fs, http, etc.
     * Sandboxed mode restricts dangerous APIs for secure client-side execution.
     */
    class NodeEngine final: public Engine {
      public:
        explicit NodeEngine(const NodeEngineOptions &options = {});
        ~NodeEngine() override;

        [[nodiscard]] ScriptingError Init() override;
        void Shutdown() override;
        bool ExecuteFile(std::string_view filepath) override;

        /**
         * Process pending Node.js events (non-blocking).
         * Call this from game loop to process async operations.
         */
        void Tick() override;

        /**
         * Run what becomes ready in any runtime until `deadline` - I/O completions, due timers and immediates - as soon
         * as it is ready instead of at the next tick. The server calls this in place of sleeping between ticks. It starts
         * no script in the last millisecond and sleeps that out, and returns early while an uncaught error waits in
         * DrainPendingErrors(), so the error is handled before its runtime runs again.
         *
         * With a `slice`, it also returns once runtimes have had work for that long since it was called, for a caller
         * that has other things to look at between scripts; waiting with nothing to run still lasts until `deadline`.
         * A runtime that is ready is run even if the slice was over before one could be.
         * Interrupt() ends either.
         */
        void RunUntil(std::chrono::steady_clock::time_point deadline, std::chrono::steady_clock::duration slice = std::chrono::steady_clock::duration::max());

        /**
         * Any thread: makes the RunUntil() in progress return without waiting out its deadline, or the next one
         * return at once. For whoever has just given the engine's thread something else to do.
         */
        void Interrupt();

        /**
         * The threads libuv's pool gets (file system, DNS, crypto and zlib work of every runtime) on a machine with
         * `hardwareThreads` of them, 0 when that is unknown: twice as many, between 8 and 64. Init() sets
         * UV_THREADPOOL_SIZE to it unless the variable is already in the environment, whatever its value.
         * The variable it sets is the process's: scripts see it as process.env.UV_THREADPOOL_SIZE and child processes
         * inherit it.
         */
        static int IoThreadsFor(unsigned hardwareThreads) noexcept;

        /**
         * Pending uncaught error from process.on('uncaughtException') or
         * process.on('unhandledRejection'), queued while script runs in
         * Tick() or RunUntil() for deferred processing outside of V8/libuv
         * callbacks.
         */
        struct PendingUncaughtError {
            std::string resourceName;
            std::string errorMessage;
            uint64_t serial = 0; // The resource's runtime that raised it; 0 when it was attributed by its stack.
        };

        /**
         * Install the C++ handler for uncaught exceptions/rejections.
         * The bootstrap already installs JS process handlers that prevent crashes.
         * This method connects them to a C++ callback for error attribution.
         * Must be called with V8 scopes active.
         * @param resourcesPath Path to resources directory for extracting resource names from stacks
         */
        void InstallUncaughtExceptionHandler(const std::string &resourcesPath);

        /**
         * Drain pending uncaught errors. Returns and clears the queue.
         * Call after Tick() or RunUntil() to process errors outside of V8/libuv callbacks.
         */
        std::vector<PendingUncaughtError> DrainPendingErrors();

        /**
         * Whether the runtime that raised `error` still runs its resource. An error queued by a runtime that has since
         * been stopped or replaced is about a resource that no longer exists, and is only to be logged.
         */
        bool IsFromCurrentRuntime(const PendingUncaughtError &error) const;

        /**
         * Check if this engine is running in sandboxed mode.
         */
        bool IsSandboxed() const {
            return _options.sandboxed;
        }

        /**
         * Get the engine options.
         */
        // For a host that runs the engine on a thread of its own: RunUntil() gives the world up through the gate
        // while it waits for work and between two runtimes, and returns at once when the gate turns it away. Not
        // owned; null, the default, runs as before.
        void SetRunGate(RunGate *gate) {
            _runGate = gate;
        }

        // For a host that runs the engine on a thread of its own: a runtime GetIsolate() and GetContext() name on
        // another thread. Code there builds values the way it always did (an EngineScope, or V8's own scopes,
        // on the engine's isolate), in an isolate the engine's thread never enters, so neither side waits for the
        // other's lock; what it emits is copied across. It has the bindings a resource's runtime has and runs no
        // script. From the engine's thread, once per name, after Init() and before any other thread uses the
        // engine: the threads the runtimes are for read the list of them without a lock.
        bool CreateOffThreadRuntime(std::string_view name);

        // Makes the runtime of that name the one the calling thread sees, so that two threads off the engine's never
        // wait for each other's isolate either. A thread that bound none sees "tick", and so does one that asks for
        // a name that was not created, which is logged.
        void BindOffThreadRuntime(std::string_view name);

        // Whether the last RunUntil() ended because the gate turned it away.
        bool LostRunGate() const {
            return _gateLost;
        }

        // Before Init(), and before any other engine in the process initialised: the platform pool is made once.
        void SetPlatformThreads(int threads) {
            _options.platformThreads = threads;
        }

        const NodeEngineOptions &GetOptions() const {
            return _options;
        }

        // What each resource may use. Before Init(), or from the engine's thread; the heap and Worker limits are those of
        // the runtimes created from then on.
        void SetLimits(const ScriptLimits &limits);
        const ScriptLimits &GetLimits() const {
            return _limits;
        }

        /**
         * Create a further environment on the platform this engine initialised, bootstrapped the
         * same way as the engine's own: its own isolate, loop and context.
         * @return The runtime, or null with the reason in `error`.
         */
        std::unique_ptr<NodeRuntime> CreateRuntime(std::string &error) const;

        // Where the process's environments come from, for tests. After the first Init() in the process.
        NodeSetupSource &GetSetupSource() const {
            return *_setupSource;
        }

        /**
         * Get the Node.js environment.
         */
        node::Environment *GetEnvironment() const {
            return _runtime ? _runtime->GetEnvironment() : nullptr;
        }

        /**
         * The isolate of the runtime this thread is executing in: a resource's own while inside it, the
         * engine's otherwise. Native code reached from a resource therefore builds its values in that
         * resource's isolate.
         */
        v8::Isolate *GetIsolate() const override;

        /**
         * The context of the runtime GetIsolate() names.
         */
        v8::Local<v8::Context> GetContext() const override;

        // One runtime per resource: see docs/scripting_resource_isolation.md.
        bool CreateResourceRuntime(const std::string &resourceName) override;
        void DestroyResourceRuntime(const std::string &resourceName) override;
        std::string WhyResourceRuntimeEnded(const std::string &resourceName) const override;
        v8::Isolate *GetResourceIsolate(const std::string &resourceName) const override;
        bool ExecuteResourceFile(const std::string &resourceName, std::string_view filepath) override;
        std::string GetResourceForIsolate(v8::Isolate *isolate) const override;
        FunctionReferences *GetFunctionReferences() const override {
            return _references.get();
        }

        // The runtime a running resource executes in, or null. For diagnostics and tests.
        NodeRuntime *GetResourceRuntime(const std::string &resourceName) const;

        // Script time, heap and collector cost of the engine's runtime and every resource's.
        ResourceMonitor &GetMonitor() {
            return _monitor;
        }
        std::vector<RuntimeStats> GetRuntimeStats() const {
            return _monitor.Snapshot();
        }

        // Ends one server tick for the monitor, and samples the heaps once a second. The server calls it at the top of
        // each tick, not from Tick(), which a resource starting or stopping pumps while it waits.
        void CloseMonitorTick();

      private:
        static std::unique_ptr<NodeRuntime> CreateRuntime(std::string &error, std::string_view bootstrap);
        bool InitializeNode();
        bool CreateEnvironment();
        // Locks down the runtime `context` belongs to. The caller holds its scopes.
        bool ApplySandbox(v8::Local<v8::Context> context);

        // An uncaught error's text, as the bootstrap's handlers pass it: "[origin] message".
        static std::string ReadUncaughtError(const v8::FunctionCallbackInfo<v8::Value> &info);

        static void OnUncaughtError(const v8::FunctionCallbackInfo<v8::Value> &info);

        // A resource's runtime reports its uncaught errors here, already attributed to it.
        static void OnResourceUncaughtError(const v8::FunctionCallbackInfo<v8::Value> &info);

        struct ResourceRuntime {
            std::string resourceName;
            std::unique_ptr<NodeRuntime> runtime;
            uint32_t reference = 0;
            uint64_t serial    = 0;       // Tells this runtime from a later one of the same resource.
            NodeEngine *engine = nullptr; // What the runtime's error sink reports to.
            bool exited        = false;   // It called process.exit(): stopped, and no longer ticked.
            bool retired       = false;   // Its resource stopped: it waits to be freed, and no longer runs.
            bool closed        = false;   // Since then cut off from other runtimes and from the builtins.
            uint64_t heapFull  = 0;       // The heap limit it reached, in bytes.
            std::string limitReached;     // What it exited for when it did not call process.exit() itself.
        };

        // A resource that called process.exit() or reached a limit, to be stopped at the next tick.
        struct PendingExit {
            std::string resourceName;
            uint64_t serial = 0;
            int code        = 0;
        };

        // Leave the references and free the environment. The runtime must not be executing.
        void TeardownResourceRuntime(std::unique_ptr<ResourceRuntime> runtime);

        // Whether a runtime can be freed now: nothing runs in any isolate on this thread, so no native code holds a
        // borrowed handle into it.
        bool CanTeardownNow(const ResourceRuntime &runtime) const;

        // Destroy the runtimes whose destruction was deferred because script was running.
        void FlushRetiredRuntimes();

        // Runs on the thread that runs `isolate`, between two instructions of its script: ends the resource if it is over
        // a limit. `data` is the engine.
        static void OnLimitCheck(v8::Isolate *isolate, void *data);
        // `data` is the ResourceRuntime. Called inside a collection, where nothing can be stopped yet.
        static size_t OnNearHeapLimit(void *data, size_t currentLimit, size_t initialLimit);
        // Ends the runtime as process.exit() does.
        static void EndAtLimit(ResourceRuntime &runtime, std::string reached);

        // Stop the resources that called process.exit() or reached a limit since the last tick.
        void StopExitedResources();

        // Cut a runtime that called process.exit() off from the others and from the builtins' tables, ahead of its
        // teardown. The runtime must not be executing.
        void CloseExitedRuntime(ResourceRuntime &runtime);

        // Tick every resource runtime that is not executing further up the stack.
        void TickResourceRuntimes();

        // Hand the monitor every idle runtime's heap and collector totals.
        void SampleRuntimes();

        // Run these runtimes' loops (null is the engine's own) until `workEnd`, unless script started or stopped resources. The
        // first one RunUntil() runs, while `ran` is false, may start until `stopAt`.
        void RunReady(const std::vector<ResourceRuntime *> &ready, uint64_t generation, std::chrono::steady_clock::time_point workEnd, std::chrono::steady_clock::time_point stopAt, bool &ran);

        // Whether a tick has anything to run in `runtime`: a completion on its loop, a timer, immediate or callback
        // due, or a call into it whose queues wait for the tick. A runtime without is left alone, so an idle resource
        // costs a tick nothing.
        bool HasWork(NodeRuntime &runtime) const;

        void SleepUntil(std::chrono::steady_clock::time_point until);

#ifdef _WIN32
        // Sleep until a loop's watcher signals a completion or `until`, whichever is first.
        void WaitForWork(std::chrono::steady_clock::time_point until);

        // The runtimes the schedule has work for that can run now, as RunReady() takes them.
        void CollectReady(std::chrono::steady_clock::time_point now, std::vector<ResourceRuntime *> &due, std::chrono::steady_clock::time_point &next);
#else
        // Which loops have I/O to run, read in one poll over every backend fd, for the tick to run those alone.
        void PollReadyLoops();
#endif

        NodeEngineOptions _options;
        ScriptLimits _limits;

        static std::unique_ptr<node::MultiIsolatePlatform> _platform;
        static std::shared_ptr<node::InitializationResult> _initResult;
        // What every environment in the process is made from, the engine's own first: they all start the same way.
        static std::unique_ptr<NodeSetupSource> _setupSource;
        static bool _platformInitialized;

        // Before the runtimes, which report to it until they are destroyed.
        RuntimeSchedule _schedule;

        std::unique_ptr<NodeRuntime> _runtime;

        ResourceMonitor _monitor;
        // While there is a time limit. After the monitor, which it reads.
        std::unique_ptr<ScriptWatchdog> _watchdog;
        // A runtime reached its heap limit and has not been ended for it yet.
        bool _heapFull = false;

        // Calls and values between the engine's runtime and every resource's.
        std::unique_ptr<FunctionReferences> _references;
        uint32_t _hostReference = 0;
        struct OffThreadRuntime {
            std::string name;
            std::unique_ptr<NodeRuntime> runtime;
            uint32_t reference = 0;
        };
        // In the order they were created; none goes before Shutdown().
        std::vector<OffThreadRuntime> _offThreadRuntimes;
        // Tells this engine's off-thread runtimes from any other's, and from its own before a Shutdown(): what a
        // thread bound is only good for the set it was bound in.
        uint64_t _offThreadSet = 0;
        // Whether the calling thread is one the off-thread runtimes are for.
        bool OffEngineThread() const;
        // The off-thread runtime `current` belongs to, or else the one the calling thread sees; null on the engine's
        // thread.
        NodeRuntime *OffThreadRuntimeFor(v8::Isolate *current) const;

        // One runtime per running resource, and the isolate each one owns.
        std::map<std::string, std::unique_ptr<ResourceRuntime>, std::less<>> _resourceRuntimes;
        // The resource runtime an isolate is, kept in the isolate: asked by every thread that opens a scope on the
        // engine (GetIsolate, GetContext) about the isolate it is inside. Null for another engine's.
        ResourceRuntime *EnteredRuntime(v8::Isolate *isolate) const;
        static IsolateLocal<ResourceRuntime> &RuntimesByIsolate();
        // The same by address, for an isolate the asker is not inside and that may have gone.
        mutable std::mutex _runtimeByIsolateMutex;
        std::unordered_map<v8::Isolate *, ResourceRuntime *> _runtimeByIsolate;

        // Runtimes stopped while script was running; destroyed at the next tick.
        std::vector<std::unique_ptr<ResourceRuntime>> _retiredRuntimes;

        std::vector<PendingExit> _pendingExits;
        uint64_t _nextRuntimeSerial = 1;

        // Bumped whenever a resource runtime is created or destroyed, so a walk over them sees the change.
        uint64_t _runtimesGeneration = 0;

#ifdef _WIN32
        // std::this_thread::sleep_until can be held to the 15.6 ms system timer, most of a tick.
        HANDLE _waitTimer = nullptr;
        // What the schedule reported ready, kept between RunUntil()'s rounds.
        std::vector<NodeRuntime *> _ready;
#else
        // RunUntil's poll() over the loops failed with something other than EINTR, which is said once.
        bool _pollFailed = false;
        // The loops this tick's poll found I/O ready in.
        std::vector<NodeRuntime *> _ioReady;
#endif

        // Set by Interrupt(), taken by the RunUntil() it ends.
        std::atomic<bool> _interrupted {false};
        // The runtime Interrupt() wakes: the engine's own, from when it can run until it is taken down.
        std::mutex _wakeMutex;
        NodeRuntime *_wakeTarget = nullptr;
        // Signalled by Interrupt(), for a wait that is on no loop (SleepUntil).
        std::condition_variable _wakeSignal;

        RunGate *_runGate = nullptr;
        // The gate turned the engine away during a wait or between runtimes: it no longer has the world.
        bool _gateLost = false;
        void GateRelease();
        void GateAcquire();

        // Cached JS function that calls setImmediate(()=>{}) each tick.
        // This serves two purposes for inspector CDP message processing:
        // 1. Enters JS execution, triggering V8 safepoint where pending
        //    interrupts (queued via RequestInterrupt) are drained.
        // 2. Activates Node's CheckImmediate uv_check handle, which calls
        //    RunAndClearNativeImmediates → RunAndClearInterrupts internally.
        // Only created when FW_NODE_INSPECTOR is defined and inspector enabled.
        v8::Global<v8::Function> _interruptDrainFn;

        // Pending uncaught errors queued during Tick() for deferred processing
        std::vector<PendingUncaughtError> _pendingErrors;
        // Canonical resources path for extracting resource names from error stacks
        std::string _resourcesPath;
    };

} // namespace Framework::Scripting
