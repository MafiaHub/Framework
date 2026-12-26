/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "script_watchdog.h"

#include "script_gate.h"

#include <algorithm>

namespace Framework::Scripting {
    namespace {
        // How often the running script is looked at: a tenth of the limit, so a script is stopped at most that much
        // late, within what an idle server does not notice and what a long limit does not need.
        constexpr auto kShortestPeriod = std::chrono::milliseconds(5);
        constexpr auto kLongestPeriod  = std::chrono::milliseconds(100);
    } // namespace

    ScriptWatchdog::ScriptWatchdog(const ResourceMonitor &monitor, std::chrono::milliseconds limit, v8::InterruptCallback callback, void *data): _monitor(monitor), _thread(&ScriptWatchdog::Watch, this, limit, callback, data) {}

    ScriptWatchdog::~ScriptWatchdog() {
        {
            const std::lock_guard lock(_mutex);
            _stop = true;
        }
        _wake.notify_one();
        _thread.join();
    }

    void ScriptWatchdog::Watch(std::chrono::milliseconds limit, v8::InterruptCallback callback, void *data) {
        const auto period = std::clamp(limit / 10, kShortestPeriod, kLongestPeriod);
        std::unique_lock lock(_mutex);
        while (!_wake.wait_for(lock, period, [this] {
            return _stop;
        })) {
            const ResourceMonitor::Running running = _monitor.GetRunning();
            if (running.key != nullptr && ResourceMonitor::Clock::now() - running.since >= limit) {
                // The engine tracks a runtime by its isolate.
                InterruptIsolate(static_cast<v8::Isolate *>(const_cast<void *>(running.key)), callback, data);
            }
        }
    }
} // namespace Framework::Scripting
