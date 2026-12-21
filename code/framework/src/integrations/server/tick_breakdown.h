/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <string>

namespace Framework::Integrations::Server {
    // Where one server tick's time went. The slow-tick warning prints it, so an operator can tell a
    // script that ran long from a replication pass that grew with the player count.
    struct TickBreakdown {
        double totalMs = 0.0;
        // Resources' tick work: timers, ticks and events the scripting module runs.
        double scriptsMs = 0.0;
        // The replication pass (ReplicationManager::Update): receive, interest, delegation, spawns,
        // despawns and changes sent to every connection.
        double replicationPassMs = 0.0;
        // The rest of the tick's networking: the voice relay's bookkeeping. No packet is handled in a tick; that is the packet thread's.
        double networkMs = 0.0;
        // The game's own services (Instance::PostUpdate).
        double gameMs = 0.0;
        // Everything else the tick ran.
        double otherMs = 0.0;
        // Not part of the tick: the longest stretch the script thread wanted the world and did not have it since
        // the tick before, whether it waited for the tick's world or, with that lent to it for the send, for an
        // entity. About this tick's length while scripts keep up. Much more than that and they are not getting it.
        double scriptsWaitedMs = 0.0;

        // "scripts 280 ms, replication 83 ms, ...": the phases that took a
        // millisecond or more, largest first.
        std::string Describe() const;
    };
} // namespace Framework::Integrations::Server
