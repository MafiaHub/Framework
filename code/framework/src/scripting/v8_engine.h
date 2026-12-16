/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// CRITICAL: Include <cerrno> BEFORE V8 headers on Windows.
// V8 headers include Windows SDK headers that can interfere with
// errno definitions (EINVAL, ERANGE, etc.) needed by <string> and others.
#include <cerrno>

#include "engine.h"

#include <libplatform/libplatform.h>
#include <v8.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Framework::Scripting {

    /**
     * Configuration options for V8Engine.
     */
    struct V8EngineOptions {
        /**
         * Process name shown in V8 (argv[0]).
         */
        std::string processName = "mafiahub-client";

        /**
         * Optional root directory for require() path sandboxing.
         * If set, require() cannot resolve paths outside this directory.
         */
        std::string moduleRootPath;

        /**
         * How long one entry into script may run before it is stopped and its resource reported
         * as failed. Script runs on the game thread: past this the game is frozen. 0 never stops it.
         */
        int scriptTimeBudgetMs = 5000;

        /**
         * Upper bound of the script heap, in MiB. A script that reaches it is stopped and its
         * resource reported as failed, where V8 on its own would end the process. 0 leaves V8's
         * default bound.
         */
        size_t maxHeapSizeMb = 1024;

        /**
         * Run script in V8's interpreter only: no compiler writes executable memory, and
         * WebAssembly is not offered. Slower, and the larger part of V8's attack surface is gone.
         * Process-wide, taken from the first engine that is initialized.
         */
        bool jitless = true;
    };

    /**
     * Standalone V8 engine for client-side scripting.
     * Uses V8 directly without Node.js runtime — no fs, net, child_process,
     * or any other Node.js APIs are available at the binary level.
     *
     * Provides:
     * - CommonJS require() for local .js files
     * - setTimeout / setInterval / clearTimeout / clearInterval
     * - queueMicrotask
     * - globalThis.Framework object for SDK bindings
     */
    class V8Engine final: public Engine {
      public:
        explicit V8Engine(const V8EngineOptions &options = {});
        ~V8Engine() override;

        [[nodiscard]] ScriptingError Init() override;
        void Shutdown() override;
        bool ExecuteFile(std::string_view filepath) override;

        /**
         * Process pending timers and microtasks.
         * Call this from game loop to process async operations.
         */
        void Tick() override;

        v8::Isolate *GetIsolate() const override;
        v8::Local<v8::Context> GetContext() const override;

        /**
         * Update the module root path for require() sandboxing.
         * Call this when the resource cache path changes.
         */
        void SetModuleRootPath(const std::string &path);

        /**
         * Where the global require() resolves from: the module root, or the working directory
         * when none is set.
         */
        std::string GetDefaultRequireDirectory() const;

        /**
         * Clear cached modules and loader callback data.
         * Call this after stopping resources to avoid stale modules on reconnect.
         */
        void ClearModuleCache();

        /**
         * Replace the current V8 context without recreating the isolate.
         */
        [[nodiscard]] bool ResetContext();

        // Evict cached modules under rootPath.
        void EvictModulesUnderPath(const std::string &rootPath) override;

        // Cancel all timers created by the named resource.
        void ClearResourceTimers(const std::string &resourceName) override;

        // Module loader internals (used by require callback)
        v8::MaybeLocal<v8::Value> LoadModule(std::string_view requestedPath, std::string_view referencingDir);
        std::string ResolveModulePath(std::string_view requested, std::string_view fromDir);

        // Timer entry (public for anonymous-namespace callbacks)
        struct TimerEntry {
            uint32_t id = 0;
            v8::Global<v8::Function> callback;
            std::vector<v8::Global<v8::Value>> args;
            std::chrono::steady_clock::time_point fireTime;
            int intervalMs = 0; // 0 = setTimeout, >0 = setInterval
            bool cancelled = false;
            std::string ownerResource; // resource that created the timer, for cleanup on stop
        };

        static constexpr uint32_t kMaxTimers = 10000;

        uint32_t AddTimer(std::unique_ptr<TimerEntry> entry);
        void CancelTimer(uint32_t id);

        // Queue failures while JS is executing; dispatch after it unwinds.
        void OnPromiseReject(v8::PromiseRejectMessage message);
        static V8Engine *FromContext(v8::Local<v8::Context> context);

        v8::Local<v8::Private> PromiseOwnerKey() const {
            return _promiseOwnerKey.Get(_isolate);
        }
        v8::Local<v8::Private> PromiseGenerationKey() const {
            return _promiseGenerationKey.Get(_isolate);
        }

        uint32_t GetResourceGeneration(const std::string &resource) const {
            auto found = _resourceGenerations.find(resource);
            return found == _resourceGenerations.end() ? 0 : found->second;
        }

        // Data struct for V8 callbacks (public for anonymous-namespace callbacks)
        struct TimerCallbackData {
            V8Engine *engine;
            bool isInterval;
        };

      private:
        bool InitializePlatform();
        bool CreateIsolateAndContext();
        void InstallGlobals();
        void InstallTimerFunctions();
        void InstallRequireFunction();
        void ProcessTimers();

        struct RuntimeError {
            std::string resource;
            std::string message;
            v8::Global<v8::Promise> promise;
            uint32_t generation = 0;
        };
        std::vector<RuntimeError> _runtimeErrors;
        std::map<std::string, uint32_t> _resourceGenerations;
        void DispatchRuntimeErrors();

        // Stopping script that does not come back (V8EngineOptions::scriptTimeBudgetMs) or that
        // fills the heap (maxHeapSizeMb). Both end in an interrupt on the script thread, which
        // names the resource from the stack and terminates execution; the resource is then reported
        // through _runtimeErrors like any other failure.
        enum class StopCause : int {
            None,
            Time,
            Heap
        };
        void StartWatchdog();
        void StopWatchdog();
        void WatchdogLoop();
        // Marks the start and the end of one entry into script. V8 calls them around every call
        // the host makes; Tick does so around the microtasks it runs itself.
        void ArmBudget();
        void DisarmBudget();
        static V8Engine *FromIsolate(v8::Isolate *isolate);
        static void OnBeforeCallEntered(v8::Isolate *isolate);
        static void OnCallCompleted(v8::Isolate *isolate);
        static void OnStopInterrupt(v8::Isolate *isolate, void *data);
        static size_t OnNearHeapLimit(void *data, size_t currentLimit, size_t initialLimit);

        std::thread _watchdog;
        std::mutex _watchdogMutex;
        std::condition_variable _watchdogWake;
        bool _watchdogStop = false;
        // When the current entry began, 0 outside script; which entry it is.
        std::atomic<int64_t> _enteredAtMs {0};
        std::atomic<uint64_t> _entrySequence {0};
        // One interrupt at a time, for this cause and (for Time) this entry.
        std::atomic<bool> _stopRequested {false};
        std::atomic<StopCause> _stopCause {StopCause::None};
        std::atomic<uint64_t> _stopForEntry {0};
        // Script thread only: execution was terminated and is unwinding.
        bool _stopping = false;
        std::string _stoppingOwner;
        StopCause _stoppingCause = StopCause::None;

        V8EngineOptions _options;

        static std::unique_ptr<v8::Platform> _platform;
        static bool _platformInitialized;

        v8::Isolate *_isolate = nullptr;
        v8::Isolate::CreateParams _createParams;
        v8::Global<v8::Context> _context;

        // Created once: Private::ForApi looks a key up by name each time it is called, and the
        // promise hook runs for every promise.
        v8::Eternal<v8::Private> _promiseOwnerKey;
        v8::Eternal<v8::Private> _promiseGenerationKey;

        // Timer queue
        std::vector<std::unique_ptr<TimerEntry>> _timers;
        uint32_t _nextTimerId = 1;

        // Timer callback data (owned, lifetime matches engine)
        TimerCallbackData _setTimeoutData;
        TimerCallbackData _setIntervalData;

        // Module cache (keyed by resolved absolute path)
        std::map<std::string, v8::Global<v8::Value>> _moduleCache;
    };

} // namespace Framework::Scripting
