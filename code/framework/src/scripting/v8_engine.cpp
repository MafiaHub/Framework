/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "v8_engine.h"
#include "builtins/builtins.h"
#include "builtins/messages.h"
#include "builtins/value_classes.h"
#include "builtins/wrapper_cache.h"
#include "engine_helpers.h"
#include "isolate_data.h"
#include "v8_engine_callbacks.h"

#include <logging/logger.h>
#include <utils/vfs.h>

#include <algorithm>
#include <cctype>
#include <filesystem>


namespace Framework::Scripting {

    std::unique_ptr<v8::Platform> V8Engine::_platform = nullptr;
    bool V8Engine::_platformInitialized               = false;

    V8Engine::V8Engine(const V8EngineOptions &options): _options(options) {}

    V8Engine::~V8Engine() {
        Shutdown();
    }

    ScriptingError V8Engine::Init() {
        _lastError.clear();

        if (_initialized) {
            return ScriptingError::SCRIPTING_NONE;
        }

        if (!InitializePlatform()) {
            return ScriptingError::SCRIPTING_PLATFORM_INIT_FAILED;
        }

        if (!CreateIsolateAndContext()) {
            return ScriptingError::SCRIPTING_ENGINE_INIT_FAILED;
        }

        if (_options.moduleRootPath.empty()) {
            Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("moduleRootPath is not set — require() can load any file on the filesystem");
        }

        _initialized = true;
        return ScriptingError::SCRIPTING_NONE;
    }

    void V8Engine::SetModuleRootPath(const std::string &path) {
        _options.moduleRootPath = path;
    }

    void V8Engine::ClearModuleCache() {
        // Must only be called after stopping resources.
        _moduleCache.clear();
    }

    bool V8Engine::ResetContext() {
        if (!_initialized || !_isolate) {
            _lastError = "Cannot reset an uninitialized V8 context";
            return false;
        }

        _lastError.clear();

        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        v8::HandleScope handleScope(_isolate);

        v8::Local<v8::Context> newContext = v8::Context::New(_isolate);
        if (newContext.IsEmpty()) {
            _lastError = "Failed to create replacement V8 context";
            return false;
        }
        newContext->AllowCodeGenerationFromStrings(false);

        v8::Local<v8::Context> oldContext = _context.Get(_isolate);
        if (!oldContext.IsEmpty()) {
            v8::Context::Scope oldContextScope(oldContext);
            _isolate->PerformMicrotaskCheckpoint();
        }

        Builtins::Messages::Shutdown();
        _runtimeErrors.clear();
        _resourceGenerations.clear();
        _timers.clear();
        _pendingTimers.clear();
        _retiredTimers.clear();
        _nextTimerId = 1;
        ClearModuleCache();
        // What was built in the old context goes with it: an entity's cached object, which on a client nothing else
        // tells from the one a new session wants, and the value classes New() would go on building from.
        Builtins::WrapperCache::UnregisterIsolate(_isolate);
        Builtins::ValueClasses::Uninstall(_isolate);

        _context.Reset(_isolate, newContext);
        v8::Context::Scope newContextScope(newContext);
        InstallGlobals();
        return true;
    }

    void V8Engine::EvictModulesUnderPath(const std::string &rootPath) {
        if (!_isolate) {
            return;
        }

        // Hold a Locker to dispose Global handles (engine runs in locking mode).
        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);

        std::string rootStr;
        if (Utils::Vfs::IsVirtualPath(rootPath)) {
            // Cache keys are the virtual paths, so canonicalising would never match them.
            rootStr = Utils::Vfs::NormalizeVirtual(rootPath);
        }
        else {
            std::error_code ec;
            std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(std::filesystem::path(rootPath), ec);
            rootStr                = (ec ? std::filesystem::path(rootPath) : canonicalRoot).string();
        }
        if (rootStr.empty()) {
            return;
        }

        auto insideRoot = [&](const std::string &path) {
            std::string p = path;
            std::string r = rootStr;
#ifdef _WIN32
            // Windows filesystems are case-insensitive; normalize both sides.
            std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
#endif
            if (p.size() < r.size() || p.compare(0, r.size(), r) != 0) {
                return false;
            }
            // Require a directory boundary so /res/a doesn't match /res/ab.
            if (p.size() > r.size()) {
                char next = p[r.size()];
                char sep  = static_cast<char>(std::filesystem::path::preferred_separator);
                if (next != sep && next != '/' && r.back() != sep) {
                    return false;
                }
            }
            return true;
        };

        for (auto it = _moduleCache.begin(); it != _moduleCache.end();) {
            if (insideRoot(it->first)) {
                it = _moduleCache.erase(it);
            }
            else {
                ++it;
            }
        }
    }

    void V8Engine::ClearResourceTimers(const std::string &resourceName) {
        if (resourceName.empty()) {
            return;
        }
        // The errors it still has waiting are of the run before, and will only be logged.
        ++_resourceGenerations[resourceName];
        for (auto &[id, timer] : _timers) {
            if (timer->ownerResource == resourceName) {
                RetireTimer(*timer);
            }
        }
    }

    void V8Engine::Shutdown() {
        if (!_initialized) {
            return;
        }

        {
            v8::Locker locker(_isolate);
            v8::Isolate::Scope isolateScope(_isolate);
            v8::HandleScope handleScope(_isolate);
            v8::Local<v8::Context> context = _context.Get(_isolate);
            v8::Context::Scope contextScope(context);

            Builtins::Messages::Shutdown();
        }

        // Clear all timer callbacks (prevent dangling references)
        _runtimeErrors.clear();
        _resourceGenerations.clear();
        _timers.clear();
        _pendingTimers.clear();
        _retiredTimers.clear();

        ClearModuleCache();

        // Reset the persistent context handle
        _context.Reset();

        // Drop cached builtin class wrappers before the isolate dies (avoids leak + stale reuse).
        Builtins::UnregisterAll(_isolate);

        // Dispose the isolate; its block is freed after it.
        const std::unique_ptr<IsolateData> data = IsolateData::Detach(_isolate);
        _compiledMark.Reset();
        _isolate->Dispose();
        _isolate = nullptr;
        _promiseOwnerKey      = {};
        _promiseGenerationKey = {};

        // Free the array buffer allocator (V8 docs: caller is responsible)
        delete _createParams.array_buffer_allocator;
        _createParams.array_buffer_allocator = nullptr;

        _initialized = false;
    }

    bool V8Engine::InitializePlatform() {
        if (_platformInitialized) {
            return true;
        }

        // Use V8's default platform (NOT Node.js MultiIsolatePlatform)
        _platform = v8::platform::NewDefaultPlatform();
        v8::V8::InitializePlatform(_platform.get());
        v8::V8::Initialize();

        _platformInitialized = true;
        return true;
    }

    bool V8Engine::CreateIsolateAndContext() {
        // Create isolate with default allocator
        _createParams.array_buffer_allocator = v8::ArrayBuffer::Allocator::NewDefaultAllocator();
        _isolate                             = v8::Isolate::New(_createParams);

        if (!_isolate) {
            _lastError = "Failed to create V8 isolate";
            delete _createParams.array_buffer_allocator;
            _createParams.array_buffer_allocator = nullptr;
            return false;
        }
        IsolateData::Attach(_isolate);

        // Install promise rejection callback
        _isolate->SetPromiseRejectCallback(V8EngineCallbacks::PromiseRejectCallback);

        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        v8::HandleScope handleScope(_isolate);

        // Before the hook, which reads them for every promise.
        _promiseOwnerKey.Set(_isolate, v8::Private::ForApi(_isolate, v8::String::NewFromUtf8Literal(_isolate, "Framework.promiseOwner")));
        _promiseGenerationKey.Set(_isolate, v8::Private::ForApi(_isolate, v8::String::NewFromUtf8Literal(_isolate, "Framework.promiseGeneration")));
        _isolate->SetPromiseHook(V8EngineCallbacks::PromiseHook);
        // One element: an array of none is the one V8 gives every script that has no options.
        _compiledMark.Reset(_isolate, v8::PrimitiveArray::New(_isolate, 1));

        // Create context
        v8::Local<v8::Context> context = v8::Context::New(_isolate);
        if (context.IsEmpty()) {
            _lastError = "Failed to create V8 context";
            const std::unique_ptr<IsolateData> data = IsolateData::Detach(_isolate);
            _compiledMark.Reset();
            _isolate->Dispose();
            _isolate = nullptr;
            _promiseOwnerKey      = {};
            _promiseGenerationKey = {};
            delete _createParams.array_buffer_allocator;
            _createParams.array_buffer_allocator = nullptr;
            return false;
        }

        v8::Context::Scope contextScope(context);

        // Block eval() and new Function('') for security
        context->AllowCodeGenerationFromStrings(false);

        // Persist the context
        _context.Reset(_isolate, context);

        // Install global APIs
        InstallGlobals();

        return true;
    }

    void V8Engine::InstallGlobals() {
        GetContext()->SetAlignedPointerInEmbedderData(kContextEngineIndex, this, v8::kEmbedderDataTypeTagDefault);
        v8::Local<v8::Context> context = _context.Get(_isolate);
        v8::Local<v8::Object> global   = context->Global();

        InstallTimerFunctions();
        InstallRequireFunction();

        // Install queueMicrotask
        v8::Local<v8::FunctionTemplate> queueMicrotaskTmpl = v8::FunctionTemplate::New(_isolate, V8EngineCallbacks::QueueMicrotaskCallback);
        global->Set(context, v8::String::NewFromUtf8Literal(_isolate, "queueMicrotask"), queueMicrotaskTmpl->GetFunction(context).ToLocalChecked()).Check();
    }

    void V8Engine::InstallTimerFunctions() {
        v8::Local<v8::Context> context = _context.Get(_isolate);
        v8::Local<v8::Object> global   = context->Global();

        // Use member structs — no heap allocation, lifetime matches engine
        _setTimeoutData                             = {this, false};
        _setIntervalData                            = {this, true};
        v8::Local<v8::External> setTimeoutExternal  = v8::External::New(_isolate, &_setTimeoutData);
        v8::Local<v8::External> setIntervalExternal = v8::External::New(_isolate, &_setIntervalData);

        v8::Local<v8::External> engineExternal = v8::External::New(_isolate, this);

        // setTimeout
        v8::Local<v8::FunctionTemplate> setTimeoutTmpl = v8::FunctionTemplate::New(_isolate, V8EngineCallbacks::SetTimerCallback, setTimeoutExternal);
        global->Set(context, v8::String::NewFromUtf8Literal(_isolate, "setTimeout"), setTimeoutTmpl->GetFunction(context).ToLocalChecked()).Check();

        // setInterval
        v8::Local<v8::FunctionTemplate> setIntervalTmpl = v8::FunctionTemplate::New(_isolate, V8EngineCallbacks::SetTimerCallback, setIntervalExternal);
        global->Set(context, v8::String::NewFromUtf8Literal(_isolate, "setInterval"), setIntervalTmpl->GetFunction(context).ToLocalChecked()).Check();

        // clearTimeout / clearInterval (same implementation)
        v8::Local<v8::FunctionTemplate> clearTimerTmpl = v8::FunctionTemplate::New(_isolate, V8EngineCallbacks::ClearTimerCallback, engineExternal);
        v8::Local<v8::Function> clearTimerFn           = clearTimerTmpl->GetFunction(context).ToLocalChecked();

        global->Set(context, v8::String::NewFromUtf8Literal(_isolate, "clearTimeout"), clearTimerFn).Check();
        global->Set(context, v8::String::NewFromUtf8Literal(_isolate, "clearInterval"), clearTimerFn).Check();
    }

    void V8Engine::InstallRequireFunction() {
        v8::Local<v8::Context> context = _context.Get(_isolate);
        v8::Local<v8::Object> global   = context->Global();

        // Default require uses cwd as the reference directory
        const std::string cwd                       = std::filesystem::current_path().string();
        v8::Local<v8::String> requireDir            = v8::String::NewFromUtf8(_isolate, cwd.c_str(), v8::NewStringType::kNormal, static_cast<int>(cwd.size())).ToLocalChecked();
        v8::Local<v8::FunctionTemplate> requireTmpl = v8::FunctionTemplate::New(_isolate, V8EngineCallbacks::RequireCallback, requireDir);
        global->Set(context, v8::String::NewFromUtf8Literal(_isolate, "require"), requireTmpl->GetFunction(context).ToLocalChecked()).Check();
    }

    uint32_t V8Engine::AddTimer(std::unique_ptr<TimerEntry> entry) {
        if (_timers.size() >= kMaxTimers) {
            Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Timer limit ({}) reached, ignoring new timer", kMaxTimers);
            return 0;
        }
        // Only once the counter has wrapped can an id still be in use.
        uint32_t id = 0;
        do {
            id = _nextTimerId++;
            if (_nextTimerId == 0) {
                _nextTimerId = 1;
            }
        } while (_timers.contains(id));
        entry->id       = id;
        entry->sequence = _nextTimerSequence++;
        if (!entry->cancelled) {
            _pendingTimers.emplace(entry->fireTime, entry->sequence, id);
        }
        else {
            _retiredTimers.push_back(id);
        }
        _timers.emplace(id, std::move(entry));
        return id;
    }

    void V8Engine::CancelTimer(uint32_t id) {
        if (auto found = _timers.find(id); found != _timers.end()) {
            RetireTimer(*found->second);
        }
    }

    void V8Engine::RetireTimer(TimerEntry &timer) {
        if (timer.cancelled) {
            return;
        }
        timer.cancelled = true;
        _pendingTimers.erase({timer.fireTime, timer.sequence, timer.id});
        _retiredTimers.push_back(timer.id);
    }

    void V8Engine::ProcessTimers() {
        auto now = std::chrono::steady_clock::now();

        // Collect the due timers first: one a callback adds waits for the next pass.
        std::vector<std::pair<uint64_t, uint32_t>> due;
        _lastTimerVisits = 0;
        for (const auto &[fireTime, sequence, id] : _pendingTimers) {
            ++_lastTimerVisits;
            if (fireTime > now) {
                break;
            }
            due.emplace_back(sequence, id);
        }
        // They run in the order they were created, whichever was due first.
        std::sort(due.begin(), due.end());

        v8::Local<v8::Context> context = _context.Get(_isolate);

        for (const auto &[sequence, id] : due) {
            // Looked up each time: an earlier callback may have cancelled it, or dropped every timer.
            auto found = _timers.find(id);
            if (found == _timers.end() || found->second->sequence != sequence || found->second->cancelled)
                continue;
            TimerEntry *timer = found->second.get();

            const std::string owner = timer->ownerResource;
            const auto generation   = GetResourceGeneration(owner);
            v8::TryCatch tryCatch(_isolate);

            v8::Local<v8::Function> callback = timer->callback.Get(_isolate);

            // Build args array
            std::vector<v8::Local<v8::Value>> args;
            args.reserve(timer->args.size());
            for (auto &arg : timer->args) {
                args.push_back(arg.Get(_isolate));
            }

            // Whether it failed is the TryCatch's to say.
            static_cast<void>(callback->Call(context, v8::Undefined(_isolate), static_cast<int>(args.size()), args.empty() ? nullptr : args.data()));

            if (tryCatch.HasCaught()) {
                // Logged with the others, by DispatchRuntimeErrors.
                _runtimeErrors.push_back({owner, FormatV8Exception(_isolate, tryCatch, "Timer callback error"), {}, generation});
            }

            // Re-lookup: callback may have mutated _timers.
            found = _timers.find(id);
            if (found == _timers.end() || found->second->sequence != sequence)
                continue;
            timer = found->second.get();

            // Re-queue intervals
            if (timer->intervalMs > 0 && !timer->cancelled) {
                // The same node under its new time: a timer that is not cancelled is in the set.
                auto node       = _pendingTimers.extract({timer->fireTime, sequence, id});
                timer->fireTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(timer->intervalMs);
                node.value()    = {timer->fireTime, sequence, id};
                _pendingTimers.insert(std::move(node));
            }
            else {
                RetireTimer(*timer);
            }
        }

        // Remove cancelled timers
        for (uint32_t id : _retiredTimers) {
            _timers.erase(id);
        }
        _retiredTimers.clear();
    }

    std::string V8Engine::ResolveModulePath(std::string_view requested, std::string_view fromDir) {

        // Lexical; PhysicsFS cannot address anything outside its mounts, so the module-root check
        // is a prefix test.
        if (Utils::Vfs::IsVirtualPath(std::string(fromDir)) || Utils::Vfs::IsVirtualPath(std::string(requested))) {
            std::string joined;
            if (requested.starts_with("/")) {
                joined = std::string(requested);
            }
            else {
                joined = std::string(fromDir) + "/" + std::string(requested);
            }

            const std::string candidate = Utils::Vfs::NormalizeVirtual(joined);
            if (candidate.empty()) {
                return "";
            }

            if (!_options.moduleRootPath.empty()) {
                const std::string root = Utils::Vfs::NormalizeVirtual(_options.moduleRootPath);
                if (!root.empty() && candidate != root && !candidate.starts_with(root + "/")) {
                    return "";
                }
            }

            const auto &vfs = Utils::Vfs::Get();
            if (vfs.Contains(candidate)) {
                return candidate;
            }
            if (vfs.Contains(candidate + ".js")) {
                return candidate + ".js";
            }
            if (vfs.Contains(candidate + "/index.js")) {
                return candidate + "/index.js";
            }
            return "";
        }

        std::filesystem::path base(fromDir);
        std::filesystem::path resolved;

        if (requested.starts_with("./") || requested.starts_with("../")) {
            resolved = base / requested;
        }
        else if (std::filesystem::path(requested).is_absolute()) {
            resolved = std::filesystem::path(requested);
        }
        else {
            // Bare specifier — rejected by RequireCallback before reaching here
            return "";
        }

        resolved = std::filesystem::weakly_canonical(resolved);

        // Security: validate against moduleRootPath if set
        if (!_options.moduleRootPath.empty()) {
            std::filesystem::path root           = std::filesystem::weakly_canonical(std::filesystem::path(_options.moduleRootPath));
            std::string rootStr     = root.string();
            std::string resolvedStr = resolved.string();

#ifdef _WIN32
            // Windows filesystems are case-insensitive; normalize both paths
            // to lowercase so the prefix check cannot be bypassed via casing.
            std::transform(rootStr.begin(), rootStr.end(), rootStr.begin(), [](unsigned char c) {
                return std::tolower(c);
            });
            std::transform(resolvedStr.begin(), resolvedStr.end(), resolvedStr.begin(), [](unsigned char c) {
                return std::tolower(c);
            });
#endif

            // Ensure resolved path starts with root AND sits inside the
            // directory (not just sharing a prefix).  Without the boundary
            // check, moduleRootPath="/app/cache" would also allow
            // "/app/cache-evil/malicious.js".
            if (resolvedStr.size() < rootStr.size() || resolvedStr.compare(0, rootStr.size(), rootStr) != 0) {
                return ""; // Path escapes module root
            }
            if (resolvedStr.size() > rootStr.size()) {
                char next = resolvedStr[rootStr.size()];
                if (next != '/' && next != '\\') {
                    return ""; // Prefix match but not at a directory boundary
                }
            }
        }

        const auto &vfs = Utils::Vfs::Get();
        auto resolvesTo = [&vfs](const std::filesystem::path &candidate) {
            if (vfs.Contains(candidate.string())) {
                return true;
            }
            std::error_code ec;
            return std::filesystem::exists(candidate, ec) && !ec && std::filesystem::is_regular_file(candidate, ec) && !ec;
        };

        // Try exact path
        if (resolvesTo(resolved)) {
            return resolved.string();
        }

        // Try with .js extension
        std::filesystem::path withJs = resolved;
        withJs += ".js";
        if (resolvesTo(withJs)) {
            return withJs.string();
        }

        // Try as directory with index.js
        std::filesystem::path indexJs = resolved / "index.js";
        if (resolvesTo(indexJs)) {
            return indexJs.string();
        }

        return "";
    }

    v8::MaybeLocal<v8::Value> V8Engine::LoadModule(std::string_view requestedPath, std::string_view referencingDir) {
        v8::EscapableHandleScope handleScope(_isolate);
        v8::Local<v8::Context> context = _context.Get(_isolate);

        std::string resolvedPath = ResolveModulePath(requestedPath, referencingDir);
        if (resolvedPath.empty()) {
            std::string msg = "Cannot find module '";
            msg.append(requestedPath);
            msg += "' from '";
            msg.append(referencingDir);
            msg += "'";
            _isolate->ThrowException(v8::Exception::Error(v8::String::NewFromUtf8(_isolate, msg.c_str()).ToLocalChecked()));
            return v8::MaybeLocal<v8::Value>();
        }

        // Check cache
        auto cacheIt = _moduleCache.find(resolvedPath);
        if (cacheIt != _moduleCache.end()) {
            return handleScope.Escape(cacheIt->second.Get(_isolate));
        }

        // Read the file
        std::string source;
        if (!V8EngineCallbacks::ReadFileContents(resolvedPath, source)) {
            std::string msg = "Cannot read module '" + resolvedPath + "'";
            _isolate->ThrowException(v8::Exception::Error(v8::String::NewFromUtf8(_isolate, msg.c_str()).ToLocalChecked()));
            return v8::MaybeLocal<v8::Value>();
        }

        // Get the directory of the resolved file for relative requires within it
        std::string moduleDir = std::filesystem::path(resolvedPath).parent_path().string();

        // Create module and exports objects
        v8::Local<v8::Object> moduleObj  = v8::Object::New(_isolate);
        v8::Local<v8::Object> exportsObj = v8::Object::New(_isolate);
        moduleObj->Set(context, v8::String::NewFromUtf8Literal(_isolate, "exports"), exportsObj).Check();

        // Insert provisional cache entry before module execution to support
        // circular dependencies (A -> B -> A) without recursive re-entry.
        v8::Global<v8::Value> provisionalExports;
        provisionalExports.Reset(_isolate, exportsObj);
        _moduleCache[resolvedPath] = std::move(provisionalExports);

        // A require function bound to this module's directory. The directory is the function's
        // own data, so the function stays valid however long script keeps it.
        v8::Local<v8::String> requireDir            = v8::String::NewFromUtf8(_isolate, moduleDir.c_str(), v8::NewStringType::kNormal, static_cast<int>(moduleDir.size())).ToLocalChecked();
        v8::Local<v8::FunctionTemplate> requireTmpl = v8::FunctionTemplate::New(_isolate, V8EngineCallbacks::RequireCallback, requireDir);
        v8::Local<v8::Function> requireFn           = requireTmpl->GetFunction(context).ToLocalChecked();

        // Wrap source in CommonJS function
        std::string wrapped = "(function(exports, require, module, __filename, __dirname) { " + source + "\n})";

        v8::TryCatch tryCatch(_isolate);

        // Use the resolved path as the script filename for stack traces
        v8::Local<v8::String> v8Source = v8::String::NewFromUtf8(_isolate, wrapped.c_str()).ToLocalChecked();
        v8::ScriptOrigin origin(v8::String::NewFromUtf8(_isolate, resolvedPath.c_str()).ToLocalChecked(), 0, 0, false, -1, {}, false, false, false, _compiledMark.Get(_isolate));

        v8::Local<v8::Script> script;
        if (!v8::Script::Compile(context, v8Source, &origin).ToLocal(&script)) {
            _moduleCache.erase(resolvedPath);
            if (tryCatch.HasCaught()) {
                tryCatch.ReThrow();
            }
            return v8::MaybeLocal<v8::Value>();
        }

        v8::Local<v8::Value> wrapperValue;
        if (!script->Run(context).ToLocal(&wrapperValue) || !wrapperValue->IsFunction()) {
            _moduleCache.erase(resolvedPath);
            if (tryCatch.HasCaught()) {
                tryCatch.ReThrow();
            }
            return v8::MaybeLocal<v8::Value>();
        }

        v8::Local<v8::Function> wrapper = v8::Local<v8::Function>::Cast(wrapperValue);

        // Prepare arguments: exports, require, module, __filename, __dirname
        // Use generic_string() for forward slashes on all platforms
        std::string genericPath = std::filesystem::path(resolvedPath).generic_string();
        std::string genericDir  = std::filesystem::path(moduleDir).generic_string();

        v8::Local<v8::Value> callArgs[] = {exportsObj, requireFn, moduleObj, v8::String::NewFromUtf8(_isolate, genericPath.c_str()).ToLocalChecked(), v8::String::NewFromUtf8(_isolate, genericDir.c_str()).ToLocalChecked()};

        v8::MaybeLocal<v8::Value> callResult = wrapper->Call(context, v8::Undefined(_isolate), 5, callArgs);

        if (tryCatch.HasCaught()) {
            _moduleCache.erase(resolvedPath);
            tryCatch.ReThrow();
            return v8::MaybeLocal<v8::Value>();
        }

        if (callResult.IsEmpty()) {
            _moduleCache.erase(resolvedPath);
            return v8::MaybeLocal<v8::Value>();
        }

        // Get module.exports (may have been reassigned by the module)
        v8::Local<v8::Value> moduleExports;
        if (!moduleObj->Get(context, v8::String::NewFromUtf8Literal(_isolate, "exports")).ToLocal(&moduleExports)) {
            moduleExports = exportsObj;
        }

        // Cache the exports
        v8::Global<v8::Value> cachedExports;
        cachedExports.Reset(_isolate, moduleExports);
        _moduleCache[resolvedPath] = std::move(cachedExports);

        return handleScope.Escape(moduleExports);
    }

    V8Engine *V8Engine::FromContext(v8::Local<v8::Context> context) {
        if (context.IsEmpty())
            return nullptr;
        // A context no engine set up has nothing at the index, or no such index.
        if (context->GetNumberOfEmbedderDataFields() <= static_cast<uint32_t>(kContextEngineIndex))
            return nullptr;
        return static_cast<V8Engine *>(context->GetAlignedPointerFromEmbedderData(kContextEngineIndex, v8::kEmbedderDataTypeTagDefault));
    }

    void V8Engine::OnPromiseReject(v8::PromiseRejectMessage message) {
        auto promise = message.GetPromise();
        if (message.GetEvent() == v8::kPromiseHandlerAddedAfterReject) {
            std::erase_if(_runtimeErrors, [&](const RuntimeError &error) {
                return !error.promise.IsEmpty() && error.promise.Get(_isolate) == promise;
            });
            return;
        }
        if (message.GetEvent() != v8::kPromiseRejectWithNoHandler)
            return;
        auto context = GetContext();
        auto key     = PromiseOwnerKey();
        v8::Local<v8::Value> value;
        std::string owner;
        if (promise->GetPrivate(context, key).ToLocal(&value) && value->IsString()) {
            v8::String::Utf8Value text(_isolate, value);
            if (*text)
                owner.assign(*text, text.length());
        }
        if (owner.empty() && _resourceManager)
            owner = _resourceManager->GetResourceContextFromStack(_isolate);
        if (owner.empty() && _resourceManager)
            owner = _resourceManager->GetCurrentResourceContext();
        auto generation    = GetResourceGeneration(owner);
        auto generationKey = PromiseGenerationKey();
        if (promise->GetPrivate(context, generationKey).ToLocal(&value) && value->IsUint32()) {
            generation = value.As<v8::Uint32>()->Value();
        }
        if (generation != GetResourceGeneration(owner))
            return;
        // A rejection reason can throw from toString; contain that exception too.
        v8::TryCatch catcher(_isolate);
        std::string error = "Unhandled promise rejection";
        v8::Local<v8::String> text;
        if (!message.GetValue().IsEmpty() && message.GetValue()->ToString(context).ToLocal(&text)) {
            v8::String::Utf8Value utf8(_isolate, text);
            if (*utf8)
                error += ": " + std::string(*utf8, utf8.length());
        }
        _runtimeErrors.push_back({std::move(owner), std::move(error), v8::Global<v8::Promise>(_isolate, promise), generation});
    }

    void V8Engine::DispatchRuntimeErrors() {
        // Cleanup may execute JS and enqueue another failure for the next tick.
        auto errors = std::move(_runtimeErrors);
        _runtimeErrors.clear();
        // Those of no resource, or of a run that is over, are only logged; the others are as they are reported. Told
        // apart first, for handling one error may end the run the next ones came from too.
        std::erase_if(errors, [this](const auto &error) {
            const bool reported = _resourceManager && !error.resource.empty() && error.generation == GetResourceGeneration(error.resource) && _resourceManager->GetResource(error.resource) != nullptr;
            if (!reported) {
                Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->error("{}", error.message);
            }
            return !reported;
        });
        std::vector<std::string> handled;
        for (const auto &error : errors) {
            // A resource's first error stops it, or what its errorBehavior says; the others are only reported, as is one
            // of a run that a listener ended meanwhile: the run that replaced it is not to pay for it.
            if (std::ranges::contains(handled, error.resource) || error.generation != GetResourceGeneration(error.resource)) {
                ResourceManager::ReportScriptError(_resourceManager, error.resource, "Runtime error: " + error.message);
                continue;
            }
            handled.push_back(error.resource);
            _resourceManager->HandleResourceRuntimeError(error.resource, error.message);
        }
    }

    void V8Engine::Tick() {
        if (!_initialized) {
            return;
        }

        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        v8::HandleScope handleScope(_isolate);
        v8::Context::Scope contextScope(GetContext());

        _isolate->PerformMicrotaskCheckpoint();
        DispatchRuntimeErrors();
        ProcessTimers();
        _isolate->PerformMicrotaskCheckpoint();
        DispatchRuntimeErrors();
    }

    bool V8Engine::ExecuteFile(std::string_view filepath) {
        if (!_initialized) {
            _lastError = "Engine not initialized";
            return false;
        }

        std::string absPathStr;
        std::string dirStr;
        std::string filenameStr;
        if (Utils::Vfs::IsVirtualPath(std::string(filepath))) {
            absPathStr             = Utils::Vfs::NormalizeVirtual(std::string(filepath));
            const size_t lastSlash = absPathStr.find_last_of('/');
            dirStr                 = lastSlash == std::string::npos ? std::string(Utils::Vfs::kResourceMountRoot) : absPathStr.substr(0, lastSlash);
            filenameStr            = lastSlash == std::string::npos ? absPathStr : absPathStr.substr(lastSlash + 1);
        }
        else {
            std::filesystem::path absPath = std::filesystem::absolute(filepath);
            absPathStr                    = absPath.string();
            dirStr                        = absPath.parent_path().string();
            filenameStr                   = absPath.filename().string();
        }

        // Load the module directly via C++ (bypasses JS require() which
        // only allows relative paths). This is the internal entry point
        // used by ResourceManager::ExecuteResourceScript().
        v8::Locker locker(_isolate);
        v8::Isolate::Scope isolateScope(_isolate);
        v8::HandleScope handleScope(_isolate);
        v8::Local<v8::Context> context = _context.Get(_isolate);
        v8::Context::Scope contextScope(context);

        v8::TryCatch tryCatch(_isolate);

        // Use LoadModule with a synthetic relative path "./<filename>"
        // resolved from the file's parent directory
        v8::MaybeLocal<v8::Value> result = LoadModule("./" + filenameStr, dirStr);

        if (result.IsEmpty()) {
            if (tryCatch.HasCaught()) {
                _lastError = FormatV8Exception(_isolate, tryCatch, "File execution error");
            }
            else {
                _lastError = "Failed to execute file: " + absPathStr;
            }
            return false;
        }

        return true;
    }

    v8::Isolate *V8Engine::GetIsolate() const {
        return _isolate;
    }

    v8::Local<v8::Context> V8Engine::GetContext() const {
        if (_isolate && !_context.IsEmpty()) {
            return _context.Get(_isolate);
        }
        return v8::Local<v8::Context>();
    }

} // namespace Framework::Scripting
