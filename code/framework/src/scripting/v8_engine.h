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

#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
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
            uint64_t sequence = 0;     // creation order, set by AddTimer
        };

        static constexpr uint32_t kMaxTimers = 10000;

        uint32_t AddTimer(std::unique_ptr<TimerEntry> entry);
        void CancelTimer(uint32_t id);

        // How many timers the last pass looked at to find the due ones.
        size_t GetLastTimerVisits() const {
            return _lastTimerVisits;
        }

        // Queue failures while JS is executing; dispatch after it unwinds.
        void OnPromiseReject(v8::PromiseRejectMessage message);
        static V8Engine *FromContext(v8::Local<v8::Context> context);
        // Where an engine's context points back to it (v8::Context::SetAlignedPointerInEmbedderData). Index 0 is
        // the inspector's; a mod that keeps something in a client context takes another.
        static constexpr int kContextEngineIndex = 1;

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
        void RetireTimer(TimerEntry &timer);

        struct RuntimeError {
            std::string resource;
            std::string message;
            v8::Global<v8::Promise> promise;
            uint32_t generation = 0;
        };
        std::vector<RuntimeError> _runtimeErrors;
        std::map<std::string, uint32_t> _resourceGenerations;
        void DispatchRuntimeErrors();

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

        // Timers by id. A cancelled or fired one stays, and counts towards kMaxTimers, until the end of the
        // next pass.
        std::unordered_map<uint32_t, std::unique_ptr<TimerEntry>> _timers;
        // The ones still to fire, soonest first: fire time, creation sequence, id.
        std::set<std::tuple<std::chrono::steady_clock::time_point, uint64_t, uint32_t>> _pendingTimers;
        // The cancelled and the fired, which the end of the next pass takes out of _timers.
        std::vector<uint32_t> _retiredTimers;
        uint32_t _nextTimerId       = 1;
        uint64_t _nextTimerSequence = 0;
        size_t _lastTimerVisits     = 0;

        // Timer callback data (owned, lifetime matches engine)
        TimerCallbackData _setTimeoutData;
        TimerCallbackData _setIntervalData;

        // Module cache (keyed by resolved absolute path)
        std::map<std::string, v8::Global<v8::Value>> _moduleCache;
    };

} // namespace Framework::Scripting
