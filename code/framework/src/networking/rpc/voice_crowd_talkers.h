/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "rpc.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace Framework::Networking::RPC {
    // Server->client: who is talking inside the mixes this listener is sent (Voice::CrowdMixer). A mix
    // arrives as the voice of one of its members, so without this the others would be heard with their
    // mouths shut, and that one would mouth along with everybody else.
    //
    // Only what changed since the last one: `gone` first, then `mixes`.
    struct VoiceCrowdTalkers {
        static constexpr auto kIdentifier    = FW_RPC_IDENTIFIER("Framework::VoiceCrowdTalkers");
        static constexpr uint16_t kMaxListed = 4096; // of anything: bound untrusted input

        struct Mix {
            uint64_t voice  = 0;     // the player it arrives as
            bool voiceTalks = false; // whether they are one of those talking
            std::vector<uint64_t> talkers;
        };

        // Not talking in a mix any more, or not in one.
        std::vector<uint64_t> gone;
        std::vector<Mix> mixes;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            SerializePlayers(bs, write, gone);
            uint16_t count = static_cast<uint16_t>(std::min<size_t>(mixes.size(), kMaxListed));
            bs->Serialize(write, count);
            if (!write) {
                mixes.clear();
            }
            for (uint16_t i = 0; i < std::min(count, kMaxListed); i++) {
                Mix mix = write ? mixes[i] : Mix {};
                if (!bs->Serialize(write, mix.voice) || !bs->Serialize(write, mix.voiceTalks)) {
                    return;
                }
                SerializePlayers(bs, write, mix.talkers);
                if (!write) {
                    mixes.push_back(std::move(mix));
                }
            }
        }

      private:
        static void SerializePlayers(MafiaNet::BitStream *bs, bool write, std::vector<uint64_t> &players) {
            uint16_t count = static_cast<uint16_t>(std::min<size_t>(players.size(), kMaxListed));
            bs->Serialize(write, count);
            if (!write) {
                players.clear();
            }
            for (uint16_t i = 0; i < std::min(count, kMaxListed); i++) {
                uint64_t player = write ? players[i] : 0;
                if (!bs->Serialize(write, player)) {
                    return;
                }
                if (!write) {
                    players.push_back(player);
                }
            }
        }
    };
} // namespace Framework::Networking::RPC
