/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "node_runtime.h"

#include "isolate_data.h"
#include "script_gate.h"

#include <logging/logger.h>
#include <utils/profiler.h>

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <new>

namespace Framework::Scripting {
    namespace {
        // A message per pause this long or longer: shorter scavenges would flood the timeline.
        constexpr double kGCReportMs = 1.0;

        // What Node's bootstrap runs for an environment that does not own the process state, which Node leaves out
        // of one it deserialises from its snapshot unless it is a worker's. Mirrors
        // lib/internal/bootstrap/switches/does_not_own_process_state.js, with unavailable() of
        // lib/internal/process/worker_thread_only.js and the error class of lib/internal/errors.js: to be checked
        // against them whenever libnode is repinned. kIsNodeError is taken from an error of Node's own, and is what
        // makes Node head the stack with the code; a Node that no longer has it under that name is reported through
        // the function Create() leaves on process for the script to take. process.cwd is replaced from C++
        // (ProcessCwd).
        constexpr std::string_view kNoProcessStateSwitch = R"JS((() => {
  const key = 'ERR_WORKER_UNSUPPORTED_OPERATION';
  const symbolMissing = process._frameworkNodeErrorSymbolMissing;
  delete process._frameworkNodeErrorSymbolMissing;
  let kIsNodeError;
  try {
    Buffer.alloc('');
  } catch (error) {
    for (let proto = error; proto !== null && kIsNodeError === undefined; proto = Object.getPrototypeOf(proto)) {
      kIsNodeError = Object.getOwnPropertySymbols(proto).find((symbol) => symbol.description === 'kIsNodeError');
    }
  }
  class NodeError extends TypeError {
    constructor(name) {
      super(`${name} is not supported in workers`);
      Error.captureStackTrace(this, NodeError);
      this.code = key;
    }
    get ['constructor']() {
      return TypeError;
    }
    toString() {
      return `${this.name} [${key}]: ${this.message}`;
    }
  }
  if (kIsNodeError !== undefined) {
    Object.defineProperty(NodeError.prototype, kIsNodeError, { get() { return true; }, configurable: true });
  } else if (typeof symbolMissing === 'function') {
    symbolMissing();
  }
  function unavailable(name) {
    function unavailableInWorker() {
      throw new NodeError(name);
    }
    unavailableInWorker.disabled = true;
    return unavailableInWorker;
  }
  const umask = process.umask;
  process.abort = unavailable('process.abort()');
  process.chdir = unavailable('process.chdir()');
  process.umask = function wrappedUmask(mask) {
    if (mask !== undefined) {
      throw new NodeError('Setting process.umask()');
    }
    return umask(mask);
  };
  if (typeof process.setuid === 'function') {
    for (const name of ['initgroups', 'setgroups', 'setegid', 'seteuid', 'setgid', 'setuid']) {
      process[name] = unavailable(`process.${name}()`);
    }
  }
})();)JS";

        // Once per process: every environment of it comes from the same libnode.
        void NodeErrorSymbolMissing(const v8::FunctionCallbackInfo<v8::Value> &) {
            static std::atomic_flag warned;
            if (!warned.test_and_set()) {
                Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Node's errors no longer carry kIsNodeError: what process.chdir() and its like throw in a resource has its code, but no code in its stack. Check the process-state switch against this libnode");
            }
        }

        // The working directory as the process has it now, as Node's own process.cwd is where the environment does
        // not own the process state. The owner's, which the snapshot holds, remembers its first answer.
        void ProcessCwd(const v8::FunctionCallbackInfo<v8::Value> &info) {
            v8::Isolate *isolate = info.GetIsolate();
            std::string path(1024, '\0');
            size_t length = path.size();
            int error     = uv_cwd(path.data(), &length);
            if (error == UV_ENOBUFS) {
                // length is now what the path needs, its terminator included.
                path.resize(length);
                error = uv_cwd(path.data(), &length);
            }
            if (error != 0) {
                isolate->ThrowException(node::UVException(isolate, error, "uv_cwd"));
                return;
            }
            info.GetReturnValue().Set(v8::String::NewFromUtf8(isolate, path.data(), v8::NewStringType::kNormal, static_cast<int>(length)).ToLocalChecked());
        }

        // V8 names only the isolate when a call completes. Runtimes are made and freed on the scripting thread, while
        // a call completes on whichever thread made it: the tick and packet threads in their own runtimes.
        IsolateLocal<NodeRuntime> &RuntimesByIsolate() {
            static IsolateLocal<NodeRuntime> runtimes;
            return runtimes;
        }

        static_assert(sizeof(node::CallbackScope) <= kCallbackScopeStorage && alignof(node::CallbackScope) <= alignof(std::max_align_t));
    } // namespace

    // For the tests, which declare it themselves: not part of what the header offers.
    std::string_view NoProcessStateSwitch() {
        return kNoProcessStateSwitch;
    }

    std::unique_ptr<NodeRuntime> NodeRuntime::Create(NodeSetupSource &source, node::MultiIsolatePlatform *platform, node::EnvironmentFlags::Flags flags, std::string_view bootstrap, std::string &error) {
        // CommonEnvironmentSetup gives every runtime a fresh isolate and its own uv loop. One made ahead was made on
        // another thread, which left the isolate; from here it is this thread's.
        auto setup = source.Take(flags, error);
        if (!setup) {
            return nullptr;
        }

        std::unique_ptr<NodeRuntime> runtime(new NodeRuntime());
        runtime->_platform = platform;
        runtime->_isolate  = setup->isolate();
        runtime->_env      = setup->env();
        runtime->_setup    = std::move(setup);

        runtime->_keepAlive = new uv_async_t();
        uv_async_init(runtime->_setup->event_loop(), runtime->_keepAlive, nullptr);

        // Node keeps nothing in an isolate's data slots, and this is where it is found out if that changes.
        IsolateData::Attach(runtime->_isolate);
        RuntimesByIsolate().Set(runtime->_isolate, runtime.get());
        runtime->_isolate->AddCallCompletedCallback(&NodeRuntime::OnCallCompleted);
        // Before it runs any script: a server with a script thread asks it for safe points.
        RegisterIsolate(runtime->_isolate);

        v8::Locker locker(runtime->_isolate);
        v8::Isolate::Scope isolateScope(runtime->_isolate);
        v8::HandleScope handleScope(runtime->_isolate);
        v8::Context::Scope contextScope(runtime->_setup->context());

        // From here every entry into the runtime (a script, an event handler, another runtime's call) runs inside
        // Node's scope, as its own callbacks do.
        runtime->_scopeResource.Reset(runtime->_isolate, v8::Object::New(runtime->_isolate));
        RegisterCallbackScope(runtime->_isolate, runtime.get());

        // Every runtime pauses its own heap on this thread, so a long pause is a server tick lost to one resource.
        // The runtime outlives its isolate's last collection: the destructor disposes the isolate inside its body.
        const auto pauses = static_cast<v8::GCType>(v8::kGCTypeScavenge | v8::kGCTypeMinorMarkSweep | v8::kGCTypeMarkSweepCompact);
        runtime->_isolate->AddGCPrologueCallback(&NodeRuntime::OnGCPrologue, runtime.get(), pauses);
        runtime->_isolate->AddGCEpilogueCallback(&NodeRuntime::OnGCEpilogue, runtime.get(), pauses);

        v8::MaybeLocal<v8::Value> loaded;
        // Node gives an environment made with kDefaultFlags the process state as well.
        const bool ownsProcessState = (flags & (node::EnvironmentFlags::kDefaultFlags | node::EnvironmentFlags::kOwnsProcessState)) != 0;
        if (source.UsesSnapshot() && !ownsProcessState) {
            const std::string script = std::string(kNoProcessStateSwitch) + std::string(bootstrap);
            // What the overload taking the script does, after process.cwd is replaced.
            loaded = node::LoadEnvironment(runtime->_env, [&](const node::StartExecutionCallbackInfo &info) -> v8::MaybeLocal<v8::Value> {
                v8::Isolate *isolate           = runtime->_isolate;
                v8::Local<v8::Context> context = isolate->GetCurrentContext();
                v8::Local<v8::Function> cwd;
                if (!v8::FunctionTemplate::New(isolate, ProcessCwd, {}, {}, 0, v8::ConstructorBehavior::kThrow)->GetFunction(context).ToLocal(&cwd)) {
                    return {};
                }
                cwd->SetName(v8::String::NewFromUtf8Literal(isolate, "cwd"));
                if (info.process_object->Set(context, v8::String::NewFromUtf8Literal(isolate, "cwd"), cwd).IsNothing()) {
                    return {};
                }
                v8::Local<v8::Function> symbolMissing;
                if (!v8::Function::New(context, NodeErrorSymbolMissing).ToLocal(&symbolMissing) || info.process_object->Set(context, v8::String::NewFromUtf8Literal(isolate, "_frameworkNodeErrorSymbolMissing"), symbolMissing).IsNothing()) {
                    return {};
                }
                v8::Local<v8::Value> main;
                if (!v8::String::NewFromUtf8(isolate, script.c_str(), v8::NewStringType::kNormal, static_cast<int>(script.size())).ToLocal(&main)) {
                    return {};
                }
                return info.run_cjs->Call(context, v8::Null(isolate), 1, &main);
            });
        }
        else {
            const std::string script(bootstrap);
            loaded = node::LoadEnvironment(runtime->_env, script.c_str());
        }
        if (loaded.IsEmpty()) {
            error = "Failed to load Node.js environment";
            return nullptr;
        }

        return runtime;
    }

    // The filter above leaves only the atomic pauses, which V8 14.6 never nests; the type check is the same
    // insurance Node's perf_hooks keep (nodejs/node#44046), for a V8 that interleaves another pair inside one.
    void NodeRuntime::OnGCPrologue(v8::Isolate *, v8::GCType type, v8::GCCallbackFlags, void *data) {
        auto *runtime = static_cast<NodeRuntime *>(data);
        if (runtime->_gcType != 0) {
            return;
        }
        runtime->_gcType  = type;
        runtime->_gcStart = std::chrono::steady_clock::now();
    }

    void NodeRuntime::OnGCEpilogue(v8::Isolate *isolate, v8::GCType type, v8::GCCallbackFlags, void *data) {
        auto *runtime = static_cast<NodeRuntime *>(data);
        if (type != runtime->_gcType) {
            return;
        }
        runtime->_gcType = static_cast<v8::GCType>(0);
        const double ms  = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - runtime->_gcStart).count();
        ++runtime->_gcPauses;
        runtime->_gcPauseMs += ms;
        if (ms < kGCReportMs || !FW_PROFILE_CONNECTED()) {
            return;
        }
        v8::HeapStatistics heap;
        isolate->GetHeapStatistics(&heap);
        const char *kind          = (type & v8::kGCTypeMarkSweepCompact) ? "mark-compact" : ((type & v8::kGCTypeMinorMarkSweep) ? "minor mark-sweep" : "scavenge");
        const std::string message = fmt::format("GC {} {:.1f} ms in {} (heap {} MB)", kind, ms, runtime->_name, heap.used_heap_size() >> 20);
        FW_PROFILE_MESSAGE(message.c_str(), message.size());
    }

    NodeRuntime::~NodeRuntime() {
        if (!_setup) {
            return;
        }

#ifdef _WIN32
        // First: the watcher waits on the loop's port, which closes with the loop.
        StopWatching();
#endif
        LeaveSchedule();
        UnregisterCallbackScope(_isolate);
        RuntimesByIsolate().Erase(_isolate);
        UnregisterIsolate(_isolate);
        {
            const v8::Locker locker(_isolate);
            _scopeResource.Reset();
        }

        // CommonEnvironmentSetup's teardown runs the loop until the platform lets go of the isolate, which takes at
        // least one run, and that run frees this handle. Left open, it would keep that run waiting and the loop from
        // closing.
        uv_close(reinterpret_cast<uv_handle_t *>(_keepAlive), [](uv_handle_t *handle) {
            delete reinterpret_cast<uv_async_t *>(handle);
        });
        _keepAlive = nullptr;

        // Per embedtest.cc: stop with no V8 scope held, then let CommonEnvironmentSetup free the
        // environment (which stops its workers), dispose the isolate and close the loop.
        node::Stop(_env);
        // What runs as the environment is freed still reads the isolate's block: freed after the isolate.
        const std::unique_ptr<IsolateData> data = IsolateData::Detach(_isolate);
        _env                                    = nullptr;
        _isolate                                = nullptr;
        _setup.reset();
    }

    v8::Local<v8::Context> NodeRuntime::GetContext() const {
        return _setup->context();
    }

    void NodeRuntime::LimitHeap(size_t bytes, v8::NearHeapLimitCallback callback, void *data) {
        if (bytes != 0) {
            // Removing a callback is the one way V8 offers to set the limit of an isolate that exists already.
            _isolate->AddNearHeapLimitCallback(callback, data);
            _isolate->RemoveNearHeapLimitCallback(callback, bytes);
        }
        _isolate->AddNearHeapLimitCallback(callback, data);
    }

    RuntimeSample NodeRuntime::Sample() {
        RuntimeSample sample;
        sample.gcPauses  = _gcPauses;
        sample.gcPauseMs = _gcPauseMs;

        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        // Nothing runs in the isolate while it is held here, so no pause is in progress: a prologue whose epilogue
        // never came would otherwise leave the pairing stuck and the pauses uncounted from then on.
        _gcType = static_cast<v8::GCType>(0);
        v8::HeapStatistics heap;
        _isolate->GetHeapStatistics(&heap);
        sample.heapUsedBytes  = heap.used_heap_size();
        sample.heapTotalBytes = heap.total_heap_size();
        sample.heapLimitBytes = heap.heap_size_limit();
        sample.externalBytes  = heap.external_memory();
        return sample;
    }

    void NodeRuntime::Tick() {
        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        v8::HandleScope handleScope(_isolate);
        v8::Context::Scope contextScope(_setup->context());

        OnIsolateRunning(_isolate);

        // Cleared first: script that runs in this tick sets it again, so the runtime is ticked once more for what
        // that script queued where the loop does not show it, such as an unreferenced immediate.
        _entered = false;

        // Run what the calls since the last tick left queued
        DrainTaskQueues();

        // Run pending libuv events (non-blocking): timers, I/O callbacks and setImmediate
        {
            FW_PROFILE_SCOPE_N("Scripting::Loop");
            RunLoopOnce();
        }

        // Run this isolate's foreground platform tasks. Not DrainTasks(): it first waits for every background task in
        // the process, so with a runtime per resource each tick would block on all their GC and compile work.
        {
            FW_PROFILE_SCOPE_N("Scripting::PlatformTasks");
            _platform->FlushForegroundTasks(_isolate);
        }

        // Node's own callbacks and the platform's tasks drain on their way out; this catches what native code with no
        // scope of its own queued meanwhile, such as an addon settling a promise from a libuv callback
        DrainTaskQueues();
        ScheduleChanged();
    }

    void NodeRuntime::DrainTaskQueues() {
        // Declared first so the zone spans the drain, which runs as the scope below closes.
        FW_PROFILE_SCOPE_N("Scripting::TaskQueues");
        // A call that entered through raw V8, past the framework's entries, ran with no Node callback scope, so the
        // process.nextTick callbacks it queued wait for one to close; a microtask checkpoint alone never runs them.
        // Closing this empty scope runs the nextTick queue, the microtasks and pending unhandled rejections.
        node::CallbackScope scope(_env, &_scopeResource, {0, 0});
    }

    void NodeRuntime::OpenScope(void *storage) {
        new (storage) node::CallbackScope(_env, &_scopeResource, {0, 0});
    }

    void NodeRuntime::CloseScope(void *storage) {
        static_cast<node::CallbackScope *>(storage)->~CallbackScope();
        // The microtasks the scope ran as it closed are script V8 reports no completed call for.
        ScheduleChanged();
    }

    void NodeRuntime::RunLoop() {
        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        v8::HandleScope handleScope(_isolate);
        v8::Context::Scope contextScope(_setup->context());
        OnIsolateRunning(_isolate);
        RunLoopOnce();
    }

    void NodeRuntime::RunLoopOnce() {
#ifdef _WIN32
        // Taken before the run: a completion that arrives during it is the watcher's to report next.
        const bool signaled = _signaled.exchange(false, std::memory_order_acq_rel);
        if (signaled) {
            std::lock_guard lock(_schedule->_signaledMutex);
            std::erase(_schedule->_signaled, this);
        }
#endif
        uv_run(_setup->event_loop(), UV_RUN_NOWAIT);
        ScheduleChanged();
#ifdef _WIN32
        if (signaled) {
            ReleaseSemaphore(_resume, 1, nullptr);
        }
#endif
    }

    void NodeRuntime::OnCallCompleted(v8::Isolate *isolate) {
        // The runtime of the isolate this thread is inside, which nobody frees meanwhile.
        if (NodeRuntime *runtime = RuntimesByIsolate().Find(isolate)) {
            runtime->_entered = true;
            runtime->ScheduleChanged();
        }
    }

    void NodeRuntime::Wake() {
        uv_async_send(_keepAlive);
    }

    int NodeRuntime::GetBackendFd() const {
        return uv_backend_fd(_setup->event_loop());
    }

    std::chrono::steady_clock::time_point NodeRuntime::DueAt() {
        if (_dueAtStale) {
            uv_loop_t *loop = _setup->event_loop();
            // Counted on the loop's own clock, which uv_run reads to decide which timers are due.
            uv_update_time(loop);
            const int ms = uv_backend_timeout(loop);
            if (ms < 0) {
                _dueAt = std::chrono::steady_clock::time_point::max();
            }
            else if (ms == 0) {
                // Not the time of asking: the caller's own reading of the clock is older, and would find this still to
                // come.
                _dueAt = std::chrono::steady_clock::time_point::min();
            }
            else {
                _dueAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            }
            _dueAtStale = false;
        }
        return _dueAt;
    }

    void NodeRuntime::ScheduleChanged() {
        _dueAtStale = true;
        if (_schedule != nullptr && !_changeListed) {
            _changeListed = true;
            _schedule->_changed.push_back(this);
        }
    }

    void NodeRuntime::JoinSchedule(RuntimeSchedule &schedule) {
        if (_schedule != nullptr) {
            return;
        }
        _schedule = &schedule;
        schedule._runtimes.push_back(this);
        schedule._dueAt.push_back(RuntimeSchedule::Clock::time_point::min());
        ScheduleChanged();
#ifdef _WIN32
        StartWatching();
#endif
    }

    void NodeRuntime::LeaveSchedule() {
        if (_schedule == nullptr) {
            return;
        }
        const auto index = std::find(_schedule->_runtimes.begin(), _schedule->_runtimes.end(), this) - _schedule->_runtimes.begin();
        _schedule->_runtimes.erase(_schedule->_runtimes.begin() + index);
        _schedule->_dueAt.erase(_schedule->_dueAt.begin() + index);
        std::erase(_schedule->_changed, this);
#ifdef _WIN32
        {
            std::lock_guard lock(_schedule->_signaledMutex);
            std::erase(_schedule->_signaled, this);
        }
#endif
        _schedule = nullptr;
    }

    RuntimeSchedule::RuntimeSchedule() {
#ifdef _WIN32
        _wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#endif
    }

    RuntimeSchedule::~RuntimeSchedule() {
#ifdef _WIN32
        CloseHandle(_wake);
#endif
    }

    RuntimeSchedule::Clock::time_point RuntimeSchedule::Collect(Clock::time_point now, std::vector<NodeRuntime *> &ready) {
        for (NodeRuntime *runtime : _changed) {
            runtime->_changeListed                                                             = false;
            _dueAt[std::find(_runtimes.begin(), _runtimes.end(), runtime) - _runtimes.begin()] = runtime->DueAt();
        }
        _changed.clear();

        auto next = Clock::time_point::max();
        for (size_t i = 0; i < _dueAt.size(); ++i) {
            if (_dueAt[i] <= now) {
                ready.push_back(_runtimes[i]);
            }
            else {
                next = std::min(next, _dueAt[i]);
            }
        }
#ifdef _WIN32
        std::lock_guard lock(_signaledMutex);
        for (NodeRuntime *runtime : _signaled) {
            if (!std::ranges::contains(ready, runtime)) {
                ready.push_back(runtime);
            }
        }
#endif
        return next;
    }

#ifdef _WIN32
    void NodeRuntime::StartWatching() {
        _resume     = CreateSemaphoreW(nullptr, 0, 1, nullptr);
        HANDLE port = _setup->event_loop()->iocp;
        HANDLE wake = _schedule->_wake;
        _watcher    = std::thread([this, port, wake] {
            SetThreadDescription(GetCurrentThread(), L"Scripting loop watcher");
            for (;;) {
                DWORD bytes            = 0;
                ULONG_PTR key          = 0;
                OVERLAPPED *overlapped = nullptr;
                const BOOL dequeued    = GetQueuedCompletionStatus(port, &bytes, &key, &overlapped, INFINITE);
                if (overlapped == nullptr) {
                    // An empty packet (StopWatching's, or a wake-up libuv ignores too), or the port itself failed.
                    if (_stopWatching.load(std::memory_order_acquire) || !dequeued) {
                        return;
                    }
                    continue;
                }
                // libuv reads a completion's status and size from its OVERLAPPED, so the packet given back is the one
                // the loop would have taken.
                PostQueuedCompletionStatus(port, bytes, key, overlapped);
                if (_stopWatching.load(std::memory_order_acquire)) {
                    return;
                }
                {
                    std::lock_guard lock(_schedule->_signaledMutex);
                    _schedule->_signaled.push_back(this);
                }
                _signaled.store(true, std::memory_order_release);
                // Signalling and parking in one step leaves this thread waiting by the time the loop runs. A port admits
                // one running thread at a time (libuv creates it so), and a watcher still running at that moment would
                // keep the loop's own dequeue from seeing the packet (electron/electron#14319).
                SignalObjectAndWait(wake, _resume, INFINITE, FALSE);
                if (_stopWatching.load(std::memory_order_acquire)) {
                    return;
                }
            }
        });
    }

    void NodeRuntime::StopWatching() {
        if (!_watcher.joinable()) {
            return;
        }
        _stopWatching.store(true, std::memory_order_release);
        PostQueuedCompletionStatus(_setup->event_loop()->iocp, 0, 0, nullptr);
        ReleaseSemaphore(_resume, 1, nullptr);
        _watcher.join();
        CloseHandle(_resume);
        _resume = nullptr;
    }
#endif

} // namespace Framework::Scripting
