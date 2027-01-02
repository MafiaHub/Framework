/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/error.h>
#include <utils/result.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace Framework::Integrations::Server {
    // How many players the server takes now, and how many connections may wait to be let in. They start
    // as the options say and can only be raised, until the server stops: InstanceOptions and the config
    // file keep what it started with.
    class PlayerLimits final {
      public:
        // Makes room for these totals, or changes nothing and says why.
        using MakeRoom = std::function<Utils::Result<void, Error>(int32_t maxPlayers, int32_t maxPendingConnections)>;

        // Before any other thread reads them. hardCap: InstanceOptions::maxPlayersHardCap.
        void Init(int32_t maxPlayers, int32_t maxPendingConnections, int32_t hardCap, MakeRoom makeRoom);

        // Any thread.
        int32_t GetMaxPlayers() const noexcept {
            return _maxPlayers.load(std::memory_order_relaxed);
        }
        int32_t GetMaxPendingConnections() const noexcept {
            return _maxPendingConnections.load(std::memory_order_relaxed);
        }

        // Any thread, while the server runs. Takes the new total, not the number to add, and answers the
        // limit now in force: the current one when it is already as high. An error changes nothing.
        Utils::Result<int32_t, Error> RaiseMaxPlayers(int32_t total);
        Utils::Result<int32_t, Error> RaiseMaxPendingConnections(int32_t total);

      private:
        std::atomic<int32_t> _maxPlayers {0};
        std::atomic<int32_t> _maxPendingConnections {0};
        int32_t _hardCap = 0;
        MakeRoom _makeRoom;
        std::mutex _raising;
    };
} // namespace Framework::Integrations::Server
