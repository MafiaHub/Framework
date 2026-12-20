/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <mafianet/ecs_components.h>
#include <voice/voice_config.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace Framework::Networking {
    // How a server trades freshness for headroom when many players gather in one place: replication
    // send rates, the interest rebuild, the transport's queues and the voice relay. Server-side only:
    // nothing here changes the protocol, and clients need not know. Every default keeps what a server
    // that sets nothing does, so a field left alone changes nothing.
    struct NetworkTuning {
        // Replication send rates by proximity rank (ecs::ServerConfig::rankTiers): each client's view is
        // ranked by distance and each tier sends its changes once every `everyTicks` ticks, e.g.
        // {{16, 3}, {48, 6}, {0, 15}}: the 16 nearest every 3rd tick, the next 48 every 6th, the rest
        // every 15th. A crowd then costs the same whatever its density. Clients interpolate on each
        // entity's own rhythm. Empty: everything in view every tick.
        std::vector<MafiaNet::ecs::RankTier> rankTiers;
        // How much the tiers favour what a client faces (ecs::ServerConfig::rankFacing): an entity straight
        // behind ranks as if 1 + rankFacing times farther. 0: distance only.
        float rankFacing = 0.0f;
        // Mutation bytes sent to one client per pass (ecs::ServerConfig::mutationBytesPerPass); what does
        // not fit waits for a later pass. 0: unlimited.
        uint32_t mutationBytesPerPass = 0;

        // A client whose own moves are small has its view rebuilt only once every `observerRefreshPasses`
        // passes, unless it moved more than `observerRefreshMoveFraction` of its stream-out margin
        // (MafiaNet::InterestGrid::SetObserverRefresh). In a crowd, rebuilding every view every pass is a
        // large share of the tick. Something entering range may then appear up to that many passes late.
        // 1: every pass.
        uint32_t observerRefreshPasses    = 1;
        float observerRefreshMoveFraction = 0.0f;

        // How long an unreliable message (replication updates) may wait in a connection's send queue
        // before it is dropped unsent (RakPeerInterface::SetUnreliableTimeout). Under load a stale
        // position is worth less than the queue time it costs what is behind it. Voice frames carry
        // their own, shorter, lifetime (RakVoice::SetFrameLifetime). 0 never drops one. Negative:
        // RakPeer's own (1000 ms).
        int32_t unreliableTimeoutMs = -1;
        // RPCs sent at Priority::High on Channel::Events go at Priority::Immediate instead: they leave at
        // the next send rather than waiting behind the replication stream (menus, events).
        bool immediateEvents = false;

        // Speakers the voice relay sends one listener at most, the nearest
        // (Voice::VoiceServer::SetMaxTalkersPerListener). Defaults to the relay's own,
        // Voice::kMaxRelayedTalkers. 0: every speaker in range. Keep it below Voice::kMaxDecodedTalkers,
        // or clients refuse the speakers past their decoders (both are applied, with a warning).
        uint32_t voiceMaxTalkersPerListener = Voice::kMaxRelayedTalkers;
        // The voice relay packs what it forwards to one listener into one datagram per this many
        // milliseconds (RakVoice::SetRelayBatching), instead of one datagram per frame. Every client
        // must run a MafiaNet that reads batches. Needs a MafiaNet built with relay batching
        // (RAKVOICE_HAS_RELAY_BATCHING). 0: one datagram per frame.
        uint32_t voiceRelayBatchMs = 0;

        static constexpr uint32_t kMaxObserverRefreshPasses = 60;
        static constexpr uint32_t kMaxVoiceRelayBatchMs     = 50;

        // Why these settings cannot be used, or empty when they can.
        std::string Validate() const {
            for (const MafiaNet::ecs::RankTier &tier : rankTiers) {
                if (tier.everyTicks == 0) {
                    return "rank-tiers: every tier needs an interval of at least 1 tick";
                }
            }
            if (!std::isfinite(rankFacing) || rankFacing < 0.0f) {
                return "rank-facing must be 0 or more";
            }
            if (observerRefreshPasses < 1 || observerRefreshPasses > kMaxObserverRefreshPasses) {
                return "observer-refresh-passes must be in the range 1-" + std::to_string(kMaxObserverRefreshPasses);
            }
            if (!std::isfinite(observerRefreshMoveFraction) || observerRefreshMoveFraction < 0.0f || observerRefreshMoveFraction > 1.0f) {
                return "observer-refresh-move-fraction must be in the range 0-1";
            }
            if (voiceRelayBatchMs > kMaxVoiceRelayBatchMs) {
                return "voice-relay-batch-ms must be in the range 0-" + std::to_string(kMaxVoiceRelayBatchMs);
            }
            return {};
        }

        // Copies the replication settings into `config`. A setting left at its default is not written,
        // so what a mod set through ReplicationManager::ConfigureServer stands.
        void ApplyTo(MafiaNet::ecs::ServerConfig &config) const {
            if (!rankTiers.empty()) {
                config.rankTiers = rankTiers;
            }
            if (rankFacing > 0.0f) {
                config.rankFacing = rankFacing;
            }
            if (mutationBytesPerPass > 0) {
                config.mutationBytesPerPass = mutationBytesPerPass;
            }
        }
    };
} // namespace Framework::Networking
