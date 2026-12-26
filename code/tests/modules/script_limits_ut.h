/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

// Uses TestManagerHelper from resource_manager_ut.h and WriteResource from resource_isolation_ut.h.
#include "resource_isolation_ut.h"
#include "resource_manager_ut.h"

#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"
#include "scripting/script_gate.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// What a resource may use before it is stopped. The scripts that run too long do end by themselves, after a time no
// limit here is near: a limit that does not work fails its test instead of hanging the run.
namespace ScriptLimitsTest {
    constexpr const char *kBystander = "let beats = 0; setInterval(() => __record('beats', ++beats), 1); Events.on('poke', () => __record('poked', 1));";

    // spin(ms) computes for that long.
    constexpr const char *kSpin = "const spin = (ms) => { const end = Date.now() + ms; while (Date.now() < end); };\n";

    constexpr size_t kMiB = size_t {1024} * 1024;

    struct Rig {
        Framework::Scripting::NodeEngine engine;
        std::unique_ptr<Framework::Scripting::ResourceManager> manager;
        std::vector<std::string> scriptErrors;

        explicit Rig(const Framework::Scripting::ScriptLimits &limits, std::function<void(v8::Isolate *, v8::Local<v8::Context>)> extra = {}) {
            engine.SetLimits(limits);
            // The warnings are not what is tested, and most of these scripts would earn one.
            engine.GetMonitor().SetSlowThresholdMs(0.0);
            static_cast<void>(engine.Init());
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = TestManagerHelper::GetTestResourcePath();
            manager              = std::make_unique<Framework::Scripting::ResourceManager>(&engine, config);
            TestManagerHelper::RegisterEvents(engine, *manager, std::move(extra));
            manager->AddOnScriptError([this](const std::string &name, const std::string &error) {
                scriptErrors.push_back(name + ": " + error);
            });
            static_cast<void>(manager->DiscoverResources());
        }

        ~Rig() {
            static_cast<void>(manager->StopAll());
            engine.Shutdown();
            manager.reset();
            TestManagerHelper::Cleanup();
        }

        bool Start(const char *name) {
            return static_cast<bool>(manager->StartResource(name));
        }

        // Ticks as the server does, uncaught errors and restarts included.
        template <typename Done>
        bool TickUntil(Done done, int timeoutMs = 5000) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            while (!done()) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return false;
                }
                engine.Tick();
                for (const auto &error : engine.DrainPendingErrors()) {
                    manager->HandleResourceRuntimeError(error.resourceName, error.errorMessage);
                }
                manager->ProcessScheduledRestarts();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return true;
        }

        bool TickUntilStopped(const char *name) {
            return TickUntil([&] {
                return !manager->IsResourceRunning(name);
            });
        }

        bool StillBeats() {
            const int32_t beats = TestManagerHelper::RecordedValue("beats");
            return TickUntil([&] {
                return TestManagerHelper::RecordedValue("beats") > beats;
            });
        }

        int TimesReported(const std::string &text) const {
            return static_cast<int>(std::ranges::count_if(scriptErrors, [&](const std::string &error) {
                return error.find(text) != std::string::npos;
            }));
        }

        bool Reported(const std::string &text) const {
            return TimesReported(text) > 0;
        }
    };

    inline Framework::Scripting::ScriptLimits Time(int ms) {
        Framework::Scripting::ScriptLimits limits;
        limits.timeMs = ms;
        return limits;
    }

    inline Framework::Scripting::ScriptLimits Heap(size_t bytes) {
        Framework::Scripting::ScriptLimits limits;
        limits.heapBytes = bytes;
        return limits;
    }

    inline Framework::Scripting::ScriptLimits Workers(int count) {
        Framework::Scripting::ScriptLimits limits;
        limits.workers = count;
        return limits;
    }

    // A tick that takes the world from the script once, and keeps it for `held`.
    struct OneLongTick final: Framework::Scripting::ScriptGate {
        std::chrono::milliseconds held {0};
        std::atomic<bool> wanted {false};
        std::atomic<int> parked {0};

        bool OnScriptThread() const override {
            return true;
        }
        void EnterFromOutside() override {}
        void LeaveFromOutside() override {}
        void Post(fu2::unique_function<void()> task) override {
            task();
        }
        void Run(fu2::unique_function<void()> task) override {
            task();
        }
        bool SafePointWanted() const override {
            return wanted;
        }
        void OnSafePoint() override {
            wanted = false;
            ++parked;
            std::this_thread::sleep_for(held);
        }
    };

    inline void WriteManifest(const std::string &name, const std::string &behavior, const std::string &script) {
        TestManagerHelper::CreateTestResource(name, R"({"name":")" + name + R"(","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":")" + behavior + "\"}}");
        TestManagerHelper::CreateTestScript(name, "main.js", script);
    }
} // namespace ScriptLimitsTest

MODULE(script_limits, {
    IT("stops the resource whose timer never returns, and no other", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("looper", std::string(ScriptLimitsTest::kSpin) + "setTimeout(() => { spin(3000); __record('returned', 1); }, 1);");
        ResourceIsolationTest::WriteResource("bystander", ScriptLimitsTest::kBystander);
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("bystander"), true);
        EQUALS(rig.Start("looper"), true);

        EQUALS(rig.TickUntilStopped("looper"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
        EQUALS(rig.manager->GetResourceState("looper") == Framework::Scripting::ResourceState::Error, true);
        EQUALS(rig.engine.GetResourceRuntime("looper") == nullptr, true);
        EQUALS(rig.Reported("looper: Runtime error: a script ran for more than 400 ms"), true);
        EQUALS(rig.StillBeats(), true);
    });

    IT("stops a resource whose promises never let it return", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("awaiter", "setTimeout(async () => { const end = Date.now() + 3000; while (Date.now() < end) await null; __record('returned', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("awaiter"), true);
        EQUALS(rig.TickUntilStopped("awaiter"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
    });

    IT("stops a resource whose loop V8 would compile without an interrupt check", {
        TestManagerHelper::Cleanup();
        // The limit leaves V8 the time to optimise the loop.
        ResourceIsolationTest::WriteResource("filler", "setTimeout(() => { for (let i = 0; i < 1e7; i++) new Array(1000).fill(i + 0.5); __record('returned', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(1000));
        EQUALS(rig.Start("filler"), true);
        EQUALS(rig.TickUntilStopped("filler"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
        EQUALS(rig.Reported("a script ran for more than 1000 ms"), true);
    });

    IT("wakes and stops a resource that blocks in Atomics.wait", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("waiter", "setTimeout(() => { Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 3000); __record('returned', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("waiter"), true);
        EQUALS(rig.TickUntilStopped("waiter"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
    });

    IT("fails the start of a resource that never finishes loading, saying why", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("heavy", std::string(ScriptLimitsTest::kSpin) + "spin(3000); __record('returned', 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        const auto started = rig.manager->StartResource("heavy");
        EQUALS((bool)started, false);
        EQUALS(started.GetError().find("a script ran for more than 400 ms") != std::string::npos, true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
        rig.engine.Tick();
        EQUALS(rig.engine.GetResourceRuntime("heavy") == nullptr, true);
    });

    IT("throws in the resource that called the one it stops, which carries on", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("callee", std::string(ScriptLimitsTest::kSpin) + "Exports.register('api', { hang() { spin(3000); return 1; } });", "\"api\"");
        ResourceIsolationTest::WriteResource("caller", R"(
            setTimeout(() => {
                try { Exports.get('callee', 'api').hang(); __record('outcome', 0); }
                catch (error) { __record('outcome', error.message.includes('stopped during the call') ? 1 : 2); }
            }, 1);
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("callee"), true);
        EQUALS(rig.Start("caller"), true);
        EQUALS(rig.TickUntilStopped("callee"), true);
        EQUALS(TestManagerHelper::RecordedValue("outcome"), 1);
        EQUALS(rig.manager->IsResourceRunning("caller"), true);
    });

    IT("stops a resource called back by the one it called, which carries on", {
        TestManagerHelper::Cleanup();
        // entangled -> middle -> entangled: the innermost frame is the one that hangs.
        ResourceIsolationTest::WriteResource("entangled", std::string(ScriptLimitsTest::kSpin) + R"(
            Events.on('inner', () => spin(3000));
            setTimeout(() => { Events.emit('outer'); }, 1);
        )");
        ResourceIsolationTest::WriteResource("middle", "Events.on('outer', () => { Events.emit('inner'); __record('middleReturned', 1); });");
        ResourceIsolationTest::WriteResource("bystander", ScriptLimitsTest::kBystander);
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("bystander"), true);
        EQUALS(rig.Start("middle"), true);
        EQUALS(rig.Start("entangled"), true);
        EQUALS(rig.TickUntilStopped("entangled"), true);
        EQUALS(TestManagerHelper::RecordedValue("middleReturned"), 1);
        EQUALS(rig.manager->IsResourceRunning("middle"), true);
        EQUALS(rig.StillBeats(), true);
    });

    IT("counts the handlers a resource runs of its own in the time of what raised them", {
        TestManagerHelper::Cleanup();
        // No handler is over the limit; what the timer runs through them is.
        ResourceIsolationTest::WriteResource("slicer", std::string(ScriptLimitsTest::kSpin) + "const done = () => __record('returned', 1); Events.on('slice', () => spin(150)); setTimeout(() => { for (let i = 0; i < 12; i++) Events.emit('slice'); done(); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(500));
        EQUALS(rig.Start("slicer"), true);
        EQUALS(rig.TickUntilStopped("slicer"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
        EQUALS(rig.Reported("a script ran for more than 500 ms"), true);
    });

    IT("stops a resource that hangs in a handler of an event it raised itself", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("echo", std::string(ScriptLimitsTest::kSpin) + "const done = () => __record('returned', 1); Events.on('self', () => spin(3000)); Events.on('self', () => {}); setTimeout(() => { Events.emit('self'); done(); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("echo"), true);
        EQUALS(rig.TickUntilStopped("echo"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
    });

    IT("stops a resource that hangs in the handler of a message it sent itself", {
        for (const char *verb : {"request", "send"}) {
            TestManagerHelper::Cleanup();
            ResourceIsolationTest::WriteResource("diarist", std::string(ScriptLimitsTest::kSpin) + "Messages.handle('note', () => spin(3000)); setTimeout(() => { Messages." + verb + "('diarist', 'note', 1); __record('returned', 1); }, 1);");
            ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
            EQUALS(rig.Start("diarist"), true);
            EQUALS(rig.TickUntilStopped("diarist"), true);
            EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
            EQUALS(rig.Reported("a script ran for more than 400 ms"), true);
        }
    });

    IT("stops a resource whose handler throws what never ends turning into text", {
        for (const char *raise : {"Messages.request('spiteful', 'note', 1)", "Messages.send('spiteful', 'note', 1)", "Events.emit('note')", "Events.emitLocal('note')"}) {
            TestManagerHelper::Cleanup();
            ResourceIsolationTest::WriteResource("spiteful", std::string(ScriptLimitsTest::kSpin) + R"(
                const done = () => __record('returned', 1);
                const fail = () => { throw { toString() { spin(3000); return 'x'; } }; };
                Messages.handle('note', fail); Events.on('note', fail); Events.onLocal('note', fail);
                setTimeout(() => { )" + raise + "; done(); }, 1);");
            ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
            EQUALS(rig.Start("spiteful"), true);
            EQUALS(rig.TickUntilStopped("spiteful"), true);
            EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
        }
    });

    IT("names the limit when a resource reaches it in an asynchronous resourceStart, once", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("sleeper", std::string(ScriptLimitsTest::kSpin) + "Events.on('resourceStart', async (name) => { if (name !== 'sleeper') return; await new Promise((resolve) => setTimeout(resolve, 5)); spin(3000); });");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("sleeper"), false);
        rig.engine.Tick();
        EQUALS(rig.engine.GetResourceRuntime("sleeper") == nullptr, true);
        EQUALS(rig.TimesReported("a script ran for more than 400 ms"), 1);
    });

    IT("fails the start of a resource that reaches a limit while another one's handler of it is awaited", {
        TestManagerHelper::Cleanup();
        // Its own start is over: only the greeter, whose promise the limit does not touch, keeps it waiting.
        ScriptLimitsTest::WriteManifest("greeted", "restart", std::string(ScriptLimitsTest::kSpin) + "setTimeout(() => spin(3000), 5);");
        ResourceIsolationTest::WriteResource("greeter", "Events.on('resourceStart', async (name) => { if (name === 'greeted') await new Promise((resolve) => setTimeout(resolve, 800)); });");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("greeter"), true);
        EQUALS(rig.Start("greeted"), false);
        EQUALS(rig.manager->GetResourceState("greeted") == Framework::Scripting::ResourceState::Error, true);
        EQUALS(rig.engine.GetResourceRuntime("greeted") == nullptr, true);
        EQUALS(rig.Reported("a script ran for more than 400 ms"), true);
        // Failing to start is no reason to restart it.
        EQUALS(rig.TickUntil([&] { return rig.manager->IsResourceRunning("greeted"); }, 1500), false);
        EQUALS(rig.manager->IsResourceRunning("greeter"), true);
    });

    IT("fails a start whose dependency reaches a limit meanwhile, and starts it again with the dependency", {
        TestManagerHelper::Cleanup();
        ScriptLimitsTest::WriteManifest("frail", "restart", std::string(ScriptLimitsTest::kSpin) + R"(
            __record('frailLoads', __recorded('frailLoads') + 1);
            if (__recorded('frailLoads') === 0) Events.on('resourceStart', (name) => { if (name === 'rider') setTimeout(() => spin(3000), 5); });
        )");
        TestManagerHelper::CreateTestResource("rider", R"({"name":"rider","version":"1.0.0","mafiahub":{"server":"main.js","resourceDependencies":[{"name":"frail"}]}})");
        TestManagerHelper::CreateTestScript("rider", "main.js", "Events.on('resourceStart', async (name) => { if (name === 'rider') await new Promise((resolve) => setTimeout(resolve, 800)); });");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("rider"), false);
        EQUALS(rig.Reported("a script ran for more than 400 ms"), true);
        EQUALS(rig.manager->IsResourceRunning("frail"), false);
        EQUALS(rig.engine.GetResourceRuntime("rider") == nullptr, true);
        EQUALS(rig.TickUntil([&] { return rig.manager->IsResourceRunning("rider"); }), true);
        EQUALS(rig.manager->IsResourceRunning("frail"), true);
    });

    IT("stops a resource whose own error text never ends, while it waits for another to stop", {
        TestManagerHelper::Cleanup();
        // Its handler's error reaches the wait as an error of the class it put in AggregateError's place.
        ResourceIsolationTest::WriteResource("sly", std::string(ScriptLimitsTest::kSpin) + R"(
            globalThis.AggregateError = class { toString() { spin(3000); return 'x'; } };
            Events.on('resourceStop', (name) => { if (name === 'other') throw new Error('sly fixture'); });
            setTimeout(() => { __stop('other'); __record('returned', 1); }, 1);
        )");
        ResourceIsolationTest::WriteResource("other", "");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400), ResourceIsolationTest::InstallStop);
        ResourceIsolationTest::StopTarget() = rig.manager.get();
        EQUALS(rig.Start("other"), true);
        EQUALS(rig.Start("sly"), true);
        EQUALS(rig.TickUntilStopped("sly"), true);
        EQUALS(TestManagerHelper::RecordedValue("returned"), -1);
        ResourceIsolationTest::StopTarget() = nullptr;
    });

    IT("refuses to replace a resource from a listener that hears of a limit while it stops", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("frail", std::string(ScriptLimitsTest::kSpin) + "Events.on('resourceStop', (name) => { if (name === 'frail') spin(3000); });");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("frail"), true);
        const Framework::Scripting::Resource *stopping = rig.manager->GetResource("frail");
        int heard                                      = 0;
        bool refreshed                                 = false;
        const Framework::Scripting::Resource *after    = nullptr;
        rig.manager->AddOnScriptError([&](const std::string &name, const std::string &) {
            if (name == "frail" && heard++ == 0) {
                refreshed = static_cast<bool>(rig.manager->RefreshResource(name));
                static_cast<void>(rig.manager->RefreshAll());
                after = rig.manager->GetResource(name);
            }
        });
        // Replacing it would free the resource this call is stopping.
        EQUALS((bool)rig.manager->StopResource("frail"), true);
        EQUALS(heard, 1);
        EQUALS(refreshed, false);
        EQUALS(after == stopping, true);
        EQUALS(rig.manager->GetResourceState("frail") == Framework::Scripting::ResourceState::Stopped, true);
        EQUALS((bool)rig.manager->RefreshResource("frail"), true);
    });

    IT("does not count the time a resource spends in the ones it calls", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("callee", std::string(ScriptLimitsTest::kSpin) + "Exports.register('api', { work() { spin(150); } });", "\"api\"");
        ResourceIsolationTest::WriteResource("caller", "setTimeout(() => { const api = Exports.get('callee', 'api'); for (let i = 0; i < 6; i++) api.work(); __record('finished', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(500));
        EQUALS(rig.Start("callee"), true);
        EQUALS(rig.Start("caller"), true);
        EQUALS(rig.TickUntil([] {
            return TestManagerHelper::Recorded().contains("finished");
        }),
            true);
        EQUALS(rig.manager->IsResourceRunning("callee"), true);
        EQUALS(rig.manager->IsResourceRunning("caller"), true);
    });

    IT("does not count the time a tick kept the world from the script", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("parked", std::string(ScriptLimitsTest::kSpin) + "setTimeout(() => { spin(1000); __record('finished', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(500));
        EQUALS(rig.Start("parked"), true);
        ScriptLimitsTest::OneLongTick gate;
        // The script's second of clock time passes while it is parked.
        gate.held = std::chrono::milliseconds(1000);
        Framework::Scripting::ScriptGate::Install(&gate);
        std::thread tick([&gate] {
            // Once the script is well into its loop.
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            gate.wanted = true;
            Framework::Scripting::RequestSafePoint();
        });
        const bool finished = rig.TickUntil([] {
            return TestManagerHelper::Recorded().contains("finished");
        });
        tick.join();
        Framework::Scripting::ScriptGate::Install(nullptr);
        EQUALS(gate.parked.load(), 1);
        EQUALS(finished, true);
        EQUALS(rig.manager->IsResourceRunning("parked"), true);
    });

    IT("does not count the time a script waits for another resource to stop", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("lingerer", "Events.on('resourceStop', (name) => name === 'lingerer' ? new Promise((resolve) => setTimeout(resolve, 1200)) : undefined);");
        ResourceIsolationTest::WriteResource("admin", "setTimeout(() => { __stop('lingerer'); for (let i = 0; i < 1e6; i++); __record('finished', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400), ResourceIsolationTest::InstallStop);
        ResourceIsolationTest::StopTarget() = rig.manager.get();
        EQUALS(rig.Start("lingerer"), true);
        EQUALS(rig.Start("admin"), true);
        EQUALS(rig.TickUntilStopped("lingerer"), true);
        EQUALS(TestManagerHelper::RecordedValue("finished"), 1);
        EQUALS(rig.manager->IsResourceRunning("admin"), true);
        ResourceIsolationTest::StopTarget() = nullptr;
    });

    IT("lets a script run on when there is no time limit", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("patient", std::string(ScriptLimitsTest::kSpin) + "setTimeout(() => { spin(600); __record('finished', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(0));
        EQUALS(rig.Start("patient"), true);
        EQUALS(rig.TickUntil([] {
            return TestManagerHelper::Recorded().contains("finished");
        }),
            true);
        EQUALS(rig.manager->IsResourceRunning("patient"), true);
    });

    IT("starts a resource again after a limit when its errorBehavior is restart", {
        TestManagerHelper::Cleanup();
        ScriptLimitsTest::WriteManifest("phoenix", "restart", std::string(ScriptLimitsTest::kSpin) + R"(
            __record('loads', __recorded('loads') + 1);
            if (__recorded('loads') === 0) setTimeout(() => spin(3000), 1);
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("phoenix"), true);
        EQUALS(rig.TickUntilStopped("phoenix"), true);
        EQUALS(rig.TickUntil([&] {
            return rig.manager->IsResourceRunning("phoenix");
        }),
            true);
        EQUALS(TestManagerHelper::RecordedValue("loads"), 1);
    });

    IT("stops a resource at a limit even when its errorBehavior is continue", {
        TestManagerHelper::Cleanup();
        ScriptLimitsTest::WriteManifest("stubborn", "continue", std::string(ScriptLimitsTest::kSpin) + "setTimeout(() => spin(3000), 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Time(400));
        EQUALS(rig.Start("stubborn"), true);
        EQUALS(rig.TickUntilStopped("stubborn"), true);
        EQUALS(rig.manager->GetResourceState("stubborn") == Framework::Scripting::ResourceState::Error, true);
    });

    IT("stops the resource whose heap reaches the limit, and no other", {
        TestManagerHelper::Cleanup();
        // 300 MB in all, far under what V8 gives an isolate by itself.
        ResourceIsolationTest::WriteResource("leaker", R"(
            globalThis.kept = [];
            setTimeout(() => { for (let i = 0; i < 300; i++) kept.push(new Array(131072).fill(i + 0.5)); __record('leaked', 1); }, 1);
        )");
        ResourceIsolationTest::WriteResource("bystander", ScriptLimitsTest::kBystander);
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Heap(64 * ScriptLimitsTest::kMiB));
        EQUALS(rig.Start("bystander"), true);
        EQUALS(rig.Start("leaker"), true);
        EQUALS(rig.TickUntilStopped("leaker"), true);
        EQUALS(TestManagerHelper::RecordedValue("leaked"), -1);
        EQUALS(rig.engine.GetResourceRuntime("leaker") == nullptr, true);
        EQUALS(rig.Reported("leaker: Runtime error: its heap reached the limit of 64 MB"), true);
        EQUALS(rig.StillBeats(), true);
    });

    IT("stops a resource that leaks a little in every callback", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("dripper", "globalThis.kept = []; setInterval(() => { if (kept.length < 300) kept.push(new Array(131072).fill(kept.length + 0.5)); else __record('leaked', 1); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Heap(64 * ScriptLimitsTest::kMiB));
        EQUALS(rig.Start("dripper"), true);
        EQUALS(rig.TickUntilStopped("dripper"), true);
        EQUALS(TestManagerHelper::RecordedValue("leaked"), -1);
    });

    IT("fails the start of a resource that fills its heap while it loads", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("glutton", "const kept = []; for (let i = 0; i < 300; i++) kept.push(new Array(131072).fill(i + 0.5)); __record('leaked', kept.length);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Heap(64 * ScriptLimitsTest::kMiB));
        const auto started = rig.manager->StartResource("glutton");
        EQUALS((bool)started, false);
        EQUALS(started.GetError().find("its heap reached the limit of 64 MB") != std::string::npos, true);
        EQUALS(TestManagerHelper::RecordedValue("leaked"), -1);
    });

    IT("does not stop a resource for garbage it no longer holds", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("churner", "setTimeout(() => { let last; for (let i = 0; i < 300; i++) last = new Array(131072).fill(i + 0.5); __record('finished', last.length); }, 1);");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Heap(64 * ScriptLimitsTest::kMiB));
        EQUALS(rig.Start("churner"), true);
        EQUALS(rig.TickUntil([] {
            return TestManagerHelper::Recorded().contains("finished");
        }),
            true);
        EQUALS(rig.manager->IsResourceRunning("churner"), true);
    });

    IT("refuses a resource one Worker more than its limit, until one of them ends", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("spawner", R"(
            const { Worker } = require('node:worker_threads');
            const start = () => new Worker('setInterval(() => {}, 1000)', { eval: true });
            const first = start();
            start();
            try { start(); __record('third', 1); }
            catch (error) { __record('third', error.message.includes('at most 2 Workers') ? 0 : 2); }
            first.terminate().then(() => { start(); __record('replacement', 1); });
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Workers(2));
        EQUALS(rig.Start("spawner"), true);
        EQUALS(TestManagerHelper::RecordedValue("third"), 0);
        EQUALS(rig.TickUntil([] {
            return TestManagerHelper::Recorded().contains("replacement");
        }),
            true);
    });

    IT("frees the place of a Worker that died without an exit event", {
        TestManagerHelper::Cleanup();
        // Node raises no exit for a Worker that ran out of memory when nobody listens to its error.
        ScriptLimitsTest::WriteManifest("careless", "continue", R"(
            const { Worker } = require('node:worker_threads');
            const doomed = new Worker('const kept = []; for (;;) kept.push(new Array(1000).fill(kept.length + 0.5));', { eval: true, resourceLimits: { maxOldGenerationSizeMb: 16 } });
            const retry = setInterval(() => {
                if (doomed.threadId !== -1) return;
                clearInterval(retry);
                try { new Worker('setInterval(() => {}, 1000)', { eval: true }); __record('second', 1); } catch { __record('second', 0); }
            }, 5);
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Workers(1));
        EQUALS(rig.Start("careless"), true);
        EQUALS(rig.TickUntil(
                   [] {
                       return TestManagerHelper::Recorded().contains("second");
                   },
                   15000),
            true);
        EQUALS(TestManagerHelper::RecordedValue("second"), 1);
        EQUALS(rig.Reported("memory limit"), true);
    });

    IT("frees the place of a Worker whose listeners the resource removed", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("tidy", R"(
            const { Worker } = require('node:worker_threads');
            const first = new Worker('', { eval: true });
            first.removeAllListeners();
            const retry = setInterval(() => {
                if (first.threadId !== -1) return;
                clearInterval(retry);
                setTimeout(() => {
                    try { new Worker('setInterval(() => {}, 1000)', { eval: true }); __record('second', 1); } catch { __record('second', 0); }
                }, 20);
            }, 5);
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Workers(1));
        EQUALS(rig.Start("tidy"), true);
        EQUALS(rig.TickUntil([] {
            return TestManagerHelper::Recorded().contains("second");
        }),
            true);
        EQUALS(TestManagerHelper::RecordedValue("second"), 1);
    });

    IT("holds a Worker imported by an ES module to the same limit", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("importer", R"({"name":"importer","version":"1.0.0","mafiahub":{"server":"main.mjs"}})");
        TestManagerHelper::CreateTestScript("importer", "main.mjs", R"(
            import { Worker } from 'node:worker_threads';
            const start = () => new Worker('setInterval(() => {}, 1000)', { eval: true });
            start();
            try { start(); __record('second', 1); } catch { __record('second', 0); }
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Workers(1));
        EQUALS(rig.Start("importer"), true);
        EQUALS(TestManagerHelper::RecordedValue("second"), 0);
    });

    IT("bounds the heap of a Worker as the resource's own, whatever the Worker asks for", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("delegator", R"(
            const { Worker } = require('node:worker_threads');
            const report = (key, resourceLimits) => new Worker("const w = require('node:worker_threads'); w.parentPort.postMessage(w.resourceLimits.maxOldGenerationSizeMb);", { eval: true, resourceLimits })
                .on('message', (mb) => __record(key, mb));
            report('default');
            report('less', { maxOldGenerationSizeMb: 32 });
            report('more', { maxOldGenerationSizeMb: 512 });
        )");
        ScriptLimitsTest::Rig rig(ScriptLimitsTest::Heap(128 * ScriptLimitsTest::kMiB));
        EQUALS(rig.Start("delegator"), true);
        EQUALS(rig.TickUntil([] {
            return TestManagerHelper::Recorded().size() == 3;
        }),
            true);
        EQUALS(TestManagerHelper::RecordedValue("default"), 128);
        EQUALS(TestManagerHelper::RecordedValue("less"), 32);
        EQUALS(TestManagerHelper::RecordedValue("more"), 128);
    });
});
