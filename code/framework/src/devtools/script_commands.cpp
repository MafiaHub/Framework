/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "commands.h"

#include "script_errors.h"
#include "text.h"

#include <scripting/callback_scope.h>
#include <scripting/engine.h>
#include <scripting/engine_helpers.h>
#include <scripting/engine_scope.h>
#include <scripting/resource/resource_manager.h>
#include <scripting/resource_monitor.h>
#include <scripting/script_gate.h>

#include <v8.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace Framework::Devtools {
    namespace {
        constexpr size_t kMaxCodeBytes  = 65'536;
        constexpr size_t kMaxValueBytes = 262'144;
        constexpr auto kScriptTimeLimit = std::chrono::seconds(2);

        Scripting::ResourceManager &Manager(const ResourceSource &source) {
            Scripting::ResourceManager *manager = source();
            if (manager == nullptr) {
                throw CommandError("this process has no scripting now");
            }
            return *manager;
        }

        const Scripting::Resource &Find(const Scripting::ResourceManager &manager, const std::string &name) {
            const Scripting::Resource *resource = manager.GetResource(name);
            if (resource == nullptr) {
                throw CommandError("no resource is named '" + name + "' (see script.resources)");
            }
            return *resource;
        }

        // Stops the script this thread runs once it has run for too long, whichever resource it is in: an endless
        // loop would hold the thread every resource runs on, and nothing could be asked of it any more.
        class TimeLimit final {
          public:
            // `isolate`: the one the caller is inside. It is the only one of a client, whose resources share it.
            explicit TimeLimit(v8::Isolate *isolate)
                : _isolate(isolate)
                , _thread([this] {
                    Watch();
                }) {
                t_limit = this;
            }
            ~TimeLimit() {
                Finish();
            }
            TimeLimit(const TimeLimit &)            = delete;
            TimeLimit &operator=(const TimeLimit &) = delete;

            bool Expired() const {
                return _expired.load();
            }

            // Ends the watch; true when the time was up. What was stopped can run script again afterwards.
            bool Finish() {
                if (_thread.joinable()) {
                    {
                        const std::lock_guard lock(_mutex);
                        _done = true;
                    }
                    _finished.notify_one();
                    _thread.join();
                    t_limit = nullptr;
                    // Still there: none is freed while this thread is inside one.
                    for (v8::Isolate *stopped : _stopped) {
                        stopped->CancelTerminateExecution();
                    }
                }
                return Expired();
            }

          private:
            void Watch() {
                std::unique_lock lock(_mutex);
                const auto done = [this] {
                    return _done;
                };
                if (_finished.wait_for(lock, kScriptTimeLimit, done)) {
                    return;
                }
                _expired = true;
                // Again and again: the resource that called the one stopped goes on, and may call another.
                do {
                    _isolate->RequestInterrupt(&StopRunning, nullptr);
                    Scripting::InterruptIsolates(&StopRunning, nullptr);
                } while (!_finished.wait_for(lock, std::chrono::milliseconds(20), done));
            }

            // On the thread that runs the isolate. One that comes late, or on a thread with no limit, does nothing.
            static void StopRunning(v8::Isolate *isolate, void *) {
                if (t_limit != nullptr && t_limit->Expired()) {
                    t_limit->_stopped.insert(isolate);
                    isolate->TerminateExecution();
                }
            }

            static thread_local TimeLimit *t_limit;

            v8::Isolate *_isolate;
            std::set<v8::Isolate *> _stopped; // the limited thread's own
            std::mutex _mutex;
            std::condition_variable _finished;
            bool _done = false;
            std::atomic<bool> _expired {false};
            std::thread _thread;
        };
        thread_local TimeLimit *TimeLimit::t_limit = nullptr;

        [[noreturn]] void ThrowStopped() {
            throw CommandError("stopped: it ran for more than " + std::to_string(kScriptTimeLimit.count()) + " s");
        }

        // What the source gave, as JSON; what JSON has no form for (a function, a symbol) is its text.
        nlohmann::json ValueToJson(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> value) {
            if (value->IsUndefined()) {
                return nullptr;
            }
            if (value->IsPromise()) {
                const auto promise = value.As<v8::Promise>();
                if (promise->State() == v8::Promise::kPending) {
                    return "[pending promise]";
                }
                const bool rejected = promise->State() == v8::Promise::kRejected;
                if (rejected) {
                    promise->MarkAsHandled();
                    throw CommandError("the promise was rejected: " + Scripting::ToUtf8(isolate, promise->Result()));
                }
                return ValueToJson(isolate, context, promise->Result());
            }
            const v8::TryCatch ignored(isolate); // a cycle, a BigInt, a toJSON that throws
            v8::Local<v8::String> text;
            if (!value->IsFunction() && !value->IsSymbol() && v8::JSON::Stringify(context, value).ToLocal(&text)) {
                if (static_cast<size_t>(text->Length()) > kMaxValueBytes) {
                    throw CommandError("the value is over " + std::to_string(kMaxValueBytes) + " characters as JSON; return less of it");
                }
                nlohmann::json parsed = nlohmann::json::parse(Scripting::ToUtf8(isolate, text), nullptr, false);
                if (!parsed.is_discarded()) {
                    return parsed;
                }
            }
            std::string described = Scripting::ToUtf8(isolate, value);
            described.resize(std::min(described.size(), kMaxValueBytes));
            return described;
        }

        nlohmann::json Eval(Scripting::ResourceManager &manager, const std::string &name, const std::string &code) {
            const Scripting::Resource &resource = Find(manager, name);
            Scripting::Engine *engine           = manager.GetEngine();
            if (!resource.IsRunning() || engine == nullptr) {
                throw CommandError("'" + name + "' is not running (" + Scripting::ResourceStateToString(resource.GetState()) + ")");
            }
            if (code.size() > kMaxCodeBytes) {
                throw CommandError("'code' is over " + std::to_string(kMaxCodeBytes) + " bytes");
            }

            const Scripting::RuntimeEntry entry;
            v8::Isolate *isolate = engine->GetResourceIsolate(name);
            if (isolate == nullptr) {
                throw CommandError("'" + name + "' has no runtime now");
            }
            const Scripting::ResourceMonitor::Scope charged(isolate);
            const v8::Locker locker(isolate);
            const v8::Isolate::Scope isolateScope(isolate);
            const v8::HandleScope handles(isolate);
            const v8::Local<v8::Context> context = engine->GetContext();
            const v8::Context::Scope contextScope(context);

            // What the handler of an error thrown inside runs as.
            const std::string previous = manager.GetCurrentResourceContext();
            manager.SetCurrentResourceContext(name);
            struct Restore {
                Scripting::ResourceManager &manager;
                const std::string &previous;
                ~Restore() {
                    manager.SetCurrentResourceContext(previous);
                }
            } const restore {manager, previous};

            const v8::TryCatch outer(isolate); // a script stopped while the scope below closes
            nlohmann::json converted;
            std::string failure;
            bool expired = false;
            {
                TimeLimit limit(isolate);
                v8::Local<v8::Value> value;
                {
                    // Closing it runs what the source queued (promise continuations), still under the limit.
                    const Scripting::CallbackScopeGuard callbacks(isolate);
                    v8::TryCatch caught(isolate); // read before the scope closes, which clears it
                    v8::Local<v8::String> source;
                    v8::ScriptOrigin origin(v8::String::NewFromUtf8Literal(isolate, "script.eval"));
                    v8::Local<v8::Script> script;
                    if (!v8::String::NewFromUtf8(isolate, code.data(), v8::NewStringType::kNormal, static_cast<int>(code.size())).ToLocal(&source) || !v8::Script::Compile(context, source, &origin).ToLocal(&script) || !script->Run(context).ToLocal(&value)) {
                        failure = Scripting::FormatV8Exception(isolate, caught, "the source failed");
                    }
                }
                // Script too, for a value with a toJSON, a getter or a toString of its own.
                if (failure.empty() && !limit.Expired()) {
                    const Scripting::CallbackScopeGuard callbacks(isolate);
                    try {
                        converted = ValueToJson(isolate, context, value);
                    }
                    catch (const CommandError &error) {
                        failure = error.what();
                    }
                }
                expired = limit.Finish();
            }
            if (expired) {
                ThrowStopped();
            }
            if (!failure.empty()) {
                throw CommandError(failure);
            }
            return {{"name", name}, {"value", std::move(converted)}};
        }

        nlohmann::json Emit(Scripting::ResourceManager &manager, const std::string &event, const nlohmann::json &values) {
            Scripting::EngineScope scope(manager.GetEngine());
            if (!scope.Valid()) {
                throw CommandError("the scripting engine is not running");
            }
            std::vector<v8::Local<v8::Value>> args;
            for (const nlohmann::json &value : values) {
                const std::string text = ToText(value);
                v8::Local<v8::String> source;
                v8::Local<v8::Value> parsed;
                if (!v8::String::NewFromUtf8(scope.Isolate(), text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size())).ToLocal(&source) || !v8::JSON::Parse(scope.Context(), source).ToLocal(&parsed)) {
                    throw CommandError("an argument could not be made a script value");
                }
                args.push_back(parsed);
            }
            // Its handlers' errors are reported as each one fails.
            TimeLimit limit(scope.Isolate());
            manager.GetEvents().EmitReserved(scope.Isolate(), scope.Context(), event, args)->MarkAsHandled();
            if (limit.Finish()) {
                ThrowStopped();
            }
            return {{"name", event}, {"runningResources", manager.GetRunningResourceCount()}};
        }

        nlohmann::json Outcome(const Scripting::ResourceManager &manager, const std::string &name, const Scripting::ResourceOperationResult &result) {
            if (!result) {
                throw CommandError(result.GetError());
            }
            return {{"name", name}, {"state", Scripting::ResourceStateToString(manager.GetResourceState(name))}, {"affected", result.GetValue()}};
        }

        nlohmann::json ListResources(const Scripting::ResourceManager &manager) {
            nlohmann::json resources = nlohmann::json::array();
            for (const std::string &name : manager.GetAllResourceNames()) {
                const Scripting::Resource *resource = manager.GetResource(name);
                if (resource == nullptr) {
                    continue;
                }
                resources.push_back({{"name", name}, {"version", resource->GetVersion()}, {"state", Scripting::ResourceStateToString(resource->GetState())}, {"error", resource->GetErrorMessage()}, {"stateSince", UtcText(resource->GetStateTimestamp())},
                    {"path", resource->GetPath()}, {"serverScripts", resource->GetServerScripts()}, {"clientScripts", resource->GetClientScripts()}, {"dependencies", manager.GetDependencies(name)}, {"dependents", manager.GetDependents(name)}});
            }
            return {{"root", manager.GetConfig().resourcesPath}, {"resources", std::move(resources)}};
        }
    } // namespace

    void RegisterScriptCommands(Registry &registry, ResourceSource source, std::shared_ptr<ScriptErrors> errors) {
        const nlohmann::json text {{"type", "string"}, {"minLength", 1}};
        const nlohmann::json byName = ObjectSchema({{"name", text}}, {"name"});

        registry.Add({"script.resources", "The resources found under `root`: state (and the `error` that put one in the error state), version, folder, scripts, and the resources each depends on or is depended on by.", ObjectSchema(), Affinity::Script, Effect::Reads,
            [source](const nlohmann::json &) {
                return ListResources(Manager(source));
            }});
        registry.Add({"script.start", "Start a resource, and first what it depends on. `affected`: the resources that changed state.", byName, Affinity::Script, Effect::Changes, [source](const nlohmann::json &params) {
                          Scripting::ResourceManager &manager = Manager(source);
                          const auto name                     = params.at("name").get<std::string>();
                          Find(manager, name);
                          return Outcome(manager, name, manager.StartResource(name));
                      }});
        registry.Add({"script.stop", "Stop a resource, and first those that depend on it.", byName, Affinity::Script, Effect::Changes, [source](const nlohmann::json &params) {
                          Scripting::ResourceManager &manager = Manager(source);
                          const auto name                     = params.at("name").get<std::string>();
                          Find(manager, name);
                          return Outcome(manager, name, manager.StopResource(name));
                      }});
        registry.Add({"script.restart", "Load a running resource's files again, manifest included, and restart it with those that depend on it; what to call after editing a script.", byName, Affinity::Script, Effect::Changes, [source](const nlohmann::json &params) {
                          Scripting::ResourceManager &manager = Manager(source);
                          const auto name                     = params.at("name").get<std::string>();
                          if (!Find(manager, name).IsRunning()) {
                              throw CommandError("'" + name + "' is not running; use script.start");
                          }
                          return Outcome(manager, name, manager.RefreshResource(name));
                      }});
        registry.Add({"script.errors",
            "The last errors of the scripts, oldest first, with their stack: failed starts, uncaught errors, and handlers that threw or rejected. Of the resource `name`, or of all. The newest `limit` (default 50); each resource keeps its last 32, `total` counts all since the process started. "
            "`eventsDropped`: those without a script.error event, because one resource records at most 32 per second.",
            ObjectSchema({{"name", text}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}), Affinity::Any, Effect::Reads, [errors = std::move(errors)](const nlohmann::json &params) -> nlohmann::json {
                const ScriptErrors::Answer answer = errors->Query(params.value("name", std::string()), params.value("limit", size_t {50}));
                nlohmann::json list               = nlohmann::json::array();
                for (const ScriptErrors::Error &error : answer.errors) {
                    list.push_back({{"resource", error.resource}, {"message", error.message}, {"time", UtcText(error.time)}});
                }
                return {{"errors", std::move(list)}, {"total", answer.total}, {"truncated", answer.truncated}, {"eventsDropped", answer.eventsDropped}};
            }});
        registry.Add({"script.emit", "Raise the event `name` with `args` (JSON values) in every running resource of this process, as the Framework raises its own: their Events.on handlers run now, and are stopped after 2 s.", ObjectSchema({{"name", text}, {"args", {{"type", "array"}}}}, {"name"}),
            Affinity::Script, Effect::Changes, [source](const nlohmann::json &params) {
                return Emit(Manager(source), params.at("name").get<std::string>(), params.value("args", nlohmann::json::array()));
            }});
        registry.Add({"script.eval",
            "RUNS CODE in this process: the JavaScript `code` (up to 65536 bytes) in the global scope of the running resource `name`, with all its scripts can do. `value`: what the last statement gave, as JSON (undefined is null). The `const`, `let` and imports of the resource's modules are not in scope, the "
            "script API is. A promise that has not settled is not waited for. Stopped after 2 s.",
            ObjectSchema({{"name", text}, {"code", text}}, {"name", "code"}), Affinity::Script, Effect::Changes, [source](const nlohmann::json &params) {
                return Eval(Manager(source), params.at("name").get<std::string>(), params.at("code").get<std::string>());
            }});
    }
} // namespace Framework::Devtools
