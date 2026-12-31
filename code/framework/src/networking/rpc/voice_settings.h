/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "rpc.h"

#include <voice/voice_config.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace Framework::Networking::RPC {
    // Server->client: the radius the router culls on, so the client mixer fades a talker out
    // where the frames stop arriving rather than at its own compile-time default.
    struct VoiceSettings {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceSettings");

        float proximityRange = 0.0f;
        // Each voice tier's radius, 0 where it carries proximityRange.
        Framework::Voice::VoiceTierRanges tierRanges = Framework::Voice::kDefaultTierRanges;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, proximityRange);
            for (float &range : tierRanges) {
                bs->Serialize(write, range);
            }
        }
    };

    // Server->client: one talker's override of the radii above (0 for none) and the
    // Voice::VoiceTier they are on, keyed by peer GUID. The talker is told too, which is how
    // a tier set by the server reaches the player's own indicator.
    struct VoiceSpeakerRange {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceSpeakerRange");

        uint64_t player = 0;
        float range     = 0.0f;
        uint8_t tier    = std::to_underlying(Framework::Voice::VoiceTier::Normal);

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, player);
            bs->Serialize(write, range);
            bs->Serialize(write, tier);
        }
    };

    // Client->server: the Voice::VoiceTier the player switched to. A request: the server paces
    // it and answers a change with a VoiceSpeakerRange to everyone, the sender included.
    struct VoiceTierRequest {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceTierRequest");
        static constexpr bool kKeepOverRate = true;

        uint8_t tier = std::to_underlying(Framework::Voice::VoiceTier::Normal);

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, tier);
        }
    };

    // Client->server: the player's own voice setting, so the router can stop paying the
    // fan-out for a client that discards every frame. A preference, deliberately separate
    // from the router's mute and deaf flags, which are the server's to set.
    struct VoicePreference {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoicePreference");
        static constexpr bool kKeepOverRate = true;

        bool enabled = true;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, enabled);
        }
    };

    // Client->server: the players this one gave a volume of their own, or put back to 1. The volume
    // itself stays with the client, which applies it; the server only has to keep them out of the
    // mixes it sends this listener, where nobody can be turned up or down alone. Changes only.
    struct VoicePlayerVolumes {
        static constexpr auto kIdentifier     = FW_RPC_IDENTIFIER("Framework::VoicePlayerVolumes");
        static constexpr bool kKeepOverRate   = true;
        static constexpr uint16_t kMaxChanges = 64; // a client with more sends several

        struct Change {
            uint64_t player = 0; // the network id of their avatar
            bool adjusted   = false;
        };
        std::vector<Change> changes;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            uint16_t count = static_cast<uint16_t>(std::min<size_t>(changes.size(), kMaxChanges));
            bs->Serialize(write, count);
            if (!write) {
                changes.assign(std::min(count, kMaxChanges), {});
            }
            for (uint16_t i = 0; i < std::min(count, kMaxChanges); i++) {
                bs->Serialize(write, changes[i].player);
                bs->Serialize(write, changes[i].adjusted);
            }
        }
    };
} // namespace Framework::Networking::RPC
