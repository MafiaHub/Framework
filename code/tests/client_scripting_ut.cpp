/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "alloc_counter.h"
#include "core_modules.h"
#include "logging/logger.h"
#include "scripting/builtins/entity.h"
#include "scripting/builtins/events.h"
#include "scripting/builtins/wrapper_cache.h"
#include "scripting/resource/resource_manager.h"
#include "scripting/v8_engine.h"
#include "unit.h"
#include "utils/package/package.h"
#include "utils/vfs.h"

#include <chrono>
#include <cstdlib>
#include <new>
#include <thread>

#include "modules/fonts_ut.h"
#include "modules/frames_ut.h"
// For its loopback of a server and a client; its tests are FrameworkTests'.
#define FW_REPLICATION_RIGS_ONLY
#include "modules/replication_ut.h"
// The Node half of that file belongs to FrameworkTests: the two engines cannot share a process.
#define FW_VALUE_CLASSES_NO_NODE
#include "modules/value_classes_ut.h"
#include "modules/voice_player_volume_ut.h"
#ifdef _WIN32
#include "modules/keybinds_ut.h"
#endif

// Feeds FrameworkTests::AllocationScope. Every other form of new and delete defaults onto these two.
void *operator new(std::size_t size) {
    if (FrameworkTests::g_countAllocations) {
        ++FrameworkTests::g_allocations;
    }
    if (void *block = std::malloc(size == 0 ? 1 : size)) {
        return block;
    }
    throw std::bad_alloc();
}

void operator delete(void *block) noexcept {
    std::free(block);
}

void operator delete(void *block, std::size_t) noexcept {
    std::free(block);
}

namespace ClientValueClasses {
    // Runs `fn` with the engine's isolate held and its context entered.
    template <typename Fn>
    static void In(Framework::Scripting::V8Engine &engine, Fn &&fn) {
        v8::Isolate *isolate = engine.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine.GetContext();
        v8::Context::Scope contextScope(context);
        fn(isolate, context);
    }

    // The value types and the natives of value_classes_ut.h, as a client's context gets them.
    static void Install(Framework::Scripting::V8Engine &engine) {
        In(engine, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, context->Global());
            ValueClassesTest::InstallNatives(isolate, context);
        });
    }

    static ValueClassesTest::Eval Eval(Framework::Scripting::V8Engine &engine) {
        return [&engine](const std::string &source) {
            std::string text;
            In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
                v8::TryCatch tryCatch(isolate);
                v8::Local<v8::Script> script;
                v8::Local<v8::Value> result;
                if (!v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, source.c_str()).ToLocalChecked()).ToLocal(&script) || !script->Run(context).ToLocal(&result)) {
                    v8::String::Utf8Value thrown(isolate, tryCatch.Exception());
                    text = std::string("<threw> ") + (*thrown ? *thrown : "");
                    return;
                }
                v8::String::Utf8Value value(isolate, result);
                text = *value ? *value : "";
            });
            return text;
        };
    }
} // namespace ClientValueClasses

namespace ClientEntityWrap {
    // A client connected to a server in this process, and on it the copy of one of the server's entities: what a
    // client's scripts are handed entities from.
    class World final {
      public:
        World() {
            connected = net.Connect();
            id        = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();
            streamed  = connected && net.rig.PumpUntil([this] {
                return static_cast<bool>(net.OnClient(id));
            });
            Framework::CoreModules::SetReplication(net.Client());
        }
        ~World() {
            Framework::CoreModules::SetReplication(nullptr);
        }
        World(const World &)            = delete;
        World &operator=(const World &) = delete;

        ReplicationTest::Loopback net;
        bool connected = false;
        bool streamed  = false;
        uint64_t id    = 0;
    };

    // Hands the script the entity's object under `name`, as a native returning the entity does.
    static void Give(Framework::Scripting::V8Engine &engine, uint64_t id, const char *name) {
        ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            const v8::Local<v8::Value> object = Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, id);
            context->Global()->Set(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked(), object).Check();
        });
    }
} // namespace ClientEntityWrap

MODULE(client_scripting, {
    IT("one-shot handlers are consumed by resource without reordering persistent handlers", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            auto &events = manager.GetEvents();
            ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
                events.Register(isolate, context, context->Global(), &manager, true);
            });

            manager.SetCurrentResourceContext("first");
            EQUALS(engine.Execute(R"(
                globalThis.calls = "";
                Events.on("burst", () => { calls += "a"; });
                Events.once("burst", () => { calls += "b"; });
                Events.on("burst", () => { calls += "c"; });
            )"), true);
            manager.SetCurrentResourceContext("second");
            EQUALS(engine.Execute(R"(
                Events.once("burst", () => { calls += "d"; });
                Events.on("burst", () => { calls += "e"; });
            )"), true);
            ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
                events.EmitReservedTo(isolate, context, "burst", {}, "first");
                events.EmitReservedSync(isolate, context, "burst", {});
                events.EmitReservedSync(isolate, context, "burst", {});
                events.CleanupResource("first");
                events.CleanupResource("second");
            });
            EQUALS(engine.Execute("if (calls !== 'abcacdeace') throw Error(calls);"), true);
        }
        engine.Shutdown();
    });

    IT("restarts packaged client scripts and timers without restarting other resources", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);

        const auto mount = [&](const std::string &name, int version) {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", "const state = globalThis['" + name + "'] ||= {loads: 0, ticks: 0}; ++state.loads; state.version = require('./helper'); setInterval(() => ++state.ticks, 1);");
            writer.Add("helper.js", "module.exports = " + std::to_string(version) + ";");
            std::string blob, zip, error;
            if (!writer.Build(nullptr, blob) || !Framework::Utils::Package::Open(blob, nullptr, zip, error)) {
                return false;
            }
            vfs.Unmount(name + ".zip");
            return vfs.MountMemory(std::move(zip), name + ".zip", Framework::Utils::Vfs::ResourcePath(name), error);
        };

        EQUALS(mount("restart", 1), true);
        // A shared prefix also checks that eviction respects directory boundaries.
        EQUALS(mount("restart-other", 1), true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        const auto tick = [&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            engine.Tick();
        };
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            EQUALS(manager.DiscoverResources(), 2u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            tick();
            EQUALS(engine.Execute("if (restart.loads !== 1 || restart.ticks !== 1 || restart.version !== 1) throw Error('initial start');"), true);

            // Starting an already-running resource must leave it alone.
            EQUALS(static_cast<bool>(manager.StartResource("restart")), true);
            EQUALS(engine.Execute("if (restart.loads !== 1) throw Error('duplicate start');"), true);

            // Mirror ResourceStop followed by package remount and ResourceRefresh:
            // the stopped client takes StartResource, not RefreshResource.
            for (int version = 2; version <= 3; ++version) {
                EQUALS(static_cast<bool>(manager.StopResource("restart")), true);
                EQUALS(engine.Execute("globalThis.stoppedTicks = restart.ticks; globalThis.otherTicks = globalThis['restart-other'].ticks;"), true);
                tick();
                EQUALS(engine.Execute("if (restart.ticks !== stoppedTicks || globalThis['restart-other'].ticks !== otherTicks + 1) throw Error('stop isolation');"), true);
                EQUALS(mount("restart", version), true);
                EQUALS(static_cast<bool>(manager.StartResource("restart")), true);
                tick();
                EQUALS(engine.Execute("if (restart.loads !== " + std::to_string(version) + " || restart.version !== " + std::to_string(version) + " || restart.ticks !== stoppedTicks + 1) throw Error('restart did not execute fresh modules and one timer');"), true);
                EQUALS(engine.Execute("if (globalThis['restart-other'].loads !== 1 || globalThis['restart-other'].ticks !== otherTicks + 2) throw Error('restart isolation');"), true);
                EQUALS(engine.ExecuteFile("/resources/restart-other/client.js"), true);
                EQUALS(engine.Execute("if (globalThis['restart-other'].loads !== 1) throw Error('unrelated module evicted');"), true);
            }
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("restart.zip");
        vfs.Unmount("restart-other.zip");
    });
    IT("tells whether the engine compiled the running script", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{\"name\":\"known\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}"), true);
        EQUALS(writer.Add("client.js", "const seen = globalThis.seen = {own: compiled(), module: require('./helper')()};"
                                       "setTimeout(() => { seen.timer = compiled(); }, 1);"
                                       "(async () => { await null; seen.continuation = compiled(); })();"
                                       "seen.evaluated = eval('compiled()');"
                                       "globalThis.made = new Function('return compiled()');"
                                       "seen.made = made();"
                                       "import('./helper.js').then(() => { seen.imported = 'loaded'; }, () => { seen.imported = 'refused'; });"),
            true);
        EQUALS(writer.Add("helper.js", "module.exports = () => compiled();"), true);
        std::string blob, zip, error;
        EQUALS(writer.Build(nullptr, blob) && Framework::Utils::Package::Open(blob, nullptr, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "known.zip", Framework::Utils::Vfs::ResourcePath("known"), error), true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        // What `source` evaluates to when it is compiled past the engine, under the name of the resource's own file.
        const auto outside = [&](const char *source) {
            bool answer = true;
            ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
                v8::ScriptOrigin origin(v8::String::NewFromUtf8Literal(isolate, "/resources/known/client.js"));
                answer = v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, source).ToLocalChecked(), &origin).ToLocalChecked()->Run(context).ToLocalChecked()->IsTrue();
            });
            return answer;
        };
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            ClientValueClasses::In(engine, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
                // The engine lets no script make code from a string. A host that does must find that code known too.
                context->AllowCodeGenerationFromStrings(true);
                const auto compiled = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    info.GetReturnValue().Set(Framework::Scripting::V8Engine::FromContext(info.GetIsolate()->GetCurrentContext())->CompiledRunningScript());
                }).ToLocalChecked();
                context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "compiled"), compiled).Check();
                const auto compiledIt = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    info.GetReturnValue().Set(Framework::Scripting::V8Engine::FromContext(info.GetIsolate()->GetCurrentContext())->CompiledScriptOf(info[0].As<v8::Function>()));
                }).ToLocalChecked();
                context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "compiledIt"), compiledIt).Check();
            });
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            engine.Tick();
            // The engine has no dynamic import, so there is no imported module to tell apart.
            EQUALS(engine.Execute("const want = {own: true, module: true, timer: true, continuation: true, evaluated: true, made: true, imported: 'refused'};"
                                  "for (const key in want) if (seen[key] !== want[key]) throw Error(key + ': ' + seen[key]);"),
                true);
            EQUALS(engine.Execute("if (!compiled()) throw Error('text given to execute');"), true);

            // The file's name does not make a script the engine's, and neither does the code that script makes.
            EQUALS(outside("compiled()"), false);
            EQUALS(outside("eval('compiled()')"), false);
            // V8 hands out one function per text: with the text of `made` this would be the resource's own again.
            EQUALS(outside("new Function('return !!compiled()')()"), false);
            // The script that is running answers: the resource's function is the engine's whoever calls it.
            EQUALS(outside("made()"), true);
            // A function is told by the script it was written in, whoever asks; one of V8's own is in none.
            EQUALS(engine.Execute("globalThis.own = () => 0; if (!compiledIt(own) || compiledIt(parseInt)) throw Error('own function');"), true);
            EQUALS(outside("globalThis.other = () => 0; compiledIt(own) && !compiledIt(other)"), true);
            EQUALS(engine.Execute("if (compiledIt(other)) throw Error('function written past the engine');"), true);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("known.zip");
    });

    IT("routes thrown client timers and unhandled promises through resource cleanup", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        const auto mount = [&](const std::string &name, const std::string &script) {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", script);
            std::string blob, zip, error;
            if (!writer.Build(nullptr, blob) || !Framework::Utils::Package::Open(blob, nullptr, zip, error)) return false;
            return vfs.MountMemory(std::move(zip), name + ".zip", Framework::Utils::Vfs::ResourcePath(name), error);
        };
        EQUALS(mount("timer-failure", "globalThis.failedTicks = 0; setInterval(() => { ++failedTicks; throw Error('timer boom'); }, 1);"), true);
        EQUALS(mount("promise-failure", "setTimeout(async () => { await Promise.resolve(); throw Error('promise boom'); }, 0);"), true);
        EQUALS(mount("healthy", "globalThis.healthyTicks = 0; setInterval(() => ++healthyTicks, 1); const p = Promise.reject(Error('handled')); queueMicrotask(() => p.catch(() => {}));"), true);
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            std::vector<std::string> cleaned;
            // This is the same manager notification used by native resource owners.
            manager.AddOnResourceError([&](const std::string &name, const std::string &) {
                cleaned.push_back(name);
                engine.ClearResourceTimers(name);
            });
            EQUALS(manager.DiscoverResources(), 3u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            for (int i = 0; i < 4; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                engine.Tick();
            }
            EQUALS(cleaned.size(), 2u);
            EQUALS(std::count(cleaned.begin(), cleaned.end(), "timer-failure"), 1);
            EQUALS(std::count(cleaned.begin(), cleaned.end(), "promise-failure"), 1);
            EQUALS(engine.Execute("if (failedTicks !== 1 || healthyTicks < 2) throw Error('cleanup or isolation failed');"), true);
            // Pending and not-yet-rejected promises from the old incarnation
            // must not tear down a resource started under the same name.
            EQUALS(engine.Execute("globalThis.oldReject = null; new Promise((resolve, reject) => { oldReject = reject; }); Promise.reject(Error('queued old error'));", "/resources/healthy/client.js"), true);
            EQUALS(static_cast<bool>(manager.StopResource("healthy")), true);
            EQUALS(static_cast<bool>(manager.StartResource("healthy")), true);
            EQUALS(engine.Execute("oldReject(Error('late old error'));"), true);
            engine.Tick();
            EQUALS(cleaned.size(), 2u);
            EQUALS(engine.Execute("globalThis.currentTicks = healthyTicks;"), true);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            engine.Tick();
            EQUALS(engine.Execute("if (healthyTicks <= currentTicks) throw Error('stale rejection stopped new timer');"), true);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("timer-failure.zip");
        vfs.Unmount("promise-failure.zip");
        vfs.Unmount("healthy.zip");
    });
    IT("reports every error of a client resource, and stops it once", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        Framework::Utils::Package::Writer writer;
        writer.Add("package.json", R"({"name":"twice","version":"1.0.0","mafiahub":{"clientScripts":["client.js"]}})");
        writer.Add("client.js", "setTimeout(() => { throw Error('thrown'); }, 0); setTimeout(() => { Promise.reject(Error('first')); Promise.reject(Error('second')); }, 0);");
        std::string blob;
        std::string zip;
        std::string error;
        EQUALS(writer.Build(nullptr, blob) && Framework::Utils::Package::Open(blob, nullptr, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "twice.zip", Framework::Utils::Vfs::ResourcePath("twice"), error), true);
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            std::string reported;
            int stopped = 0;
            Framework::Logging::GetInstance()->PauseLogging(false);
            Framework::Logging::GetInstance()->RecordLines(100);
            manager.AddOnScriptError([&](const std::string &, const std::string &message) {
                reported += message.find("thrown") != std::string::npos ? "thrown " : message.find("first") != std::string::npos ? "first " : message.find("second") != std::string::npos ? "second " : "other ";
            });
            manager.AddOnResourceError([&](const std::string &, const std::string &) {
                ++stopped;
            });
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            for (int i = 0; i < 4; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                engine.Tick();
            }
            STREQUALS(reported.c_str(), "thrown first second ");
            // Lines are recorded on the logging thread.
            size_t lines        = 0;
            size_t repeated     = 0;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            do {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                lines    = 0;
                repeated = 0;
                for (const char *text : {"thrown", "first", "second"}) {
                    bool truncated    = false;
                    const size_t with = Framework::Logging::GetInstance()->GetRecords(10, [text](const Framework::Logging::LogRecord &line) {
                        return line.message.find(text) != std::string::npos;
                    }, truncated).size();
                    lines += with > 0 ? 1 : 0;
                    repeated += with > 1 ? 1 : 0;
                }
            } while (lines < 3 && std::chrono::steady_clock::now() < deadline);
            EQUALS(lines, size_t {3});
            EQUALS(repeated, size_t {0});
            Framework::Logging::GetInstance()->RecordLines(0);
            Framework::Logging::GetInstance()->PauseLogging(true);
            EQUALS(stopped, 1);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("twice.zip");
    });
    IT("spares a client resource restarted while its last run's error waited", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        const auto mount = [&](const std::string &name, const std::string &script) {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", R"({"name":")" + name + R"(","version":"1.0.0","mafiahub":{"clientScripts":["client.js"]}})");
            writer.Add("client.js", script);
            std::string blob;
            std::string zip;
            std::string error;
            return writer.Build(nullptr, blob) && Framework::Utils::Package::Open(blob, nullptr, zip, error) && vfs.MountMemory(std::move(zip), name + ".zip", Framework::Utils::Vfs::ResourcePath(name), error);
        };
        EQUALS(mount("a-fails", "setTimeout(() => { throw Error('mine'); }, 0);"), true);
        EQUALS(mount("b-restarted", "if (!globalThis.ranBefore) { globalThis.ranBefore = true; setTimeout(() => { throw Error('old'); }, 0); }"), true);
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            std::string reported;
            manager.AddOnScriptError([&](const std::string &name, const std::string &) {
                reported += name + " ";
            });
            manager.AddOnResourceError([&](const std::string &name, const std::string &) {
                if (name == "a-fails") {
                    (void)manager.RestartResource("b-restarted");
                }
            });
            EQUALS(manager.DiscoverResources(), 2u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            engine.Tick();
            STREQUALS(reported.c_str(), "a-fails b-restarted ");
            EQUALS(manager.GetResourceState("b-restarted") == Framework::Scripting::ResourceState::Running, true);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("a-fails.zip");
        vfs.Unmount("b-restarted.zip");
    });
    IT("keeps a module's require valid after its resource is restarted", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);

        const auto mount = [&](int version) {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"stale\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", "globalThis.staleRequire ||= require; globalThis.staleLoads = (globalThis.staleLoads || 0) + 1; require('./helper');");
            writer.Add("helper.js", "module.exports = " + std::to_string(version) + ";");
            std::string blob, zip, error;
            if (!writer.Build(nullptr, blob) || !Framework::Utils::Package::Open(blob, nullptr, zip, error)) {
                return false;
            }
            vfs.Unmount("stale.zip");
            return vfs.MountMemory(std::move(zip), "stale.zip", Framework::Utils::Vfs::ResourcePath("stale"), error);
        };

        EQUALS(mount(1), true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            EQUALS(engine.Execute("if (typeof staleRequire !== 'function' || staleLoads !== 1) throw Error('setup');"), true);

            EQUALS(static_cast<bool>(manager.StopResource("stale")), true);
            EQUALS(mount(2), true);
            EQUALS(static_cast<bool>(manager.StartResource("stale")), true);

            // Churn allocations so a dangling record would likely be overwritten.
            EQUALS(engine.Execute("for (let i = 0; i < 2000; ++i) { try { require('./missing-' + i); } catch (e) {} }"), true);
            EQUALS(engine.Execute("if (staleRequire('./helper') !== 2) throw Error('stale require did not load the current helper');"), true);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("stale.zip");
    });
    IT("attributes promises to their resource without re-reading the stack", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"spinner\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", "globalThis.spin = async (n) => { for (let i = 0; i < n; ++i) { await null; } return n; }; globalThis.spun = 0;");
            std::string blob, zip, error;
            EQUALS(writer.Build(nullptr, blob), true);
            EQUALS(Framework::Utils::Package::Open(blob, nullptr, zip, error), true);
            EQUALS(vfs.MountMemory(std::move(zip), "spinner.zip", Framework::Utils::Vfs::ResourcePath("spinner"), error), true);
        }

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);

            // Warm up: first use of a script fills whatever is cached.
            EQUALS(engine.Execute("spin(10).then(n => { spun += n; });", "/resources/spinner/client.js"), true);
            engine.Tick();

            uint64_t allocations = 0;
            {
                FrameworkTests::AllocationScope scope;
                EQUALS(engine.Execute("spin(1000).then(n => { spun += n; });", "/resources/spinner/client.js"), true);
                engine.Tick();
                allocations = scope.Count();
            }
            EQUALS(engine.Execute("if (spun !== 1010) throw Error('promises did not settle: ' + spun);"), true);
            // Measured about 22000 before the script-owner cache and about 4000 after: the bound sits between
            // the two, so a return to resolving the script path for every promise fails it.
            EQUALS(allocations < 8000, true);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("spinner.zip");
    });
    IT("finds the engine from its context, and none from a context it did not set up", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::V8Engine *ofOwn    = nullptr;
        Framework::Scripting::V8Engine *ofOther  = &engine;
        Framework::Scripting::V8Engine *ofCalled = nullptr;
        ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            ofOwn    = Framework::Scripting::V8Engine::FromContext(context);
            ofCalled = Framework::Scripting::V8Engine::FromContext(context);
            ofOther  = Framework::Scripting::V8Engine::FromContext(v8::Context::New(isolate));
        });
        EQUALS(ofOwn, &engine);
        EQUALS(ofCalled, &engine);
        EQUALS(ofOther, static_cast<Framework::Scripting::V8Engine *>(nullptr));
        engine.Shutdown();
    });

    IT("fires client timers due in one pass in the order they were created", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        // Created a, b, c, d; due b, d, c, a.
        EQUALS(engine.Execute("globalThis.order = []; setTimeout(() => order.push('a'), 10); setTimeout(() => order.push('b'), 0); setInterval(() => order.push('c'), 5); setTimeout(() => order.push('d'), 1);"), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        engine.Tick();
        EQUALS(engine.Execute("if (order.join('') !== 'abcd') throw Error('first pass: ' + order.join(''));"), true);

        // A re-armed interval keeps its place: e is due before c's next turn and still runs after it.
        EQUALS(engine.Execute("setTimeout(() => order.push('e'), 0);"), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        engine.Tick();
        EQUALS(engine.Execute("if (order.join('') !== 'abcdce') throw Error('second pass: ' + order.join(''));"), true);
        engine.Shutdown();
    });
    IT("skips a client timer cancelled earlier in the pass and stops an interval that cancels itself", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.log = []; let turns = 0;"
                              "const a = setTimeout(() => { log.push('a'); clearTimeout(b); clearTimeout(a); clearTimeout(0); clearTimeout(123456); }, 0);"
                              "const b = setTimeout(() => log.push('b'), 0);"
                              "const i = setInterval(() => { log.push('i'); if (++turns === 2) clearInterval(i); }, 1);"
                              "const c = setTimeout(() => log.push('c'), 0);"),
            true);
        for (int pass = 0; pass < 4; ++pass) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            engine.Tick();
        }
        EQUALS(engine.Execute("if (log.join('') !== 'aici') throw Error('ran: ' + log.join(''));"), true);
        engine.Shutdown();
    });
    IT("stops a client interval cancelled later in the pass it ran in", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.log = []; const i = setInterval(() => log.push('i'), 1); setTimeout(() => { log.push('c'); clearInterval(i); }, 0);"), true);
        for (int pass = 0; pass < 3; ++pass) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            engine.Tick();
        }
        EQUALS(engine.Execute("if (log.join('') !== 'ic') throw Error('ran: ' + log.join(''));"), true);
        engine.Shutdown();
    });
    IT("leaves a client timer added by a callback for the next pass", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.log = []; setTimeout(() => { log.push('outer'); setTimeout(() => log.push('inner'), 0); setInterval(() => log.push('tick'), 1); }, 0); setTimeout(() => log.push('last'), 0);"), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        engine.Tick();
        EQUALS(engine.Execute("if (log.join() !== 'outer,last') throw Error('first pass: ' + log.join());"), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        engine.Tick();
        EQUALS(engine.Execute("if (log.join() !== 'outer,last,inner,tick') throw Error('second pass: ' + log.join());"), true);
        engine.Shutdown();
    });
    IT("re-arms a client interval from the end of its callback, once however late it ran", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.fired = 0; setInterval(() => ++fired, 300);"), true);
        // At least one period and most of a second have gone by; however many more, the pass runs it once.
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto beforeFirst = std::chrono::steady_clock::now();
        engine.Tick();
        const auto afterFirst = std::chrono::steady_clock::now();
        EQUALS(engine.Execute("if (fired !== 1) throw Error('first pass: ' + fired);"), true);

        // It was re-armed somewhere between those two times, so it is due between one period after each. Counted from
        // its scheduled time it would be due about 100 ms after the first pass, or already. Every expectation is
        // taken from the clock around a pass, never from how long a sleep was meant to last: a pass that ended
        // before the period did must not have run it, one that began after it must have, once, and one that
        // straddles the end may have done either, and is where the next period is then counted from.
        const auto period  = std::chrono::milliseconds(300);
        const auto giveUp  = afterFirst + std::chrono::seconds(30);
        const auto firedIs = [&engine](int count) {
            return engine.Execute("if (fired !== " + std::to_string(count) + ") throw Error('fired: ' + fired);");
        };
        auto earliest  = beforeFirst;
        auto latest    = afterFirst;
        int fired      = 1;
        bool sawSecond = false;
        bool wrong     = false;
        while (!sawSecond && !wrong && std::chrono::steady_clock::now() < giveUp) {
            const auto before = std::chrono::steady_clock::now();
            engine.Tick();
            const auto after = std::chrono::steady_clock::now();
            if (after < earliest + period) {
                wrong = !firedIs(fired);
            }
            else if (before >= latest + period) {
                wrong     = !firedIs(fired + 1);
                sawSecond = true;
            }
            else if (firedIs(fired + 1)) {
                ++fired;
                earliest = before;
                latest   = after;
            }
            else {
                wrong = !firedIs(fired);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        EQUALS(wrong, false);
        EQUALS(sawSecond, true);
        engine.Shutdown();
    });
    IT("runs the rest of a pass after a client timer throws, and re-arms a throwing interval", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.log = []; setTimeout(() => log.push(1), 0); setTimeout(() => { log.push(2); throw Error('once'); }, 0); setInterval(() => { log.push('i'); throw Error('each time'); }, 1); setTimeout(() => log.push(3), 0);"), true);
        for (int pass = 0; pass < 2; ++pass) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            engine.Tick();
        }
        EQUALS(engine.Execute("if (log.join('') !== '12i3i') throw Error('ran: ' + log.join(''));"), true);
        engine.Shutdown();
    });
    IT("stops a resource's client timers when one of them clears or stops the resource", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        const auto mount = [&](const std::string &name, const std::string &script) {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", script);
            std::string blob, zip, error;
            if (!writer.Build(nullptr, blob) || !Framework::Utils::Package::Open(blob, nullptr, zip, error)) return false;
            return vfs.MountMemory(std::move(zip), name + ".zip", Framework::Utils::Vfs::ResourcePath(name), error);
        };
        // Started in name order, so the pass runs a-clearer, b-stopper, c-bystander.
        EQUALS(mount("a-clearer", "globalThis.cleared = []; setTimeout(() => { throw Error('thrown, then cleared'); }, 0); setInterval(() => { cleared.push('interval'); endResource('a-clearer', false); }, 1); setTimeout(() => cleared.push('timeout'), 0);"), true);
        EQUALS(mount("b-stopper", "globalThis.stopped = []; setInterval(() => { stopped.push('interval'); endResource('b-stopper', true); }, 1); setTimeout(() => stopped.push('timeout'), 0);"), true);
        EQUALS(mount("c-bystander", "globalThis.bystander = 0; setInterval(() => ++bystander, 1);"), true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            struct Hosts {
                Framework::Scripting::V8Engine *engine;
                Framework::Scripting::ResourceManager *manager;
            } hosts {&engine, &manager};
            {
                v8::Locker locker(engine.GetIsolate());
                v8::Isolate::Scope isolateScope(engine.GetIsolate());
                v8::HandleScope handleScope(engine.GetIsolate());
                v8::Local<v8::Context> context = engine.GetContext();
                v8::Context::Scope contextScope(context);
                const auto endResource = [](const v8::FunctionCallbackInfo<v8::Value> &args) {
                    auto *hosts = static_cast<Hosts *>(args.Data().As<v8::External>()->Value());
                    v8::String::Utf8Value name(args.GetIsolate(), args[0]);
                    if (args[1]->IsTrue()) {
                        (void)hosts->manager->StopResource(*name);
                    }
                    else {
                        hosts->engine->ClearResourceTimers(*name);
                    }
                };
                v8::Local<v8::Function> function = v8::Function::New(context, endResource, v8::External::New(engine.GetIsolate(), &hosts)).ToLocalChecked();
                context->Global()->Set(context, v8::String::NewFromUtf8Literal(engine.GetIsolate(), "endResource"), function).Check();
            }
            EQUALS(manager.DiscoverResources(), 3u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            Framework::Logging::GetInstance()->PauseLogging(false);
            Framework::Logging::GetInstance()->RecordLines(100);
            for (int pass = 0; pass < 3; ++pass) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                engine.Tick();
            }
            // What it threw before is told all the same. Lines are recorded on the logging thread.
            size_t told         = 0;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (told == 0 && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                bool truncated = false;
                told           = Framework::Logging::GetInstance()->GetRecords(10, [](const Framework::Logging::LogRecord &line) {
                    return line.message.find("thrown, then cleared") != std::string::npos;
                }, truncated).size();
            }
            Framework::Logging::GetInstance()->RecordLines(0);
            Framework::Logging::GetInstance()->PauseLogging(true);
            EQUALS(told, size_t {1});
            EQUALS(engine.Execute("if (cleared.join() !== 'interval') throw Error('cleared: ' + cleared.join());"), true);
            EQUALS(engine.Execute("if (stopped.join() !== 'interval') throw Error('stopped: ' + stopped.join());"), true);
            EQUALS(engine.Execute("if (bystander !== 3) throw Error('bystander: ' + bystander);"), true);
            static_cast<void>(manager.StopAll());
        }
        engine.Shutdown();
        vfs.Unmount("a-clearer.zip");
        vfs.Unmount("b-stopper.zip");
        vfs.Unmount("c-bystander.zip");
    });
    IT("refuses client timers past the limit until a pass has dropped the cancelled ones", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.ids = []; for (let i = 0; i < " + std::to_string(Framework::Scripting::V8Engine::kMaxTimers) + "; ++i) ids.push(setTimeout(() => {}, 1e6));"
                              "if (ids[0] !== 1 || ids.at(-1) !== ids.length) throw Error('ids: ' + ids[0] + ' to ' + ids.at(-1));"
                              "if (setTimeout(() => {}, 0) !== 0 || setInterval(() => {}, 1) !== 0) throw Error('accepted past the limit');"),
            true);
        // A cancelled timer holds its place until the next pass.
        EQUALS(engine.Execute("clearTimeout(ids[0]); clearTimeout(ids[1]); if (setTimeout(() => {}, 1e6) !== 0) throw Error('accepted before the pass');"), true);
        engine.Tick();
        // Ids go on from the last one given: a refused timer took none, and a freed one is not given again.
        EQUALS(engine.Execute("const next = setTimeout(() => {}, 1e6); if (next !== ids.length + 1) throw Error('after the pass: ' + next);"), true);
        EQUALS(engine.Execute("const second = setTimeout(() => {}, 1e6), third = setTimeout(() => {}, 1e6); if (second !== ids.length + 2 || third !== 0) throw Error('room for two: ' + second + ', ' + third);"), true);

        EQUALS(engine.ResetContext(), true);
        EQUALS(engine.Execute("const first = setTimeout(() => {}, 1e6); if (first !== 1) throw Error('after a reset: ' + first);"), true);
        engine.Shutdown();
    });
    IT("finds the due client timer without visiting the pending ones", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("globalThis.fired = 0; for (let i = 0; i < 4000; ++i) setTimeout(() => {}, 1e6); setTimeout(() => ++fired, 0);"), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        engine.Tick();
        EQUALS(engine.Execute("if (fired !== 1) throw Error('fired: ' + fired);"), true);
        EQUALS(engine.GetLastTimerVisits() <= 2, true);
        engine.Tick();
        EQUALS(engine.GetLastTimerVisits() <= 1, true);
        engine.Shutdown();
    });
    IT("keeps every member of the five value types as a client script saw it", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector2, eval).c_str(), "");
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector3, eval).c_str(), "");
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector4, eval).c_str(), "");
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kQuaternion, eval).c_str(), "");
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kColor, eval).c_str(), "");
        engine.Shutdown();
    });
    IT("converts the value types by value at a client native bound with v8pp", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kNatives, ClientValueClasses::Eval(engine)).c_str(), "");
        // Registered again in the same context, the classes are the same ones.
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);
        STREQUALS(eval("globalThis.before = new Vector3(1, 2, 3); globalThis.Before = Vector3; 0").c_str(), "0");
        ClientValueClasses::Install(engine);
        STREQUALS(eval("[Vector3 === Before, before instanceof Vector3, Native.byValue(before), Native.make() instanceof Before].join()").c_str(), "true,true,6,true");
        engine.Shutdown();
    });
    IT("gives a vector or a RangeError, never an empty handle, to a client script at the stack's limit", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);
        STREQUALS(eval(ValueClassesTest::kAtStackLimit).c_str(), "ok");
        STREQUALS(eval("Native.makeMany().length").c_str(), "3");
        engine.Shutdown();
    });
    IT("gives a replaced client context value types of its own", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);
        STREQUALS(eval("Vector3.prototype.old = 1; Native.make().old").c_str(), "1");

        EQUALS(engine.ResetContext(), true);
        ClientValueClasses::Install(engine);
        STREQUALS(eval("[typeof Vector3, String(new Vector3(1, 2, 3).old), String(Native.make().old), Native.make() instanceof Vector3, Native.byValue(new Vector3(1, 2, 3))].join()").c_str(), "function,undefined,undefined,true,6");
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kNatives, eval).c_str(), "");
        engine.Shutdown();

        // And an engine after that one, whose isolate may sit where the last one did.
        Framework::Scripting::V8Engine next;
        EQUALS(next.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(next);
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector3, ClientValueClasses::Eval(next)).c_str(), "");
        next.Shutdown();
    });
    IT("builds a value type as the replaced client context's class before anything installs it there", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);
        STREQUALS(eval("Native.make() instanceof Vector3").c_str(), "true");

        EQUALS(engine.ResetContext(), true);
        ClientValueClasses::In(engine, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "early"), Framework::Scripting::Builtins::Vector3::NewInstance(isolate, glm::vec3(2.0f, 3.0f, 6.0f))).Check();
        });
        ClientValueClasses::Install(engine);
        STREQUALS(eval("[early instanceof Vector3, early.length, Native.byValue(early)].join()").c_str(), "true,7,11");
        engine.Shutdown();
    });
    IT("gives a client script the same object each time for the same entity", {
        ClientEntityWrap::World world;
        EQUALS(world.streamed, true);
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);

        ClientEntityWrap::Give(engine, world.id, "a");
        STREQUALS(eval("a.mine = 'kept'; String(a.id)").c_str(), std::to_string(world.id).c_str());
        ClientEntityWrap::Give(engine, world.id, "b");
        STREQUALS(eval("[a === b, b.mine].join()").c_str(), "true,kept");
        engine.Shutdown();
    });
    IT("gives a replaced client context an entity object of its own, without what the last one's scripts set", {
        ClientEntityWrap::World world;
        EQUALS(world.streamed, true);
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);

        ClientEntityWrap::Give(engine, world.id, "a");
        STREQUALS(eval("a.mine = 'kept'; a.mine").c_str(), "kept");
        bool same = true;
        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Value> before;
            {
                v8::Context::Scope contextScope(engine.GetContext());
                before = Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, world.id);
            }
            EQUALS(engine.ResetContext(), true);
            v8::Context::Scope contextScope(engine.GetContext());
            same = before->StrictEquals(Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, world.id));
        }
        EQUALS(same, false);
        ClientEntityWrap::Give(engine, world.id, "a");
        ClientEntityWrap::Give(engine, world.id, "b");
        STREQUALS(eval("[typeof a.mine, a === b].join()").c_str(), "undefined,true");
        engine.Shutdown();
    });
    IT("runs no microtask of the script's while C++ builds a value outside any call", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);
        const ValueClassesTest::Eval eval = ClientValueClasses::Eval(engine);
        STREQUALS(eval("globalThis.ran = 0; 0").c_str(), "0");

        std::string during;
        bool built = false;
        ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            // Queued from here, so no call of a script ends between the queueing and the build.
            v8::Local<v8::Value> task = v8::Script::Compile(context, v8::String::NewFromUtf8Literal(isolate, "(() => { ++ran; })")).ToLocalChecked()->Run(context).ToLocalChecked();
            isolate->EnqueueMicrotask(task.As<v8::Function>());
            const bool vector     = !Framework::Scripting::Builtins::Vector3::NewInstance(isolate, glm::vec3(1.0f, 2.0f, 3.0f)).IsEmpty();
            const bool quaternion = !Framework::Scripting::Builtins::Quaternion::NewInstance(isolate, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)).IsEmpty();
            const bool color      = !Framework::Scripting::Builtins::Color::NewInstance(isolate, glm::vec4(1.0f)).IsEmpty();
            built                 = vector && quaternion && color;
            v8::String::Utf8Value ran(isolate, context->Global()->Get(context, v8::String::NewFromUtf8Literal(isolate, "ran")).ToLocalChecked());
            during = *ran;
        });
        EQUALS(built, true);
        STREQUALS(during.c_str(), "0");
        // Held back, not lost: the next pass runs it.
        engine.Tick();
        STREQUALS(eval("ran").c_str(), "1");
        engine.Shutdown();
    });
    IT("runs no microtask of the script's while C++ reads a value outside any call", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        ClientValueClasses::Install(engine);

        // The microtask is C++ and writes here, so asking whether it ran calls nothing of V8's.
        bool ran = false;
        bool afterRead = true, afterTransfer = true, afterInstance = true, afterRefused = true, afterAccessor = true, afterCall = false;
        bool read = false, transferred = false, instance = false, kind = false, refused = false, accessor = false;
        int getterRuns = 0;
        ClientValueClasses::In(engine, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            const v8::Local<v8::Object> vector = Framework::Scripting::Builtins::Vector3::NewInstance(isolate, glm::vec3(1.0f, 2.0f, 3.0f));
            const v8::Local<v8::Value> broken  = v8::Script::Compile(context, v8::String::NewFromUtf8Literal(isolate, "(() => { const v = new Vector3(1, 2, 3); v.y = 'up'; return v; })()")).ToLocalChecked()->Run(context).ToLocalChecked();
            isolate->EnqueueMicrotask(
                [](void *data) {
                    *static_cast<bool *>(data) = true;
                },
                &ran);

            double components[Framework::Scripting::Builtins::ValueClasses::kMaxComponents] = {};
            read      = Framework::Scripting::Builtins::ValueClasses::Read(isolate, vector, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3, components) && components[2] == 3.0;
            afterRead = ran;

            transferred   = Framework::Scripting::Builtins::ValueClasses::ReadForTransfer(isolate, vector, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3, components);
            afterTransfer = ran;

            instance      = Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, vector, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3);
            kind          = Framework::Scripting::Builtins::ValueClasses::KindOf(isolate, vector) == Framework::Scripting::Builtins::ValueClasses::Kind::Vector3;
            afterInstance = ran;

            // The refusal throws, which is one more way out of V8.
            {
                v8::TryCatch thrown(isolate);
                refused = !Framework::Scripting::Builtins::ValueClasses::Read(isolate, broken, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3, components) && thrown.HasCaught();
            }
            afterRefused = ran;

            // A component a script made an accessor of is script, run by the read at no depth.
            const v8::Local<v8::Value> watched = v8::Script::Compile(context, v8::String::NewFromUtf8Literal(isolate, "globalThis.gets = 0; (() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'y', {get() { ++gets; return 5; }, enumerable: true, configurable: true}); return v; })()")).ToLocalChecked()->Run(context).ToLocalChecked();
            // That call of script ran the microtask, as the last check below expects of one: asked again.
            ran = false;
            isolate->EnqueueMicrotask(
                [](void *data) {
                    *static_cast<bool *>(data) = true;
                },
                &ran);
            accessor      = Framework::Scripting::Builtins::ValueClasses::ReadForTransfer(isolate, watched.As<v8::Object>(), Framework::Scripting::Builtins::ValueClasses::Kind::Vector3, components) && components[1] == 5.0;
            afterAccessor = ran;
            getterRuns    = static_cast<int>(context->Global()->Get(context, v8::String::NewFromUtf8Literal(isolate, "gets")).ToLocalChecked()->Int32Value(context).FromMaybe(-1));

            // And a call of script that ends here does run it: the checks above could have seen it.
            static_cast<void>(v8::Script::Compile(context, v8::String::NewFromUtf8Literal(isolate, "0")).ToLocalChecked()->Run(context));
            afterCall = ran;
        });
        EQUALS(read, true);
        EQUALS(transferred, true);
        EQUALS(instance, true);
        EQUALS(kind, true);
        EQUALS(refused, true);
        EQUALS(afterRead, false);
        EQUALS(afterTransfer, false);
        EQUALS(afterInstance, false);
        EQUALS(afterRefused, false);
        EQUALS(accessor, true);
        EQUALS(getterRuns > 0, true);
        EQUALS(afterAccessor, false);
        EQUALS(afterCall, true);
        engine.Shutdown();
    });

});

int main() {
    UNIT_CREATE("FrameworkClientScriptingTests");
    Framework::Logging::GetInstance()->PauseLogging(true);
    UNIT_MODULE(client_scripting);
    UNIT_MODULE(fonts);
    UNIT_MODULE(frames);
    UNIT_MODULE(voice_player_volume);
#ifdef _WIN32
    UNIT_MODULE(keybinds);
#endif
    return UNIT_RUN();
}
