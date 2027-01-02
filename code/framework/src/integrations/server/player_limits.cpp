/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "player_limits.h"

#include <logging/logger.h>

#include <string>
#include <utility>

namespace Framework::Integrations::Server {
    void PlayerLimits::Init(int32_t maxPlayers, int32_t maxPendingConnections, int32_t hardCap, MakeRoom makeRoom) {
        _maxPlayers            = maxPlayers;
        _maxPendingConnections = maxPendingConnections;
        _hardCap               = hardCap;
        _makeRoom              = std::move(makeRoom);
    }

    Utils::Result<int32_t, Error> PlayerLimits::RaiseMaxPlayers(int32_t total) {
        const std::lock_guard lock(_raising);
        const int32_t current = _maxPlayers;
        if (total <= current) {
            return Utils::Result<int32_t, Error>::Ok(current);
        }
        if (_hardCap > 0 && total > _hardCap) {
            return Error("this build takes at most " + std::to_string(_hardCap) + " players (got " + std::to_string(total) + ")");
        }
        if (const auto made = _makeRoom(total, _maxPendingConnections); !made) {
            return made.GetError();
        }
        // Once there is room: whoever reads the new limit may let a player in.
        _maxPlayers = total;
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Max players raised from {} to {} until the server stops", current, total);
        return Utils::Result<int32_t, Error>::Ok(total);
    }

    Utils::Result<int32_t, Error> PlayerLimits::RaiseMaxPendingConnections(int32_t total) {
        const std::lock_guard lock(_raising);
        const int32_t current = _maxPendingConnections;
        if (total <= current) {
            return Utils::Result<int32_t, Error>::Ok(current);
        }
        if (const auto made = _makeRoom(_maxPlayers, total); !made) {
            return made.GetError();
        }
        _maxPendingConnections = total;
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Max pending connections raised from {} to {} until the server stops", current, total);
        return Utils::Result<int32_t, Error>::Ok(total);
    }
} // namespace Framework::Integrations::Server
