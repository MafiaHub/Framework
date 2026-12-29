/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "crowd_planner.h"
#include "networking/rpc/voice_crowd_talkers.h"

#include <function2/function2.hpp>

#include <cstdint>
#include <vector>

namespace Framework::Voice {
    // Tells each listener of a crowd's mixes who is talking inside them, as it changes: a client only
    // sees whose name a mix goes out under.
    class CrowdTalkers final {
      public:
        using Changes   = Networking::RPC::VoiceCrowdTalkers;
        using IsTalking = fu2::function_view<bool(uint64_t player) const>;
        using Send      = fu2::function_view<void(uint64_t listener, Changes &changes) const>;

        // Sends every listener of `groups` what changed for them since the last call, and nothing to
        // those for whom nothing did.
        void Update(const std::vector<CrowdGroup> &groups, IsTalking isTalking, Send send);

        // A connection that closed: whoever comes back under the same GUID knows nothing yet.
        void Forget(uint64_t listener);

        void Clear() {
            _mixes.clear();
        }

      private:
        struct Mix {
            uint64_t voice  = 0;
            bool voiceTalks = false;
            std::vector<uint64_t> talkers;   // without the voice, sorted
            std::vector<uint64_t> listeners; // sorted

            bool SaysAsMuchAs(const Mix &other) const {
                return voice == other.voice && voiceTalks == other.voiceTalks && talkers == other.talkers;
            }
        };

        // One player as one listener knows them.
        struct Known {
            uint64_t player = 0;
            uint64_t voice  = 0;
            bool talks      = false;

            auto operator<=>(const Known &) const = default;
        };

        // Everything one listener was told, or is to be told: mixes by index.
        struct Listener {
            uint64_t guid = 0;
            std::vector<uint32_t> before, now;
        };

        static void List(const Mix &mix, std::vector<Known> &out);

        std::vector<Mix> _mixes; // as last told
    };
} // namespace Framework::Voice
