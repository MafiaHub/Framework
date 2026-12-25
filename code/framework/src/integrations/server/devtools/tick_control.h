/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "../tick_breakdown.h"

#include <devtools/sample_window.h>

#include <cstdint>

namespace Framework::Integrations::Server {
    // The server's ticks as the devtools see them: counted, timed by phase, and held back while paused. For the
    // tick thread.
    class TickControl final {
      public:
        // Whether the tick that is due runs. While paused, only those asked for with Step().
        bool Take();
        void Record(const TickBreakdown &tick, double budgetMs);

        // Pausing what is paused leaves the steps asked for; resuming makes them pointless.
        void SetPaused(bool paused) {
            _paused = paused;
            if (!paused) {
                _steps = 0;
            }
        }
        bool Paused() const {
            return _paused;
        }
        void Step(uint32_t count) {
            _steps += count;
        }

        uint32_t StepsLeft() const {
            return _steps;
        }

        // Ticks run since the server started.
        uint64_t Count() const {
            return _count;
        }
        uint64_t Overruns() const {
            return _overruns;
        }

        struct Windows {
            Framework::Devtools::SampleWindow total;
            Framework::Devtools::SampleWindow waitForScripts;
            Framework::Devtools::SampleWindow replication;
            Framework::Devtools::SampleWindow network;
            Framework::Devtools::SampleWindow game;
            Framework::Devtools::SampleWindow other;
            Framework::Devtools::SampleWindow scriptsWaited;
        };
        const Windows &Phases() const {
            return _windows;
        }

      private:
        bool _paused       = false;
        uint32_t _steps    = 0;
        uint64_t _count    = 0;
        uint64_t _overruns = 0;
        Windows _windows;
    };
} // namespace Framework::Integrations::Server
