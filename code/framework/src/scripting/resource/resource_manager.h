/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../builtins/events.h"
#include "../engine.h"
#include "resource.h"

#include <logging/logger.h>
#include <utils/result.h>

#include <function2/function2.hpp>

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Forward declaration for V8
namespace v8 {
    class Isolate;
}

namespace Framework::Scripting {

    /**
     * Configuration for the ResourceManager.
     */
    struct ResourceManagerConfig {
        // Path to the resources directory
        std::string resourcesPath = "resources";

        // Whether this is a client-side manager
        bool isClient = false;

        // Whether to cascade stop dependents when a resource stops
        bool cascadeStopDependents = true;

        // Whether to warn (instead of error) when a dependency is missing
        bool warnOnMissingDependency = false;

        // Dev mode: poll resource files and auto-reload on change (off in prod).
        bool devMode = false;

        // Minimum interval between file-change polls, in milliseconds.
        int fileWatchIntervalMs = 1000;

        // Maximum time lifecycle handlers may delay the corresponding transition. Start rejection
        // or timeout fails startup; stop rejection or timeout logs and then forces cleanup.
        int resourceStartTimeoutMs = 30'000;
        int resourceStopTimeoutMs  = 10'000;
    };

    /**
     * Result of a resource operation.
     * Value: list of affected resource names.  Error: description string (empty on success).
     */
    using ResourceOperationResult = Utils::Result<std::vector<std::string>, std::string>;

    /**
     * Callback types for resource events.
     */
    using ResourceEventCallback = fu2::function<void(const std::string &resourceName) const>;
    using ResourceErrorCallback = fu2::function<void(const std::string &resourceName, const std::string &error) const>;
    using ResourceStateCallback = fu2::function<void(const std::string &resourceName, ResourceState oldState, ResourceState newState) const>;

    /**
     * Central manager for JavaScript resources.
     *
     * Responsibilities:
     * - Discovery: Scan directories for valid package.json files
     * - Dependency Resolution: Build and maintain dependency graph
     * - Lifecycle Management: Load, start, stop, and unload resources
     * - Registry: Track all discovered and running resources
     */
    class ResourceManager final {
      public:
        explicit ResourceManager(Engine *jsEngine, const ResourceManagerConfig &config = {});
        ~ResourceManager();

        // Non-copyable
        ResourceManager(const ResourceManager &)            = delete;
        ResourceManager &operator=(const ResourceManager &) = delete;

        // Configuration
        const ResourceManagerConfig &GetConfig() const;
        void SetConfig(const ResourceManagerConfig &config);

        // Discovery

        /**
         * Scan the resources directory and discover all valid resources.
         * This populates the registry but doesn't start any resources.
         * @return Number of resources discovered
         */
        size_t DiscoverResources();

        /**
         * Discover a single resource from a directory path.
         * @param path Path to the resource directory
         * @return True if a valid resource was discovered
         */
        bool DiscoverResource(const std::string &path);

        // Lifecycle Management

        /**
         * Start all discovered resources in dependency order.
         * @return Ok with the list of started resources. If any resource failed, an error naming
         *         them — the value still carries whatever did start.
         */
        ResourceOperationResult StartAll();

        /**
         * Stop all running resources in reverse dependency order.
         * @return Result with list of stopped resources
         */
        ResourceOperationResult StopAll();

        /**
         * Clear all per-session resource state.
         */
        void Reset();

        /**
         * Start a specific resource and its dependencies.
         * @param name Resource name
         * @return Result indicating success or failure
         */
        ResourceOperationResult StartResource(std::string_view name);

        /**
         * Stop a specific resource.
         * May cascade to dependents based on configuration.
         * @param name Resource name
         * @return Result with list of stopped resources
         */
        ResourceOperationResult StopResource(std::string_view name);

        /**
         * Restart a specific resource.
         * @param name Resource name
         * @return Result indicating success or failure
         */
        ResourceOperationResult RestartResource(std::string_view name);

        /**
         * Reload a resource from disk (hot-reload).
         * @param name Resource name
         * @return Result indicating success or failure
         */
        ResourceOperationResult ReloadResource(std::string_view name);

        /**
         * Re-parse a resource's package.json from disk and, if it was running,
         * restart it (evicting its cached modules first). Picks up both code
         * and manifest edits. Resources stopped beforehand stay stopped.
         * Backs the `refresh` console command.
         * @param name Resource name
         * @return Result with the list of affected resources
         */
        ResourceOperationResult RefreshResource(std::string_view name);

        /**
         * Re-scan the resources directory, re-parse every known resource, and
         * restart exactly those that were running. Newly discovered resources
         * are registered but left stopped. Backs the `refreshall` command.
         * @return Result with the list of affected resources
         */
        ResourceOperationResult RefreshAll();

        /**
         * Re-scan the resources directory for newly-added resources and rebuild
         * the dependency graph, without starting or restarting anything (the
         * FiveM-style `refresh`). New resources are left stopped.
         * @return Names of resources newly discovered
         */
        std::vector<std::string> Rescan();

        // Registry Queries

        /**
         * Get all discovered resource names.
         */
        std::vector<std::string> GetAllResourceNames() const;

        /**
         * Get all currently running resource names.
         */
        std::vector<std::string> GetRunningResourceNames() const;

        /**
         * Get the load order for all resources.
         */
        std::vector<std::string> GetLoadOrder() const;

        /**
         * Check if a resource exists (discovered).
         */
        bool HasResource(std::string_view name) const;

        /**
         * Check if a resource is currently running.
         */
        bool IsResourceRunning(std::string_view name) const;

        /**
         * Get the state of a resource.
         */
        ResourceState GetResourceState(std::string_view name) const;

        /**
         * Get a resource by name (const access).
         * @return Pointer to resource, or nullptr if not found
         */
        const Resource *GetResource(std::string_view name) const;

        // Dependency Queries

        /**
         * Get resources that directly depend on the given resource.
         */
        std::set<std::string> GetDependents(std::string_view name) const;

        /**
         * Get resources that the given resource directly depends on.
         */
        std::set<std::string> GetDependencies(std::string_view name) const;

        // Event Callbacks

        /**
         * Add a resource lifecycle listener. Every listener runs, in registration order.
         *
         * More than one thing has per-resource state to drop: the integration owns some of it and a game
         * project built on top owns the rest, so these append rather than replace. Registration is for the
         * life of the manager; there is no remove, because nothing has needed one.
         */
        void AddOnResourceStarted(ResourceEventCallback callback);
        void AddOnResourceStopped(ResourceEventCallback callback);
        void AddOnResourceError(ResourceErrorCallback callback);
        void AddOnResourceStateChanged(ResourceStateCallback callback);
        // Every error of a resource's scripts: a failed start, a runtime error, a handler that threw or rejected. Most
        // leave the resource running, which AddOnResourceError does not hear of. Called on the thread scripts run on.
        void AddOnScriptError(ResourceErrorCallback callback);

        // JS Engine Access

        /**
         * Get the JavaScript engine used by this manager.
         */
        Engine *GetJSEngine() const;

        /**
         * Calls and values between resources' runtimes, or null when every resource shares one.
         */
        FunctionReferences *GetFunctionReferences() const;
        Engine *GetEngine() const {
            return _jsEngine;
        }

        /**
         * Get the Events instance owned by this manager.
         */
        Builtins::Events &GetEvents();

        // Current Resource Context

        /**
         * Set the currently executing resource name.
         * @param name Resource name, or empty string to clear
         */
        void SetCurrentResourceContext(const std::string &name);

        /**
         * Get the currently executing resource name.
         * @return Current resource name, or empty string if none
         */
        std::string GetCurrentResourceContext() const;

        /**
         * Get resource name from V8 call stack by examining file paths.
         * Used as fallback when async ES modules are loading.
         * @param isolate V8 isolate to get stack trace from
         * @return Resource name extracted from stack, or empty string
         */
        std::string GetResourceContextFromStack(v8::Isolate *isolate) const;

        // The resource a runtime of its own was created for; empty for a shared runtime or no isolate.
        std::string ResourceOfIsolate(v8::Isolate *isolate) const;

        /**
         * Extract resource name from a script file path.
         * Matches the path against the configured resources directory.
         * @param scriptPath Absolute path to a script file
         * @return Resource name, or empty string if not in resources directory
         */
        std::string GetResourceNameFromScriptPath(const std::string &scriptPath) const;

        /**
         * Get resource name from a V8 function's script origin.
         * Uses the function's definition location (immune to async boundaries).
         * @param isolate V8 isolate
         * @param fn V8 function to inspect
         * @return Resource name, or empty string if not determinable
         */
        std::string GetResourceNameFromFunction(v8::Isolate *isolate, v8::Local<v8::Function> fn) const;

        /**
         * The resource a callback belongs to, by the three tiers in order: the handler's own script
         * origin (async-safe), the context set during synchronous loading, then the call stack.
         * Empty when none of them can name one.
         */
        std::string ResolveResourceContext(v8::Isolate *isolate, v8::Local<v8::Function> handler = {}) const;

        /**
         * Get the currently executing resource.
         * @return Pointer to current resource, or nullptr if none
         */
        Resource *GetCurrentResource();

        /**
         * Get the currently executing resource with stack fallback.
         * Uses V8 stack trace to determine resource when context isn't set.
         * @param isolate V8 isolate for stack trace
         * @return Pointer to current resource, or nullptr if none
         */
        Resource *GetCurrentResourceWithStackFallback(v8::Isolate *isolate);

        /**
         * A resource's runtime is about to be disposed (its isolate is still alive): drop every handle the scripting
         * builtins hold in it. Called by an engine that gives resources runtimes of their own.
         */
        void OnRuntimeDisposing(v8::Isolate *isolate);

        // Wired to ReplicationManager::SetOnEntityCreated/Destroyed.
        void OnEntityCreated(uint64_t networkId);
        void OnEntityDestroyed(uint64_t networkId);

        // Statistics

        /**
         * Get the number of discovered resources.
         */
        size_t GetResourceCount() const;

        /**
         * Get the number of running resources.
         */
        size_t GetRunningResourceCount() const;

        // Logs an error a resource's script raised and tells the AddOnScriptError listeners. A null manager only logs.
        static void ReportScriptError(const ResourceManager *manager, const std::string &resourceName, const std::string &error);

        /**
         * Handle a runtime error in a resource, by its manifest's errorBehavior: "stop" and "restart" stop it the way
         * StopResource does, dependents first ("restart" brings them back with it); "continue" only logs it. An error
         * for a resource that is not running, or already stopping, is only logged.
         * @param resourceName Name of the resource that encountered the error
         * @param error Error message
         * @param runtimeEnded The engine ended the runtime, at a limit, and reported the error: "continue" stops it too
         */
        void HandleResourceRuntimeError(const std::string &resourceName, const std::string &error, bool runtimeEnded = false);

        /**
         * Schedule an auto-restart for a resource.
         * @param resourceName Name of the resource to restart
         * @return True if restart was scheduled
         */
        bool ScheduleAutoRestart(const std::string &resourceName);

        /**
         * Forget the auto-restart a resource is waiting for, if any.
         * @param name Name of the resource
         */
        void CancelScheduledRestart(std::string_view name);

        /**
         * Process scheduled restart tasks.
         */
        void ProcessScheduledRestarts();

        // Dev mode: poll running resources for file changes and hot-reload
        // them. No-op unless devMode. Call from the scripting update tick.
        void ProcessFileWatch();

      private:
        // Starts again what a stop took down. Fails when the resource it was all stopped for does not start; one of the
        // others that does not is logged.
        ResourceOperationResult StartStopped(const std::vector<std::string> &names, std::string_view restarted);

        // Internal resource access (mutable)
        Resource *GetResourceMutable(std::string_view name);

        // Call resource onResourceStop lifecycle function
        bool CallResourceStop(std::string_view resourceName);

        // Removes runtime-owned handlers, requests, timers, and exports. Lifecycle handlers must
        // settle (or time out) before this is called.
        void CleanupResourceRuntime(Resource &resource, std::string_view resourceName);

        // Tears down a resource that failed before its start finished and tells its owners as a clean stop does:
        // web views, key binds and the client half of a resource are released from those callbacks.
        void RetireFailedResource(Resource &resource, const std::string &resourceName);
        // The same notification for a start that failed after its runtime was already torn down.
        // An error callback may have recovered or replaced the resource in between; then there is
        // nothing stopped to announce.
        void NotifyStoppedIfStillFailed(const Resource *failed, const std::string &resourceName);

        // Stops the running resources that depend on `name`, when stops cascade; returns every resource it stopped.
        std::vector<std::string> StopDependents(std::string_view name);

        // Emits resourceStop for `name`, waits for its handlers to settle or time out, then cleans up its runtime.
        void ShutDownRuntime(Resource &resource, std::string_view name);

        // The dependents an error stop of `name` took down start again when it next starts, however it is started.
        void AwaitRestart(const std::string &name, std::vector<std::string> dependents);
        void StartDependentsAwaiting(std::string_view name);
        // It is not coming back: its dependents stay stopped.
        void DropAwaitingRestart(const std::string &name);

        bool IsRestartScheduled(std::string_view name) const;

        // Build dependency graph from discovered resources
        void BuildDependencyGraph();

        // Scan the resources directory for resources not already registered and
        // register them. Returns the names added. Used by RefreshAll.
        std::vector<std::string> RescanResources();

        // Validate all dependencies can be satisfied
        bool ValidateDependencies(std::string &outError) const;

        // Execute entry point script for a resource
        bool ExecuteResourceScript(Resource &resource, std::string &outError);

        // Fire resource lifecycle events
        void FireOnResourceStarted(const std::string &name);
        void FireOnResourceStopped(const std::string &name);
        void FireOnResourceError(const std::string &name, const std::string &error);
        void FireOnResourceStateChanged(const std::string &name, ResourceState oldState, ResourceState newState);
        void FireOnScriptError(const std::string &name, const std::string &error) const;

        // Compute topological sort for load order
        std::vector<std::string> ComputeLoadOrder() const;

        // Manifest lookup for optionality; the graph only carries names, not the flag.
        bool IsDependencyOptional(std::string_view name, std::string_view depName) const;
        bool IsDependencyOptionalUnlocked(std::string_view name, std::string_view depName) const;

        // True if the dependency graph has a cycle (can't fully topo-sort).
        bool HasDependencyCycle() const;

        // Names on the current StartResource call chain. A dependency that leads back to one of
        // them is a cycle: a resource only becomes Loading after its dependencies have started, so
        // its state cannot stop the recursion.
        std::vector<std::string> _startChain;

        // Resources whose error stop is stopping their dependents. They still run, so a second error from one must not
        // start a stop of its own: it is only logged.
        std::set<std::string, std::less<>> _errorStops;

        // Per resource stopped by its own error, the dependents that went down with it. See AwaitRestart.
        std::map<std::string, std::vector<std::string>, std::less<>> _dependentsAwaitingRestart;

        // Configuration
        ResourceManagerConfig _config;

        // JS engine (not owned)
        Engine *_jsEngine = nullptr;

        // Resource registry
        std::map<std::string, std::unique_ptr<Resource>, std::less<>> _resources;
        mutable std::mutex _resourcesMutex;

        // Which resource a script belongs to, by V8 script id, including "none" (empty). A script's
        // id never changes or gets reused within an isolate, and resolving a path costs string and
        // path work that a promise hook would otherwise repeat for every promise. Only consulted
        // for a runtime every resource shares; cleared whenever the set of resources changes.
        mutable std::unordered_map<int, std::string> _scriptOwners;

        // Dependency graph: resource -> set of dependencies
        std::map<std::string, std::set<std::string, std::less<>>, std::less<>> _dependencies;
        // Reverse dependency graph: resource -> set of dependents
        std::map<std::string, std::set<std::string, std::less<>>, std::less<>> _dependents;
        mutable std::mutex _graphMutex;

        // Event callbacks
        std::vector<ResourceEventCallback> _onResourceStarted;
        std::vector<ResourceEventCallback> _onResourceStopped;
        std::vector<ResourceErrorCallback> _onResourceError;
        std::vector<ResourceStateCallback> _onResourceStateChanged;
        std::vector<ResourceErrorCallback> _onScriptError;

        // Current resource context
        std::string _currentResourceContext;
        mutable std::mutex _contextMutex;

        // Scheduled restarts
        struct ScheduledRestart {
            std::string resourceName;
            std::chrono::steady_clock::time_point scheduledTime;
        };
        std::vector<ScheduledRestart> _scheduledRestarts;
        mutable std::mutex _scheduledRestartsMutex;

        // Dev-mode file watcher: resource name -> newest file mtime seen.
        std::map<std::string, int64_t> _watchSnapshots;
        std::chrono::steady_clock::time_point _lastFileWatchPoll {};

        // Events instance owned by this manager
        Builtins::Events _events;
    };

} // namespace Framework::Scripting
