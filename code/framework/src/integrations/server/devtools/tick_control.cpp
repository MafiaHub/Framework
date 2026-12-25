/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "tick_control.h"

namespace Framework::Integrations::Server {
    bool TickControl::Take() {
        if (_paused) {
            if (_steps == 0) {
                return false;
            }
            --_steps;
        }
        ++_count;
        return true;
    }

    void TickControl::Record(const TickBreakdown &tick, double budgetMs) {
        const auto push = [](Framework::Devtools::SampleWindow &window, double milliseconds) {
            window.Push(milliseconds / 1000.0);
        };
        push(_windows.total, tick.totalMs);
        push(_windows.waitForScripts, tick.scriptsMs);
        push(_windows.replication, tick.replicationPassMs);
        push(_windows.network, tick.networkMs);
        push(_windows.game, tick.gameMs);
        push(_windows.other, tick.otherMs);
        push(_windows.scriptsWaited, tick.scriptsWaitedMs);
        if (tick.totalMs > budgetMs) {
            ++_overruns;
        }
    }
} // namespace Framework::Integrations::Server
