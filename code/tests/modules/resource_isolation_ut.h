/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// Uses TestManagerHelper from resource_manager_ut.h, included before this file.
#include "scripting/builtins/messages.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"

#include "node_test_helpers.h"
#include "resource_manager_ut.h"

#include <v8pp/class.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>

namespace ResourceIsolationTest {
    static void WriteResource(const std::string &name, const std::string &script, const std::string &exports = "") {
        TestManagerHelper::CreateTestResource(name, "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"server\":\"main.js\",\"exports\":[" + exports + "]}}");
        TestManagerHelper::CreateTestScript(name, "main.js", script);
    }

    // Ticks the engine the way the server does (message replies included) until `key` is recorded or time runs out.
    static bool TickUntilRecorded(Framework::Scripting::NodeEngine &engine, const std::string &key, int timeoutMs = 2000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            {
                v8::Isolate *isolate = engine.GetIsolate();
                v8::Locker locker(isolate);
                v8::Isolate::Scope isolateScope(isolate);
                v8::HandleScope handleScope(isolate);
                v8::Local<v8::Context> context = engine.GetContext();
                v8::Context::Scope contextScope(context);
                Framework::Scripting::Builtins::Messages::ProcessPendingResponses(isolate, context);
            }
            if (TestManagerHelper::Recorded().contains(key)) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

    // A native type a resource wraps, counting the live instances.
    struct Probe {
        static inline int alive = 0;
        Probe() {
            ++alive;
        }
        ~Probe() {
            --alive;
        }
    };

    static std::map<v8::Isolate *, std::unique_ptr<v8pp::class_<Probe>>> &ProbeClasses() {
        static std::map<v8::Isolate *, std::unique_ptr<v8pp::class_<Probe>>> classes;
        return classes;
    }

    static void InstallProbe(v8::Isolate *isolate, v8::Local<v8::Context> context) {
        auto &cls = ProbeClasses()[isolate];
        cls       = std::make_unique<v8pp::class_<Probe>>(isolate);
        cls->ctor<>();
        context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "Probe"), cls->js_function_template()->GetFunction(context).ToLocalChecked()).Check();
    }

    // The manager __stop(name) stops resources through, as a project binding might.
    static Framework::Scripting::ResourceManager *&StopTarget() {
        static Framework::Scripting::ResourceManager *manager = nullptr;
        return manager;
    }

    static void InstallStop(v8::Isolate *isolate, v8::Local<v8::Context> context) {
        auto stop = [](const v8::FunctionCallbackInfo<v8::Value> &info) {
            v8::String::Utf8Value name(info.GetIsolate(), info[0]);
            static_cast<void>(StopTarget()->StopResource(*name ? *name : ""));
        };
        context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "__stop"), v8::Function::New(context, stop).ToLocalChecked()).Check();
    }

    static std::uintmax_t FileSize(const std::filesystem::path &path) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        return ec ? 0 : size;
    }
} // namespace ResourceIsolationTest

MODULE(resource_isolation, {
    IT("stops a resource's worker threads when the resource stops", {
        TestManagerHelper::Cleanup();
        const auto heartbeat = std::filesystem::temp_directory_path() / "fw_resource_worker_heartbeat.txt";
        std::filesystem::remove(heartbeat);
        const std::string path = heartbeat.generic_string();
        ResourceIsolationTest::WriteResource("worker-owner", "const { Worker } = require('node:worker_threads');"
                                                             "globalThis.worker = new Worker(\"const fs = require('node:fs'); setInterval(() => fs.appendFileSync('" + path + "', '.'), 5);\", { eval: true });");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("worker-owner"), true);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (ResourceIsolationTest::FileSize(heartbeat) < 5 && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(ResourceIsolationTest::FileSize(heartbeat) >= 5, true);

        // No resourceStop handler terminates it: stopping the resource is enough.
        EQUALS((bool)manager.StopResource("worker-owner"), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto sizeAfterStop = ResourceIsolationTest::FileSize(heartbeat);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        EQUALS(ResourceIsolationTest::FileSize(heartbeat), sizeAfterStop);

        std::filesystem::remove(heartbeat);
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("stops a resource's timers and closes its servers when the resource stops", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("ticker", R"(
            let ticks = 0;
            setInterval(() => __record('ticks', ++ticks), 2);
            const server = require('node:http').createServer();
            server.on('error', (error) => __record('listenError', 1));
            // Any free port at first, then the same one again.
            server.listen(__recorded('port'), '127.0.0.1', () => {
                __record('port', server.address().port);
                __record('listening', __recorded('listening') + 1);
            });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        TestManagerHelper::Recorded()["listening"] = 0;
        TestManagerHelper::Recorded()["port"]      = 0;
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("ticker"), true);
        EQUALS(ResourceIsolationTest::TickUntilRecorded(engine, "ticks"), true);
        const auto listenDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (TestManagerHelper::RecordedValue("listening") < 1 && std::chrono::steady_clock::now() < listenDeadline) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(TestManagerHelper::RecordedValue("listening"), 1);

        EQUALS((bool)manager.StopResource("ticker"), true);
        const int32_t ticksAtStop = TestManagerHelper::RecordedValue("ticks");
        for (int i = 0; i < 20; ++i) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(TestManagerHelper::RecordedValue("ticks"), ticksAtStop);

        // The port came back with the runtime: a fresh start listens on it again.
        EQUALS((bool)manager.StartResource("ticker"), true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (TestManagerHelper::RecordedValue("listening") < 2 && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(TestManagerHelper::RecordedValue("listening"), 2);
        EQUALS(TestManagerHelper::RecordedValue("listenError"), -1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("tells listeners about a runtime before it is disposed", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("short-lived", "");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        v8::Isolate *disposed  = nullptr;
        bool aliveWhenNotified = false;
        engine.AddRuntimeDisposingListener([&](v8::Isolate *isolate) {
            disposed          = isolate;
            aliveWhenNotified = isolate->IsInUse();
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("short-lived"), true);
        v8::Isolate *resourceIsolate = engine.GetResourceRuntime("short-lived")->GetIsolate();

        EQUALS((bool)manager.StopResource("short-lived"), true);
        EQUALS(disposed == resourceIsolate, true);
        EQUALS(aliveWhenNotified, true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("frees the native objects a resource wrapped when it stops", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("prober", "globalThis.kept = [new Probe(), new Probe(), new Probe()];");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager, ResourceIsolationTest::InstallProbe);
        engine.AddRuntimeDisposingListener([](v8::Isolate *isolate) { ResourceIsolationTest::ProbeClasses().erase(isolate); });
        ResourceIsolationTest::Probe::alive = 0;
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("prober"), true);
        EQUALS(ResourceIsolationTest::Probe::alive, 3);

        // Still referenced from the resource's globals, so no collection frees them: only the teardown can.
        EQUALS((bool)manager.StopResource("prober"), true);
        EQUALS(ResourceIsolationTest::Probe::alive, 0);

        engine.Shutdown();
        ResourceIsolationTest::ProbeClasses().clear();
        TestManagerHelper::Cleanup();
    });

    IT("gives every resource its own globals", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("globals-first", "globalThis.shared = 'first';");
        ResourceIsolationTest::WriteResource("globals-second", "__record('sawShared', typeof globalThis.shared === 'undefined' ? 0 : 1);");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("globals-first"), true);
        EQUALS((bool)manager.StartResource("globals-second"), true);
        EQUALS(TestManagerHelper::RecordedValue("sawShared"), 0);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("delivers events across resources, with callbacks and async handlers", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("shop", R"(
            Events.on('price', (item, answer) => answer(item.cost * 2));
            Events.on('restock', async () => { await new Promise((resolve) => setTimeout(resolve, 10)); __record('restocked', 1); });
        )");
        ResourceIsolationTest::WriteResource("customer", R"(
            Events.on('resourceStart', (name) => {
                if (name !== 'customer') return;
                Events.emit('price', { cost: 21 }, (value) => __record('price', value));
                Events.emit('restock').then(() => __record('restockSettled', __recorded('restocked')));
            });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("shop"), true);
        EQUALS((bool)manager.StartResource("customer"), true);

        EQUALS(TestManagerHelper::RecordedValue("price"), 42);
        EQUALS(ResourceIsolationTest::TickUntilRecorded(engine, "restockSettled"), true);
        EQUALS(TestManagerHelper::RecordedValue("restockSettled"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("hands out exports as copies whose functions call home", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("bank", R"(
            const state = { balance: 10 };
            Exports.register('api', { state, deposit(amount) { state.balance += amount; return state.balance; } });
            Events.on('audit', () => __record('balance', state.balance));
        )", "\"api\"");
        ResourceIsolationTest::WriteResource("teller", R"(
            const api = Exports.get('bank', 'api');
            __record('deposited', api.deposit(5));
            api.state.balance = 1000;
            Events.emit('audit');
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("bank"), true);
        EQUALS((bool)manager.StartResource("teller"), true);

        EQUALS(TestManagerHelper::RecordedValue("deposited"), 15);
        // The teller changed its copy; the bank's own state only moved through deposit().
        EQUALS(TestManagerHelper::RecordedValue("balance"), 15);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("answers a message request from another resource", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("echo", "Messages.handle('next', (payload, reply) => reply({ n: payload.n + 1 }));");
        ResourceIsolationTest::WriteResource("asker", "Messages.request('echo', 'next', { n: 1 }).then((answer) => __record('answer', answer.n), () => __record('answer', -100));");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("echo"), true);
        EQUALS((bool)manager.StartResource("asker"), true);

        EQUALS(ResourceIsolationTest::TickUntilRecorded(engine, "answer"), true);
        EQUALS(TestManagerHelper::RecordedValue("answer"), 2);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("attributes an uncaught error to the resource it came from", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("faulty", "setTimeout(() => { throw new Error('boom'); }, 1);");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("faulty"), true);

        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (errors.empty() && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            errors = engine.DrainPendingErrors();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(errors.size(), 1u);
        STREQUALS(errors[0].resourceName.c_str(), "faulty");
        EQUALS(errors[0].errorMessage.contains("boom"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("recreates an errored Node runtime before its scheduled restart", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("recovering", R"({"name":"recovering","version":"1.0.0","mafiahub":{"server":"main.js","exports":["version"],"errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("recovering", "helper.js", "module.exports = 1;");
        TestManagerHelper::CreateTestScript("recovering", "main.js", R"(
            globalThis.oldRuntime = true;
            __record('loads', __recorded('loads') + 1);
            Exports.register('version', require('./helper'));
            let beats = 0;
            setInterval(() => __record('oldBeats', ++beats), 1);
            Events.on('probe', () => __record('oldHandler', 1));
            setTimeout(() => { throw Error('restart recovery fixture'); }, 1);
        )");
        ResourceIsolationTest::WriteResource("bystander", "let beats = 0; setInterval(() => __record('bystanderBeats', ++beats), 1);");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("bystander"), true);
        EQUALS((bool)manager.StartResource("recovering"), true);
        EQUALS(TestManagerHelper::RecordedValue("loads"), 0);

        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto errorDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (errors.empty() && std::chrono::steady_clock::now() < errorDeadline) {
            engine.Tick();
            errors = engine.DrainPendingErrors();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(errors.size(), 1u);
        STREQUALS(errors[0].resourceName.c_str(), "recovering");
        // The server drains native errors after the Node tick has unwound.
        manager.HandleResourceRuntimeError(errors[0].resourceName, errors[0].errorMessage);
        EQUALS(manager.GetResourceState("recovering") == Framework::Scripting::ResourceState::Error, true);
        EQUALS(engine.GetResourceRuntime("recovering") == nullptr, true);

        // Both entry-point and helper changes must be seen, and the next runtime
        // must not inherit globals or callbacks from the one that failed.
        TestManagerHelper::CreateTestScript("recovering", "helper.js", "module.exports = 2;");
        TestManagerHelper::CreateTestScript("recovering", "main.js", R"(
            __record('loads', __recorded('loads') + 1);
            __record('freshGlobals', typeof oldRuntime === 'undefined' ? 1 : 0);
            Exports.register('version', require('./helper'));
            let beats = 0;
            setInterval(() => __record('newBeats', ++beats), 1);
            Events.on('probe', () => __record('newHandler', 1));
        )");
        const auto restartDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!manager.IsResourceRunning("recovering") && std::chrono::steady_clock::now() < restartDeadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("recovering"), true);
        EQUALS(TestManagerHelper::RecordedValue("loads"), 1);
        EQUALS(TestManagerHelper::RecordedValue("freshGlobals"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "recovering", "Exports.get('recovering', 'version')"), 2);
        EQUALS(TestManagerHelper::EvalInt(engine, "Events.emit('probe'); 1"), 1);
        EQUALS(TestManagerHelper::RecordedValue("oldHandler"), -1);
        EQUALS(TestManagerHelper::RecordedValue("newHandler"), 1);
        const auto oldBeats = TestManagerHelper::RecordedValue("oldBeats");
        const auto bystanderBeats = TestManagerHelper::RecordedValue("bystanderBeats");
        EQUALS(ResourceIsolationTest::TickUntilRecorded(engine, "newBeats"), true);
        for (int i = 0; i < 10; ++i) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(TestManagerHelper::RecordedValue("oldBeats"), oldBeats);
        EQUALS(TestManagerHelper::RecordedValue("bystanderBeats") > bystanderBeats, true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("retires default-stop error work and exports while continue keeps its runtime", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("stopping", R"(
            Exports.register('revive', () => __record('resurrection', 1));
            let beats = 0;
            setInterval(() => __record('stoppedBeats', ++beats), 1);
            Events.on('probe', () => __record('stoppedHandler', 1));
            setTimeout(() => { throw Error('default stop fixture'); }, 1);
        )", "\"revive\"");
        TestManagerHelper::CreateTestResource("continuing", R"({"name":"continuing","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"continue"}})");
        TestManagerHelper::CreateTestScript("continuing", "main.js", "let beats = 0; setInterval(() => __record('continueBeats', ++beats), 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("continuing"), true);
        EQUALS((bool)manager.StartResource("stopping"), true);
        EQUALS(TestManagerHelper::EvalInt(engine, "globalThis.staleReviver = Exports.get('stopping', 'revive'); 1"), 1);
        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (errors.empty() && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            errors = engine.DrainPendingErrors();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(errors.size(), 1u);
        STREQUALS(errors[0].resourceName.c_str(), "stopping");
        manager.HandleResourceRuntimeError(errors[0].resourceName, errors[0].errorMessage);
        EQUALS(engine.GetResourceRuntime("stopping") == nullptr, true);
        EQUALS(TestManagerHelper::EvalInt(engine, "try { staleReviver(); 0; } catch { 1; }"), 1);
        EQUALS(TestManagerHelper::RecordedValue("resurrection"), -1);
        EQUALS(TestManagerHelper::EvalInt(engine, "Events.emit('probe'); 1"), 1);
        EQUALS(TestManagerHelper::RecordedValue("stoppedHandler"), -1);
        const auto stoppedBeats = TestManagerHelper::RecordedValue("stoppedBeats");
        const auto continueBeats = TestManagerHelper::RecordedValue("continueBeats");
        auto *continuedRuntime = engine.GetResourceRuntime("continuing");
        manager.HandleResourceRuntimeError("continuing", "continue policy fixture");
        EQUALS(engine.GetResourceRuntime("continuing") == continuedRuntime, true);
        // Still running to the rest of the server, not an errored resource whose runtime happens to live on.
        EQUALS(manager.IsResourceRunning("continuing"), true);
        for (int i = 0; i < 10; ++i) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(TestManagerHelper::RecordedValue("stoppedBeats"), stoppedBeats);
        EQUALS(TestManagerHelper::RecordedValue("continueBeats") > continueBeats, true);
        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("does not retire a runtime recovered synchronously by an error listener", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("inline-recovery", "__record('inlineLoads', __recorded('inlineLoads') + 1); Exports.register('version', __recorded('inlineLoads'));", "\"version\"");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        bool recovered = false;
        manager.AddOnResourceError([&](const std::string &name, const std::string &) {
            recovered = static_cast<bool>(manager.StartResource(name));
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("inline-recovery"), true);
        manager.HandleResourceRuntimeError("inline-recovery", "synchronous recovery fixture");
        EQUALS(recovered, true);
        EQUALS(manager.IsResourceRunning("inline-recovery"), true);
        EQUALS(TestManagerHelper::RecordedValue("inlineLoads"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "inline-recovery", "Exports.get('inline-recovery', 'version')"), 1);
        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("leaves alone a resource that a script error listener reloaded", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("reloaded", "__record('reloads', __recorded('reloads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        int added = 0;
        manager.AddOnScriptError([&](const std::string &name, const std::string &) {
            // Enough to move the listeners while they are being called.
            for (int i = 0; i < 16; ++i) {
                manager.AddOnScriptError([&added](const std::string &, const std::string &) {
                    ++added;
                });
            }
            static_cast<void>(manager.RefreshResource(name));
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("reloaded"), true);
        manager.HandleResourceRuntimeError("reloaded", "reloading fixture");
        EQUALS(manager.IsResourceRunning("reloaded"), true);
        EQUALS(TestManagerHelper::RecordedValue("reloads"), 1);
        EQUALS(added, 0);
        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("keeps a failed handler's error out of an emitter that does not await the emission", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("listener", R"(
            Events.on('left', () => { throw new Error('listener fixture'); });
            Events.on('left', async () => { throw new Error('async listener fixture'); });
        )");
        ResourceIsolationTest::WriteResource("announcer", R"(
            setTimeout(() => {
                Events.emit('left', 1);
                Events.emit('left', 2).catch((error) => __record('awaitedFailures', error instanceof AggregateError ? error.errors.length : -2));
            }, 1);
        )");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("listener"), true);
        EQUALS((bool)manager.StartResource("announcer"), true);

        // Settle both emissions, then give an unhandled rejection the ticks it would take to surface.
        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (int settledTicks = 0; settledTicks < 50 && std::chrono::steady_clock::now() < deadline;) {
            engine.Tick();
            // Handled as the server does, so an error raised against the emitter would stop it.
            for (auto &error : engine.DrainPendingErrors()) {
                manager.HandleResourceRuntimeError(error.resourceName, error.errorMessage);
                errors.push_back(std::move(error));
            }
            settledTicks += TestManagerHelper::Recorded().contains("awaitedFailures") ? 1 : 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // An emitter that waits still learns that both handlers failed.
        EQUALS(TestManagerHelper::RecordedValue("awaitedFailures"), 2);
        EQUALS(errors.size(), 0u);
        EQUALS(manager.IsResourceRunning("announcer"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("stops a resource's dependents with it when its error stops it, and tells every resource", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js","exports":["api"]}})");
        TestManagerHelper::CreateTestScript("base", "main.js", R"(
            Exports.register('api', { ping() { return 1; } });
            Events.on('resourceStop', (name) => { if (name === 'base') __record('baseCleanedUp', 1); });
            setTimeout(() => { throw new Error('base fixture'); }, 1);
        )");
        TestManagerHelper::CreateTestResource("dependent", R"({"name":"dependent","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        // As in a clean stop, the dependent can still reach what it depends on while it cleans up.
        TestManagerHelper::CreateTestScript("dependent", "main.js", R"(
            Events.on('resourceStop', (name) => {
                if (name === 'dependent') __record('dependentCleanedUp', Exports.get('base', 'api').ping());
            });
        )");
        ResourceIsolationTest::WriteResource("watcher", "Events.on('resourceStop', (name) => __record('watcherSaw_' + name, 1));");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        std::vector<std::string> stopped;
        manager.AddOnResourceStopped([&](const std::string &name) {
            stopped.push_back(name);
        });
        EQUALS(manager.DiscoverResources(), 3u);
        EQUALS((bool)manager.StartResource("watcher"), true);
        EQUALS((bool)manager.StartResource("dependent"), true);

        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (errors.empty() && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            errors = engine.DrainPendingErrors();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(errors.size(), 1u);
        STREQUALS(errors[0].resourceName.c_str(), "base");
        manager.HandleResourceRuntimeError(errors[0].resourceName, errors[0].errorMessage);

        EQUALS(manager.GetResourceState("base") == Framework::Scripting::ResourceState::Error, true);
        EQUALS(engine.GetResourceRuntime("base") == nullptr, true);
        EQUALS(manager.GetResourceState("dependent") == Framework::Scripting::ResourceState::Stopped, true);
        EQUALS(manager.IsResourceRunning("watcher"), true);
        // Every resource heard both stops, so none keeps references into them; both cleaned up after themselves.
        EQUALS(TestManagerHelper::RecordedValue("watcherSaw_dependent"), 1);
        EQUALS(TestManagerHelper::RecordedValue("watcherSaw_base"), 1);
        EQUALS(TestManagerHelper::RecordedValue("dependentCleanedUp"), 1);
        EQUALS(TestManagerHelper::RecordedValue("baseCleanedUp"), 1);
        EQUALS(stopped.size(), 2u);
        STREQUALS(stopped[0].c_str(), "dependent");
        STREQUALS(stopped[1].c_str(), "base");

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("starts the dependents a restarting resource's error stopped once it runs again", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("flaky", R"({"name":"flaky","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("flaky", "main.js", R"(
            __record('flakyLoads', __recorded('flakyLoads') + 1);
            if (__recorded('flakyLoads') === 0) setTimeout(() => { throw new Error('restart fixture'); }, 1);
        )");
        TestManagerHelper::CreateTestResource("rider", R"({"name":"rider","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"flaky"}]}})");
        TestManagerHelper::CreateTestScript("rider", "main.js", "__record('riderLoads', __recorded('riderLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("rider"), true);

        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto errorDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (errors.empty() && std::chrono::steady_clock::now() < errorDeadline) {
            engine.Tick();
            errors = engine.DrainPendingErrors();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(errors.size(), 1u);
        manager.HandleResourceRuntimeError(errors[0].resourceName, errors[0].errorMessage);
        EQUALS(manager.IsResourceRunning("rider"), false);

        const auto restartDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!manager.IsResourceRunning("rider") && std::chrono::steady_clock::now() < restartDeadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("flaky"), true);
        EQUALS(manager.IsResourceRunning("rider"), true);
        EQUALS(TestManagerHelper::RecordedValue("flakyLoads"), 1);
        EQUALS(TestManagerHelper::RecordedValue("riderLoads"), 1);
        // Still counted, so a resource that keeps failing soon after each start runs out of restarts.
        EQUALS(manager.GetResource("flaky")->GetRestartAttemptCount(), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("only logs a second error that arrives while the first one's stop waits on the dependents", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("twice", R"({"name":"twice","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("twice", "main.js", "__record('twiceLoads', __recorded('twiceLoads') + 1);");
        TestManagerHelper::CreateTestResource("follower", R"({"name":"follower","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"twice"}]}})");
        TestManagerHelper::CreateTestScript("follower", "main.js", "__record('followerLoads', __recorded('followerLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        // A client dispatches errors from inside the tick a stop pumps; this delivers one at that point.
        int twiceStops = 0;
        manager.AddOnResourceStopped([&](const std::string &name) {
            if (name == "follower" && manager.IsResourceRunning("twice")) {
                manager.HandleResourceRuntimeError("twice", "second error");
            }
            twiceStops += name == "twice" ? 1 : 0;
        });
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("follower"), true);

        manager.HandleResourceRuntimeError("twice", "first error");
        EQUALS(twiceStops, 1);
        EQUALS(manager.GetResourceState("twice") == Framework::Scripting::ResourceState::Error, true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!manager.IsResourceRunning("follower") && std::chrono::steady_clock::now() < deadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("follower"), true);
        EQUALS(TestManagerHelper::RecordedValue("followerLoads"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("keeps down a resource stopped while its restart after an error was waiting", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("retired", R"({"name":"retired","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("retired", "main.js", "__record('retiredLoads', __recorded('retiredLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("retired"), true);

        manager.HandleResourceRuntimeError("retired", "retired fixture");
        EQUALS((bool)manager.StopResource("retired"), true);
        // Past the second its restart waits for.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (std::chrono::steady_clock::now() < deadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EQUALS(manager.IsResourceRunning("retired"), false);
        EQUALS(TestManagerHelper::RecordedValue("retiredLoads"), 0);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("keeps down a resource started by hand and stopped again before its scheduled restart", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("recalled", R"({"name":"recalled","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("recalled", "main.js", "__record('recalledLoads', __recorded('recalledLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("recalled"), true);

        manager.HandleResourceRuntimeError("recalled", "recalled fixture");
        EQUALS((bool)manager.StartResource("recalled"), true);
        EQUALS((bool)manager.StopResource("recalled"), true);
        // Past the second its restart waits for.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (std::chrono::steady_clock::now() < deadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EQUALS(manager.IsResourceRunning("recalled"), false);
        EQUALS(TestManagerHelper::RecordedValue("recalledLoads"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("keeps down a resource that a start listener stops while both were due to restart", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("sooner", R"({"name":"sooner","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("sooner", "main.js", "__record('soonerLoads', __recorded('soonerLoads') + 1);");
        TestManagerHelper::CreateTestResource("later", R"({"name":"later","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("later", "main.js", "__record('laterLoads', __recorded('laterLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("sooner"), true);
        EQUALS((bool)manager.StartResource("later"), true);

        manager.HandleResourceRuntimeError("sooner", "sooner fixture");
        manager.HandleResourceRuntimeError("later", "later fixture");
        manager.AddOnResourceStarted([&manager](const std::string &name) {
            if (name == "sooner") {
                static_cast<void>(manager.StopResource("later"));
            }
        });
        // Past the second both wait for, so that one call finds both due.
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        manager.ProcessScheduledRestarts();
        EQUALS(manager.IsResourceRunning("sooner"), true);
        EQUALS(manager.IsResourceRunning("later"), false);
        EQUALS(TestManagerHelper::RecordedValue("laterLoads"), 0);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("keeps down a resource that a listener stops when it hears of its failure", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("onstop", R"({"name":"onstop","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("onstop", "main.js", "__record('onstopLoads', __recorded('onstopLoads') + 1);");
        TestManagerHelper::CreateTestResource("onerror", R"({"name":"onerror","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("onerror", "main.js", "__record('onerrorLoads', __recorded('onerrorLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("onstop"), true);
        EQUALS((bool)manager.StartResource("onerror"), true);
        bool listening = true;
        manager.AddOnResourceStopped([&](const std::string &name) {
            if (listening && name == "onstop") {
                static_cast<void>(manager.StopResource(name));
            }
        });
        manager.AddOnResourceError([&](const std::string &name, const std::string &) {
            if (listening && name == "onerror") {
                static_cast<void>(manager.StopResource(name));
            }
        });

        manager.HandleResourceRuntimeError("onstop", "onstop fixture");
        manager.HandleResourceRuntimeError("onerror", "onerror fixture");
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        manager.ProcessScheduledRestarts();
        EQUALS(manager.IsResourceRunning("onstop"), false);
        EQUALS(manager.IsResourceRunning("onerror"), false);

        // Started again, the stop is over: its next failure is followed by a restart.
        listening = false;
        EQUALS((bool)manager.StartResource("onerror"), true);
        manager.HandleResourceRuntimeError("onerror", "onerror fixture");
        EQUALS(manager.IsResourceRunning("onerror"), false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        manager.ProcessScheduledRestarts();
        EQUALS(manager.IsResourceRunning("onerror"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("restarts a resource refreshed while it waited, unless its new manifest does not ask for it", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("willing", R"({"name":"willing","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("willing", "main.js", "__record('willingLoads', __recorded('willingLoads') + 1);");
        TestManagerHelper::CreateTestResource("unwilling", R"({"name":"unwilling","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("unwilling", "main.js", "__record('unwillingLoads', __recorded('unwillingLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("willing"), true);
        EQUALS((bool)manager.StartResource("unwilling"), true);

        manager.HandleResourceRuntimeError("willing", "willing fixture");
        manager.HandleResourceRuntimeError("unwilling", "unwilling fixture");
        TestManagerHelper::CreateTestResource("unwilling", R"({"name":"unwilling","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"stop"}})");
        EQUALS((bool)manager.RefreshAll(), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        manager.ProcessScheduledRestarts();
        EQUALS(manager.IsResourceRunning("willing"), true);
        EQUALS(manager.IsResourceRunning("unwilling"), false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("stops a resource that a listener replaces while its dependents stop", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("base", "main.js", "");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("leaf"), true);
        const uint64_t firstRun = manager.GetResource("base")->GetRun();
        int refreshes           = 0;
        bool replaced           = false;
        manager.AddOnResourceStopped([&](const std::string &name) {
            if (name == "leaf" && refreshes++ == 0) {
                replaced = manager.RefreshResource("base") && manager.IsResourceRunning("base") && manager.GetResource("base")->GetRun() != firstRun;
            }
        });
        EQUALS((bool)manager.StopResource("base"), true);
        EQUALS(replaced, true);
        EQUALS(manager.IsResourceRunning("base"), false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("does not start a resource that is stopped while it starts", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("hasty", "Events.on('resourceStart', (name) => { if (name === 'hasty') __stop('hasty'); });");
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("base", "main.js", "");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager, ResourceIsolationTest::InstallStop);
        EQUALS(manager.DiscoverResources(), 3u);
        ResourceIsolationTest::StopTarget() = &manager;
        int stops                           = 0;
        manager.AddOnResourceStopped([&](const std::string &name) {
            stops += name == "hasty" ? 1 : 0;
        });
        EQUALS((bool)manager.StartResource("hasty"), false);
        EQUALS(manager.GetResourceState("hasty") == Framework::Scripting::ResourceState::Stopped, true);
        EQUALS(stops, 1);

        // Stopped while what it depends on starts, before it ran at all.
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (name == "base") {
                static_cast<void>(manager.StopResource("leaf"));
            }
        });
        EQUALS((bool)manager.StartResource("leaf"), false);
        EQUALS(manager.IsResourceRunning("base"), true);
        EQUALS(manager.IsResourceRunning("leaf"), false);
        EQUALS(manager.GetResource("leaf")->GetRun(), 0u);
        EQUALS((bool)manager.StartResource("leaf"), true);
        ResourceIsolationTest::StopTarget() = nullptr;

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("holds to a stop of a starting resource when another start of it is refused", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("base", "main.js", "");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        bool startedAgain = true;
        bool restarted    = true;
        bool stopIt       = true;
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (name == "base" && stopIt) {
                static_cast<void>(manager.StopResource("leaf"));
                startedAgain = static_cast<bool>(manager.StartResource("leaf"));
            }
            else if (name == "base") {
                restarted = static_cast<bool>(manager.RestartResource("leaf"));
            }
        });
        EQUALS((bool)manager.StartResource("leaf"), false);
        EQUALS(startedAgain, false);
        EQUALS(manager.IsResourceRunning("leaf"), false);

        // A restart that is refused stops nothing.
        stopIt = false;
        EQUALS((bool)manager.StopResource("base"), true);
        EQUALS((bool)manager.StartResource("leaf"), true);
        EQUALS(restarted, false);
        EQUALS(manager.IsResourceRunning("leaf"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("does not start a resource whose dependencies changed while they started", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("base", "main.js", "");
        TestManagerHelper::CreateTestResource("extra", R"({"name":"extra","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("extra", "main.js", "");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 3u);
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (name == "base") {
                TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"extra"}]}})");
                static_cast<void>(manager.RefreshResource("leaf"));
            }
        });
        EQUALS((bool)manager.StartResource("leaf"), false);
        EQUALS(manager.IsResourceRunning("leaf"), false);
        // Started again, it goes by its new manifest.
        EQUALS((bool)manager.StartResource("leaf"), true);
        EQUALS(manager.IsResourceRunning("extra"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("does not start a resource whose missing optional dependency became required while it started", {
        TestManagerHelper::Cleanup();
        // Its entry point throws: an optional dependency that does not start.
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("base", "main.js", "throw new Error('base fixture');");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base","optional":true}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        bool refreshed = false;
        manager.AddOnResourceError([&](const std::string &name, const std::string &) {
            if (name == "base" && !refreshed) {
                TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
                refreshed = static_cast<bool>(manager.RefreshResource("leaf"));
            }
        });
        EQUALS((bool)manager.StartResource("leaf"), false);
        EQUALS(refreshed, true);
        EQUALS(manager.IsResourceRunning("leaf"), false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("does not start a resource when one of its dependencies stops while the next one starts", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("base", "");
        ResourceIsolationTest::WriteResource("extra", "");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"},{"name":"extra"}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "__record('leafRan', 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 3u);
        bool stopped = false;
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (name == "extra" && !stopped) {
                stopped = manager.IsResourceRunning("base") && static_cast<bool>(manager.StopResource("base"));
            }
        });
        EQUALS((bool)manager.StartResource("leaf"), false);
        EQUALS(stopped, true);
        EQUALS(manager.IsResourceRunning("leaf"), false);
        EQUALS(TestManagerHelper::RecordedValue("leafRan"), -1);
        // Started again, it brings the dependency back.
        EQUALS((bool)manager.StartResource("leaf"), true);
        EQUALS(manager.IsResourceRunning("base"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("starts a resource again with the one of its lost dependencies that restarts", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("alpha", "");
        TestManagerHelper::CreateTestResource("beta", R"({"name":"beta","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("beta", "main.js", "");
        ResourceIsolationTest::WriteResource("gamma", "");
        TestManagerHelper::CreateTestResource("leaf", R"({"name":"leaf","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"alpha"},{"name":"beta"},{"name":"gamma"}]}})");
        TestManagerHelper::CreateTestScript("leaf", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 4u);
        bool lost = false;
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (name == "gamma" && !lost) {
                static_cast<void>(manager.StopResource("alpha"));
                manager.HandleResourceRuntimeError("beta", "beta fixture");
                lost = !manager.IsResourceRunning("alpha") && !manager.IsResourceRunning("beta");
            }
        });
        EQUALS((bool)manager.StartResource("leaf"), false);
        EQUALS(lost, true);
        // Only beta is to restart, and alpha comes first.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!manager.IsResourceRunning("leaf") && std::chrono::steady_clock::now() < deadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("beta"), true);
        EQUALS(manager.IsResourceRunning("leaf"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("keeps down a dependent that a start listener stops while the others come back", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("base", R"({"name":"base","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("base", "main.js", "");
        TestManagerHelper::CreateTestResource("one", R"({"name":"one","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        TestManagerHelper::CreateTestScript("one", "main.js", "");
        TestManagerHelper::CreateTestResource("two", R"({"name":"two","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"base"}]}})");
        TestManagerHelper::CreateTestScript("two", "main.js", "");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 3u);
        EQUALS((bool)manager.StartResource("one"), true);
        EQUALS((bool)manager.StartResource("two"), true);
        manager.HandleResourceRuntimeError("base", "base fixture");
        bool stopped = false;
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (!stopped && (name == "one" || name == "two")) {
                stopped           = true;
                const char *other = name == "one" ? "two" : "one";
                static_cast<void>(manager.StopResource(other));
                // Which is no start.
                static_cast<void>(manager.RefreshResource(other));
            }
        });
        EQUALS((bool)manager.StartResource("base"), true);
        // Whichever came back first keeps the other down.
        EQUALS(manager.IsResourceRunning("one") != manager.IsResourceRunning("two"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("brings the dependents back with a resource started by hand before its scheduled restart, and does not restart it again", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("early", R"({"name":"early","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("early", "main.js", "__record('earlyLoads', __recorded('earlyLoads') + 1);");
        TestManagerHelper::CreateTestResource("kept", R"({"name":"kept","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"early"}]}})");
        TestManagerHelper::CreateTestScript("kept", "main.js", "__record('keptLoads', __recorded('keptLoads') + 1);");
        TestManagerHelper::CreateTestResource("dropped", R"({"name":"dropped","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"early"}]}})");
        TestManagerHelper::CreateTestScript("dropped", "main.js", "__record('droppedLoads', __recorded('droppedLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 3u);
        EQUALS((bool)manager.StartResource("kept"), true);
        EQUALS((bool)manager.StartResource("dropped"), true);

        manager.HandleResourceRuntimeError("early", "early fixture");
        EQUALS(manager.GetResourceState("early") == Framework::Scripting::ResourceState::Error, true);
        // Stopped again while it is down: it stays down when what it depends on comes back.
        EQUALS((bool)manager.StopResource("dropped"), true);
        EQUALS((bool)manager.StartResource("early"), true);
        EQUALS(manager.IsResourceRunning("kept"), true);
        EQUALS(manager.IsResourceRunning("dropped"), false);

        // The restart it had scheduled finds it running and leaves it, and its dependents, alone.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (std::chrono::steady_clock::now() < deadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EQUALS(TestManagerHelper::RecordedValue("earlyLoads"), 1);
        EQUALS(TestManagerHelper::RecordedValue("keptLoads"), 1);
        EQUALS(manager.IsResourceRunning("dropped"), false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("keeps the dependents waiting when a start listener stops the resource again", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("relapse", R"({"name":"relapse","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("relapse", "main.js", "__record('relapseLoads', __recorded('relapseLoads') + 1);");
        TestManagerHelper::CreateTestResource("patient", R"({"name":"patient","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"relapse"}]}})");
        TestManagerHelper::CreateTestScript("patient", "main.js", "__record('patientLoads', __recorded('patientLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        bool relapse = false;
        manager.AddOnResourceStarted([&](const std::string &name) {
            if (name == "relapse" && relapse) {
                relapse = false;
                manager.HandleResourceRuntimeError("relapse", "failed again as it started");
            }
        });
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("patient"), true);

        manager.HandleResourceRuntimeError("relapse", "first failure");
        EQUALS(manager.IsResourceRunning("patient"), false);

        // Stopped again by its own start listener: its dependent is not started against it, and still waits.
        relapse = true;
        static_cast<void>(manager.StartResource("relapse"));
        EQUALS(manager.IsResourceRunning("relapse"), false);
        EQUALS(manager.IsResourceRunning("patient"), false);

        EQUALS((bool)manager.StartResource("relapse"), true);
        EQUALS(manager.IsResourceRunning("patient"), true);
        EQUALS(TestManagerHelper::RecordedValue("patientLoads"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("only logs an error for a resource an earlier error already stopped", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("retired", "// empty script");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        int reported = 0;
        manager.AddOnResourceError([&reported](const std::string &, const std::string &) {
            ++reported;
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("retired"), true);

        manager.HandleResourceRuntimeError("retired", "first error");
        manager.HandleResourceRuntimeError("retired", "queued behind the first");
        EQUALS(reported, 1);
        EQUALS(manager.GetResourceState("retired") == Framework::Scripting::ResourceState::Error, true);
        STREQUALS(manager.GetResource("retired")->GetErrorMessage().c_str(), "first error");

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("tells an error from a runtime that has since been replaced from one of the runtime running now", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("replaced", "setTimeout(() => { throw new Error('old runtime fixture'); }, 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("replaced"), true);

        std::vector<Framework::Scripting::NodeEngine::PendingUncaughtError> errors;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (errors.empty() && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            errors = engine.DrainPendingErrors();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(errors.size(), 1u);
        EQUALS(engine.IsFromCurrentRuntime(errors[0]), true);

        EQUALS((bool)manager.RestartResource("replaced"), true);
        EQUALS(engine.IsFromCurrentRuntime(errors[0]), false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("starts a resource's dependents again when an error listener recovers it", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("revived", "__record('revivedLoads', __recorded('revivedLoads') + 1);");
        TestManagerHelper::CreateTestResource("leaner", R"({"name":"leaner","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"revived"}]}})");
        TestManagerHelper::CreateTestScript("leaner", "main.js", "__record('leanerLoads', __recorded('leanerLoads') + 1);");
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        manager.AddOnResourceError([&](const std::string &name, const std::string &) {
            static_cast<void>(manager.StartResource(name));
        });
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("leaner"), true);

        manager.HandleResourceRuntimeError("revived", "recovered fixture");
        EQUALS(manager.IsResourceRunning("revived"), true);
        EQUALS(manager.IsResourceRunning("leaner"), true);
        EQUALS(TestManagerHelper::RecordedValue("revivedLoads"), 1);
        EQUALS(TestManagerHelper::RecordedValue("leanerLoads"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("stops only the resource that calls process.exit(), not the server", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("quitter", "setTimeout(() => { process.exit(3); __record('afterExit', 1); }, 1);");
        ResourceIsolationTest::WriteResource("bystander", "let beats = 0; setInterval(() => __record('beats', ++beats), 1);");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("quitter"), true);
        EQUALS((bool)manager.StartResource("bystander"), true);

        // With Node's default handler, process.exit() would end this test process here.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (manager.IsResourceRunning("quitter") && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("quitter"), false);
        EQUALS(engine.GetResourceRuntime("quitter") == nullptr, true);
        EQUALS(TestManagerHelper::RecordedValue("afterExit"), -1);

        const int32_t beats = TestManagerHelper::RecordedValue("beats");
        const auto beatDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (TestManagerHelper::RecordedValue("beats") == beats && std::chrono::steady_clock::now() < beatDeadline) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(TestManagerHelper::RecordedValue("beats") > beats, true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fails to start a resource that calls process.exit() while it loads, and leaves no runtime behind", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("early-quitter", "process.exit(0); __record('afterExit', 1);");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("early-quitter"), false);
        engine.Tick();
        EQUALS(manager.IsResourceRunning("early-quitter"), false);
        EQUALS(engine.GetResourceRuntime("early-quitter") == nullptr, true);
        EQUALS(TestManagerHelper::RecordedValue("afterExit"), -1);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("closes the files a resource opened when it stops", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("opener", "__record('fd', require('node:fs').openSync(__filename, 'r'));");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("opener"), true);
        const int32_t fd = TestManagerHelper::RecordedValue("fd");
        EQUALS(fd > 2, true);

        // Checked from another resource: the descriptor belongs to Node's C runtime, which on Windows is not this one.
        ResourceIsolationTest::WriteResource("fd-checker", "try { require('node:fs').fstatSync(" + std::to_string(fd) + "); __record('open', 1); } catch (e) { __record('open', 0); }");
        EQUALS(manager.DiscoverResources() >= 1u, true);
        EQUALS((bool)manager.StartResource("fd-checker"), true);
        EQUALS(TestManagerHelper::RecordedValue("open"), 1);
        EQUALS((bool)manager.StopResource("fd-checker"), true);

        EQUALS((bool)manager.StopResource("opener"), true);
        EQUALS((bool)manager.StartResource("fd-checker"), true);
        EQUALS(TestManagerHelper::RecordedValue("open"), 0);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("does not copy back what a handler in another resource returns", {
        TestManagerHelper::Cleanup();
        // A Node timer links back to itself, so it cannot be copied; the emitter never needed it.
        ResourceIsolationTest::WriteResource("scheduler", "Events.on('schedule', () => setTimeout(() => __record('fired', 1), 1));");
        ResourceIsolationTest::WriteResource("planner", R"(
            Events.on('resourceStart', (name) => {
                if (name !== 'planner') return;
                Events.emit('schedule').then(() => __record('scheduled', 1), () => __record('scheduled', 0));
            });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("scheduler"), true);
        EQUALS((bool)manager.StartResource("planner"), true);

        EQUALS(ResourceIsolationTest::TickUntilRecorded(engine, "scheduled"), true);
        EQUALS(TestManagerHelper::RecordedValue("scheduled"), 1);
        EQUALS(ResourceIsolationTest::TickUntilRecorded(engine, "fired"), true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("sandboxes every resource's runtime when the engine is sandboxed", {
        Framework::Scripting::NodeEngineOptions options;
        options.sandboxed = true;
        Framework::Scripting::NodeEngine engine(options);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.CreateResourceRuntime("boxed"), true);
        STREQUALS(NodeTest::Eval(*engine.GetResourceRuntime("boxed"), "try { require('node:fs'); 'loaded' } catch (e) { e.message }").c_str(), "Module 'node:fs' is not available in sandbox mode");

        engine.DestroyResourceRuntime("boxed");
        engine.Shutdown();
    });
    IT("frees a resource stopped by another resource's event handler only once the dispatch is over", {
        TestManagerHelper::Cleanup();
        // The emission snapshots both handlers; the first stops the second's resource while the snapshot still holds it.
        ResourceIsolationTest::WriteResource("stopper", "Events.on('probe', () => __stop('stopped'));");
        ResourceIsolationTest::WriteResource("stopped", "Events.on('probe', () => {});");
        ResourceIsolationTest::WriteResource("prober", "Events.on('resourceStart', (name) => { if (name === 'prober') { Events.emit('probe'); __record('emitReturned', 1); } });");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        ResourceIsolationTest::StopTarget() = &manager;
        TestManagerHelper::RegisterEvents(engine, manager, ResourceIsolationTest::InstallStop);
        // Freed while the emission still ran, the snapshot would release its handle into a disposed isolate.
        bool disposed               = false;
        bool disposedDuringDispatch = false;
        engine.AddRuntimeDisposingListener([&](v8::Isolate *) {
            disposed               = true;
            disposedDuringDispatch = TestManagerHelper::RecordedValue("emitReturned") != 1;
        });
        EQUALS(manager.DiscoverResources(), 3u);
        EQUALS((bool)manager.StartResource("stopper"), true);
        EQUALS((bool)manager.StartResource("stopped"), true);
        EQUALS((bool)manager.StartResource("prober"), true);

        // Stopped at once, freed once nothing runs: StartResource ticks the engine while it waits for resourceStart.
        EQUALS(manager.IsResourceRunning("stopped"), false);
        engine.Tick();
        EQUALS(disposed, true);
        EQUALS(disposedDuringDispatch, false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        ResourceIsolationTest::StopTarget() = nullptr;
        TestManagerHelper::Cleanup();
    });

    IT("frees the emissions a stopped resource was still waiting on", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("hanger", "Events.on('hang', () => new Promise(() => {})); Events.emit('hang');");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        const size_t before = Framework::Scripting::Builtins::Events::GetWaitingEmissionCount();
        EQUALS((bool)manager.StartResource("hanger"), true);
        EQUALS(Framework::Scripting::Builtins::Events::GetWaitingEmissionCount(), before + 1);

        EQUALS((bool)manager.StopResource("hanger"), true);
        EQUALS(Framework::Scripting::Builtins::Events::GetWaitingEmissionCount(), before);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
    IT("finishes stopping a resource that calls process.exit() from its own resourceStop handler", {
        TestManagerHelper::Cleanup();
        // The second handler's promise can only settle in the runtime that just exited: the stop must not wait on it.
        ResourceIsolationTest::WriteResource("stop-quitter", R"(
            Events.on('resourceStop', async (name) => { if (name === 'stop-quitter') { await null; process.exit(0); } });
            Events.on('resourceStop', async (name) => { if (name === 'stop-quitter') await new Promise((resolve) => setTimeout(resolve, 50)); });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("stop-quitter"), true);

        const auto began = std::chrono::steady_clock::now();
        static_cast<void>(manager.StopResource("stop-quitter"));
        const auto took = std::chrono::steady_clock::now() - began;
        EQUALS(took < std::chrono::milliseconds(config.resourceStopTimeoutMs / 2), true);
        engine.Tick();
        EQUALS(manager.IsResourceRunning("stop-quitter"), false);
        EQUALS(engine.GetResourceRuntime("stop-quitter") == nullptr, true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("stops a resource that calls process.exit() while its resourceStart is settling", {
        TestManagerHelper::Cleanup();
        // It holds an export in its runtime: freeing the runtime under the start would leave the resource holding a
        // handle into a disposed isolate.
        ResourceIsolationTest::WriteResource("start-quitter", "Exports.register('api', { ready: true }); Events.on('resourceStart', async (name) => { if (name === 'start-quitter') { await null; process.exit(0); } });", "\"api\"");
        ResourceIsolationTest::WriteResource("bystander", "let beats = 0; setInterval(() => __record('beats', ++beats), 1);");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("bystander"), true);
        static_cast<void>(manager.StartResource("start-quitter"));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((manager.IsResourceRunning("start-quitter") || engine.GetResourceRuntime("start-quitter") != nullptr) && std::chrono::steady_clock::now() < deadline) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("start-quitter"), false);
        EQUALS(engine.GetResourceRuntime("start-quitter") == nullptr, true);

        // The rest of the server carries on, and the resource can start again.
        const int32_t beats = TestManagerHelper::RecordedValue("beats");
        for (int i = 0; i < 20 && TestManagerHelper::RecordedValue("beats") == beats; ++i) {
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(TestManagerHelper::RecordedValue("beats") > beats, true);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
});
