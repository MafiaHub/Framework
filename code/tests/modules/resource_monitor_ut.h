/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// Uses TestManagerHelper from resource_manager_ut.h and WriteResource from resource_isolation_ut.h, included before.
#include "scripting/builtins/messages.h"
#include "scripting/engine_scope.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"
#include "scripting/resource_monitor.h"
#include "resource_isolation_ut.h"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace ResourceMonitorTest {
    inline const Framework::Scripting::RuntimeStats *Find(const std::vector<Framework::Scripting::RuntimeStats> &stats, const std::string &name) {
        for (const auto &runtime : stats) {
            if (runtime.name == name) {
                return &runtime;
            }
        }
        return nullptr;
    }
} // namespace ResourceMonitorTest

MODULE(resource_monitor, {
    // Keys stand in for isolates: the monitor only compares them.
    const int a       = 0;
    const int b       = 0;
    const int unknown = 0;

    IT("charges a runtime only its own time when it calls another", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        monitor.Track(&b, "b");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        monitor.Enter(&b, t0 + std::chrono::milliseconds(10));
        monitor.Leave(t0 + std::chrono::milliseconds(25));
        monitor.Leave(t0 + std::chrono::milliseconds(30));
        monitor.EndTick(t0 + std::chrono::milliseconds(30));

        const auto stats     = monitor.Snapshot();
        const auto *statsOfA = ResourceMonitorTest::Find(stats, "a");
        const auto *statsOfB = ResourceMonitorTest::Find(stats, "b");
        EQUALS((statsOfA != nullptr && statsOfB != nullptr), true);
        EQUALS(statsOfA->scriptMsPerTick, 15.0);
        EQUALS(statsOfB->scriptMsPerTick, 15.0);
    });

    IT("shows which runtime runs now, and for how long without what it called", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        monitor.Track(&b, "b");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        EQUALS(monitor.GetRunning().key == nullptr, true);
        monitor.Enter(&a, t0);
        monitor.Enter(&b, t0 + std::chrono::milliseconds(10));
        EQUALS(monitor.GetRunning().key == &b, true);
        EQUALS(monitor.RunningMs(&b, t0 + std::chrono::milliseconds(25)), 15.0);
        // Not a's to answer for while b runs.
        EQUALS(monitor.RunningMs(&a, t0 + std::chrono::milliseconds(25)), 0.0);
        monitor.Leave(t0 + std::chrono::milliseconds(25));
        EQUALS(monitor.GetRunning().key == &a, true);
        EQUALS(monitor.GetRunning().since == t0 + std::chrono::milliseconds(15), true);
        EQUALS(monitor.RunningMs(&a, t0 + std::chrono::milliseconds(30)), 15.0);
        // A runtime that goes while its frame is open is nobody's to interrupt.
        monitor.Untrack(&a);
        EQUALS(monitor.GetRunning().key == nullptr, true);
        monitor.Leave(t0 + std::chrono::milliseconds(40));
        EQUALS(monitor.GetRunning().key == nullptr, true);
    });

    IT("counts a runtime entered again within itself as one run, whatever runs between", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        monitor.Track(&b, "b");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        const auto at = [t0](int ms) {
            return t0 + std::chrono::milliseconds(ms);
        };
        monitor.Enter(&a, at(0));
        monitor.Enter(&a, at(10));
        EQUALS(monitor.RunningMs(&a, at(30)), 30.0);
        monitor.Leave(at(30));
        EQUALS(monitor.RunningMs(&a, at(35)), 35.0);
        // Through b, whose 100 ms are its own.
        monitor.Enter(&b, at(40));
        monitor.Enter(&a, at(140));
        EQUALS(monitor.RunningMs(&a, at(150)), 50.0);
        EQUALS(monitor.GetRunning().since == at(100), true);
        monitor.Leave(at(150));
        monitor.Leave(at(150));
        monitor.Leave(at(150));
        // The next run starts from nothing.
        monitor.Enter(&a, at(200));
        EQUALS(monitor.RunningMs(&a, at(205)), 5.0);
        monitor.Leave(at(205));
    });

    IT("pauses the caller while an untracked runtime runs", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        monitor.Enter(&unknown, t0 + std::chrono::milliseconds(10));
        monitor.Leave(t0 + std::chrono::milliseconds(40));
        monitor.Leave(t0 + std::chrono::milliseconds(50));
        monitor.EndTick(t0 + std::chrono::milliseconds(50));

        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->scriptMsPerTick, 20.0);
    });

    IT("averages over ticks and keeps the worst one", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        monitor.Leave(t0 + std::chrono::milliseconds(10));
        monitor.EndTick(t0 + std::chrono::milliseconds(16));
        monitor.Enter(&a, t0 + std::chrono::milliseconds(16));
        monitor.Leave(t0 + std::chrono::milliseconds(46));
        monitor.EndTick(t0 + std::chrono::milliseconds(50));

        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->scriptMsPerTick, 20.0);
        EQUALS(stats->scriptMsMaxTick, 30.0);
        EQUALS(stats->scriptSeconds, 0.04);
    });

    IT("keeps a runtime that is still executing in the tick its time ran in", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        monitor.EndTick(t0 + std::chrono::milliseconds(10));
        monitor.Leave(t0 + std::chrono::milliseconds(15));
        monitor.EndTick(t0 + std::chrono::milliseconds(20));

        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->scriptMsPerTick, 7.5);
        EQUALS(stats->scriptMsMaxTick, 10.0);
    });

    IT("stops charging a runtime untracked while it runs", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        monitor.Track(&b, "b");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        monitor.Enter(&b, t0 + std::chrono::milliseconds(10));
        monitor.Untrack(&b);
        monitor.Leave(t0 + std::chrono::milliseconds(20));
        monitor.Leave(t0 + std::chrono::milliseconds(30));
        monitor.EndTick(t0 + std::chrono::milliseconds(30));

        const auto stats = monitor.Snapshot();
        EQUALS(stats.size(), static_cast<size_t>(1));
        EQUALS(stats[0].name, std::string("a"));
        EQUALS(stats[0].scriptMsPerTick, 20.0);
    });

    IT("takes collector time per second from the recorded totals", {
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        Framework::Scripting::ResourceMonitor monitor(t0);
        monitor.Track(&a, "a");

        // A runtime's totals count from zero, so its first second is not lost: 4 ms in it, 12 in the next.
        EQUALS(monitor.SampleDue(t0 + std::chrono::seconds(1)), true);
        monitor.Record(&a, {.heapUsedBytes = 1000, .gcPauses = 3, .gcPauseMs = 4.0});
        monitor.EndTick(t0 + std::chrono::seconds(1));
        EQUALS(monitor.SampleDue(t0 + std::chrono::milliseconds(1500)), false);
        const auto firstSecond = monitor.Snapshot();
        const auto *first      = ResourceMonitorTest::Find(firstSecond, "a");
        EQUALS((first != nullptr), true);
        EQUALS(first->gcMsPerSecond, 4.0);
        monitor.Record(&a, {.heapUsedBytes = 2000, .heapLimitBytes = 4000, .gcPauses = 5, .gcPauseMs = 16.0});
        monitor.EndTick(t0 + std::chrono::seconds(2));

        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->gcMsPerSecond, 8.0);
        EQUALS(stats->gcPauses, static_cast<uint64_t>(5));
        EQUALS(stats->heapUsedBytes, static_cast<uint64_t>(2000));
        EQUALS(stats->heapLimitBytes, static_cast<uint64_t>(4000));
    });

    IT("divides collector time by the wall time a late second covered", {
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        Framework::Scripting::ResourceMonitor monitor(t0);
        monitor.Track(&a, "a");
        monitor.Record(&a, {.gcPauseMs = 10.0});
        monitor.EndTick(t0 + std::chrono::seconds(1));
        // A five-second tick: 50 ms of collection over it is 10 ms a second, as the 10 ms in the first second were.
        monitor.Record(&a, {.gcPauseMs = 60.0});
        monitor.EndTick(t0 + std::chrono::seconds(6));

        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->gcMsPerSecond, 10.0);
    });

    IT("drops what ran more than a minute of wall time ago", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        monitor.Leave(t0 + std::chrono::milliseconds(40));
        monitor.EndTick(t0 + std::chrono::seconds(1));
        // One tick that took 79 s: the 40 ms one is now older than the window.
        monitor.EndTick(t0 + std::chrono::seconds(80));

        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->scriptMsMaxTick, 0.0);
        EQUALS(stats->scriptMsPerTick, 0.0);
        EQUALS(stats->scriptSeconds, 0.04);
    });

    IT("measures a runtime's own time in a call from what it was charged", {
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        monitor.Track(&b, "b");
        monitor.SetSlowThresholdMs(15.0);
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();
        monitor.Enter(&a, t0);
        const double before = monitor.ChargedMs(&a, t0 + std::chrono::milliseconds(5));
        EQUALS(before, 5.0);
        monitor.Enter(&b, t0 + std::chrono::milliseconds(10));
        monitor.Leave(t0 + std::chrono::milliseconds(50));

        // 55 ms of wall time, 40 of them in b.
        EQUALS(monitor.ChargedMs(&a, t0 + std::chrono::milliseconds(60)) - before, 15.0);
        EQUALS(monitor.ReportOwnTime(&a, "handler for", "x", before, t0 + std::chrono::milliseconds(60)), Framework::Scripting::ResourceMonitor::SlowOutcome::Logged);
        EQUALS(monitor.ReportOwnTime(&a, "handler for", "y", monitor.ChargedMs(&a, t0 + std::chrono::milliseconds(60)), t0 + std::chrono::milliseconds(70)), Framework::Scripting::ResourceMonitor::SlowOutcome::Under);
        EQUALS(monitor.ChargedMs(&unknown, t0 + std::chrono::milliseconds(70)), 0.0);
    });

    IT("logs slow work once per period and suppresses the repeats in between", {
        using Outcome = Framework::Scripting::ResourceMonitor::SlowOutcome;
        Framework::Scripting::ResourceMonitor monitor;
        monitor.Track(&a, "a");
        monitor.SetSlowThresholdMs(50.0);
        const auto t0 = Framework::Scripting::ResourceMonitor::Clock::now();

        EQUALS(monitor.ReportIfSlow(&a, "handler for", "playerConnect", 49.0, t0), Outcome::Under);
        EQUALS(monitor.ReportIfSlow(&a, "handler for", "playerConnect", 60.0, t0), Outcome::Logged);
        EQUALS(monitor.ReportIfSlow(&a, "handler for", "playerConnect", 70.0, t0 + std::chrono::seconds(1)), Outcome::Suppressed);
        EQUALS(monitor.ReportIfSlow(&a, "handler for", "playerDisconnect", 70.0, t0 + std::chrono::seconds(1)), Outcome::Logged);
        EQUALS(monitor.ReportIfSlow(&a, "handler for", "playerConnect", 80.0, t0 + std::chrono::seconds(11)), Outcome::Logged);
        EQUALS(monitor.ReportIfSlow(&unknown, "handler for", "playerConnect", 70.0, t0), Outcome::Under);
        const auto snapshot = monitor.Snapshot();
        const auto *stats   = ResourceMonitorTest::Find(snapshot, "a");
        EQUALS((stats != nullptr), true);
        EQUALS(stats->slowReports, static_cast<uint64_t>(4));

        monitor.SetSlowThresholdMs(0.0);
        EQUALS(monitor.ReportIfSlow(&a, "handler for", "playerConnect", 1000.0, t0 + std::chrono::seconds(30)), Outcome::Under);
    });

    IT("charges each resource for its own script when one calls another", {
        TestManagerHelper::Cleanup();
        // Busy-waits on performance.now(), so each burn is at least as long as asked whatever the build: Date.now() is
        // whole milliseconds, and a 20 ms burn on it can end after 19.
        ResourceIsolationTest::WriteResource("monitor-bank", R"(
            const burn = (ms) => { const end = performance.now() + ms; while (performance.now() < end) {} };
            Exports.register('api', { work(ms) { burn(ms); return ms; } });
            Events.on('audit', () => burn(400));
        )",
            "\"api\"");
        ResourceIsolationTest::WriteResource("monitor-teller", R"(
            const burn = (ms) => { const end = performance.now() + ms; while (performance.now() < end) {} };
            const api = Exports.get('monitor-bank', 'api');
            setTimeout(() => { burn(20); api.work(30); Events.emit('audit'); __record('done', 1); }, 500);
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        // Every burn at least 170 ms from the threshold: a hosted macOS runner has paused a 20 ms burn for 80.
        engine.GetMonitor().SetSlowThresholdMs(200.0);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("monitor-bank"), true);
        EQUALS((bool)manager.StartResource("monitor-teller"), true);
        // Frames as the server's scripting module runs them.
        const auto frame = [&engine] {
            engine.CloseMonitorTick();
            engine.Tick();
        };
        const auto started = std::chrono::steady_clock::now();
        frame();
        EQUALS(TestManagerHelper::RecordedValue("done"), -1);

        // Only the frame the timer ran in: idle ticks around it cost far more on a slow runner than on a fast one.
        const auto chargedMs = [](const std::vector<Framework::Scripting::RuntimeStats> &from, const std::vector<Framework::Scripting::RuntimeStats> &to, const std::string &name) {
            const auto *start = ResourceMonitorTest::Find(from, name);
            const auto *end   = ResourceMonitorTest::Find(to, name);
            return start && end ? (end->scriptSeconds - start->scriptSeconds) * 1000.0 : -1.0;
        };
        double tellerMs = -1.0;
        double bankMs   = -1.0;
        double frameMs  = -1.0;
        while (TestManagerHelper::RecordedValue("done") != 1 && std::chrono::steady_clock::now() < started + std::chrono::seconds(5)) {
            const auto before      = engine.GetRuntimeStats();
            const auto frameStart  = std::chrono::steady_clock::now();
            frame();
            const auto frameEnd = std::chrono::steady_clock::now();
            const auto after    = engine.GetRuntimeStats();
            if (TestManagerHelper::RecordedValue("done") == 1) {
                tellerMs = chargedMs(before, after, "monitor-teller");
                bankMs   = chargedMs(before, after, "monitor-bank");
                frameMs  = std::chrono::duration<double, std::milli>(frameEnd - frameStart).count();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(TestManagerHelper::RecordedValue("done"), 1);

        // Past a second, so the heaps have been sampled too.
        while (std::chrono::steady_clock::now() < started + std::chrono::milliseconds(1200)) {
            frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const auto after        = engine.GetRuntimeStats();
        const auto *tellerStats = ResourceMonitorTest::Find(after, "monitor-teller");
        const auto *bankStats   = ResourceMonitorTest::Find(after, "monitor-bank");
        EQUALS((tellerStats != nullptr && bankStats != nullptr), true);
        // Each burn lasts at least what it asks, so the floors hold on any machine. The ceilings are what a wrong
        // charge would cross, not what a fast machine measures: a pause of the runner lands on whichever script
        // was running and has reached 80 ms. The teller charged for the bank's handler would show 420 or more,
        // and time charged twice would make the two exceed the frame they ran in.
        GREATEREQ(tellerMs, 20.0);
        LESSER(tellerMs, 200.0);
        GREATEREQ(bankMs, 430.0);
        LESSEREQ(tellerMs + bankMs, frameMs + 1.0);
        // Only the bank's 400 ms handler is over the threshold: its 30 ms export call is not, and the teller is not
        // blamed for the bank's time inside its own timer.
        EQUALS(bankStats->slowReports, static_cast<uint64_t>(1));
        EQUALS(tellerStats->slowReports, static_cast<uint64_t>(0));
        GREATER(bankStats->heapUsedBytes, static_cast<uint64_t>(0));
        GREATER(bankStats->heapLimitBytes, bankStats->heapUsedBytes);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("charges a reply's continuations to the resource that awaited it", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("monitor-vault", R"(
            Messages.handle('balance', (payload, reply) => reply(payload));
        )");
        ResourceIsolationTest::WriteResource("monitor-clerk", R"(
            const burn = (ms) => { const end = performance.now() + ms; while (performance.now() < end) {} };
            setTimeout(() => {
                Messages.request('monitor-vault', 'balance', 1).then(() => { burn(150); __record('replied', 1); });
            }, 300);
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        engine.GetMonitor().SetSlowThresholdMs(100.0);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("monitor-vault"), true);
        EQUALS((bool)manager.StartResource("monitor-clerk"), true);
        // The server's frame: replies settle after the runtimes tick, as the requester's continuations run.
        const auto frame = [&engine] {
            engine.CloseMonitorTick();
            engine.Tick();
            Framework::Scripting::EngineScope scope(&engine);
            Framework::Scripting::Builtins::Messages::ProcessPendingResponses(scope.Isolate(), scope.Context());
        };

        double clerkMs     = -1.0;
        const auto started = std::chrono::steady_clock::now();
        while (TestManagerHelper::RecordedValue("replied") != 1 && std::chrono::steady_clock::now() < started + std::chrono::seconds(5)) {
            const auto before = engine.GetRuntimeStats();
            frame();
            const auto after = engine.GetRuntimeStats();
            if (TestManagerHelper::RecordedValue("replied") == 1) {
                const auto *start = ResourceMonitorTest::Find(before, "monitor-clerk");
                const auto *end   = ResourceMonitorTest::Find(after, "monitor-clerk");
                clerkMs           = start && end ? (end->scriptSeconds - start->scriptSeconds) * 1000.0 : -1.0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(TestManagerHelper::RecordedValue("replied"), 1);

        const auto stats       = engine.GetRuntimeStats();
        const auto *clerkStats = ResourceMonitorTest::Find(stats, "monitor-clerk");
        const auto *vaultStats = ResourceMonitorTest::Find(stats, "monitor-vault");
        EQUALS((clerkStats != nullptr && vaultStats != nullptr), true);
        GREATEREQ(clerkMs, 150.0);
        LESSER(clerkMs, 220.0);
        EQUALS(clerkStats->slowReports, static_cast<uint64_t>(1));
        EQUALS(vaultStats->slowReports, static_cast<uint64_t>(0));

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("charges a timer that runs between ticks", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("monitor-night", R"(
            const burn = (ms) => { const end = performance.now() + ms; while (performance.now() < end) {} };
            setTimeout(() => { burn(120); __record('ran', 1); }, 200);
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        engine.GetMonitor().SetSlowThresholdMs(100.0);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("monitor-night"), true);

        // No tick at all: the timer can only run in the wait the server does between ticks.
        const auto before = engine.GetRuntimeStats();
        engine.RunUntil(std::chrono::steady_clock::now() + std::chrono::milliseconds(800));
        const auto after = engine.GetRuntimeStats();
        EQUALS(TestManagerHelper::RecordedValue("ran"), 1);

        const auto *start = ResourceMonitorTest::Find(before, "monitor-night");
        const auto *end   = ResourceMonitorTest::Find(after, "monitor-night");
        EQUALS((start != nullptr && end != nullptr), true);
        const double nightMs = (end->scriptSeconds - start->scriptSeconds) * 1000.0;
        GREATEREQ(nightMs, 120.0);
        LESSER(nightMs, 190.0);
        EQUALS(end->slowReports, static_cast<uint64_t>(1));

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("counts a real runtime's collector pauses from its first second", {
        TestManagerHelper::Cleanup();
        // Allocates short-lived arrays for 300 ms as it starts: hundreds of scavenges, all in the runtime's first
        // second, where a resource's startup collections land.
        ResourceIsolationTest::WriteResource("monitor-churn", R"(
            const end = performance.now() + 300;
            let keep = [];
            while (performance.now() < end) {
                keep.push(new Array(1000).fill({a: 1}));
                if (keep.length > 200) keep = [];
            }
            __record('churned', 1);
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("monitor-churn"), true);
        EQUALS(TestManagerHelper::RecordedValue("churned"), 1);

        // Frames until the first second closes: it carries the churn's collections, or nothing ever will.
        const auto started = std::chrono::steady_clock::now();
        std::vector<Framework::Scripting::RuntimeStats> stats;
        const Framework::Scripting::RuntimeStats *churn = nullptr;
        while (std::chrono::steady_clock::now() < started + std::chrono::seconds(5)) {
            engine.CloseMonitorTick();
            engine.Tick();
            stats = engine.GetRuntimeStats();
            churn = ResourceMonitorTest::Find(stats, "monitor-churn");
            if (churn != nullptr && churn->gcMsPerSecond > 0.0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS((churn != nullptr), true);
        GREATER(churn->gcPauses, static_cast<uint64_t>(0));
        GREATER(churn->gcMsPerSecond, 0.0);
        GREATER(churn->heapUsedBytes, static_cast<uint64_t>(0));
        GREATEREQ(churn->heapTotalBytes, churn->heapUsedBytes);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });
})
