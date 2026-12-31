/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/voice_config.h"

#include <glm/glm.hpp>
#include <mafianet/virtual_world.h>

#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace Framework::Voice {
    // People standing together whose voices reach some listeners as one.
    struct CrowdGroup {
        // The member the mix goes out as. A client plays it as that player's voice, from where their
        // avatar stands and over their range, so it needs to know nothing of crowds.
        uint64_t voice = 0;
        // How far down its tree the group is: one voice can stand for a small group and for the wider
        // one around it, for different listeners.
        uint32_t depth = 0;
        std::vector<uint64_t> members;   // sorted, the voice included
        std::vector<uint64_t> listeners; // each hears every member through this and nothing else
    };

    // Splits a crowd into groups and decides which a listener is sent mixed. Positions in, groups out:
    // no audio and no network, as VoiceRouter, which feeds it.
    //
    // Speakers who share a virtual world and a range are halved along their widest spread until
    // groupSize or fewer are left: a tree whose leaves are small groups and whose nodes are wider
    // ones. Each listener is served from it so that every speaker they hear comes either alone or in
    // exactly one mix:
    //  - the leaves nearest to them are opened, until nearVoices speakers come one by one;
    //  - the rest comes mixed, by the widest group that is far enough away for its size;
    //  - a group holding someone this listener must not hear is never mixed for them, whether that is
    //    themselves, somebody they muted, or somebody well out of range. It is opened instead, and
    //    so is one holding somebody they hear at a volume of their own.
    class CrowdPlanner final {
      public:
        struct Speaker {
            uint64_t guid = 0;
            glm::vec3 position {0.0f};
            MafiaNet::VirtualWorldId world = MafiaNet::VIRTUAL_WORLD_DEFAULT;
            float range                    = 0.0f;
            bool talking                   = false;
            // Whether they may be mixed at all.
            bool mixable = true;
        };

        // What one listener hears of one speaker.
        struct Reach {
            // They hear them.
            bool audible = false;
            // A mix may carry them to this listener: they hear them, or would but for standing within
            // kCrowdRangeSlack of the range's edge, and at no volume of their own.
            bool tolerated = false;
            // Distance squared, scaled down for somebody they were sent alone last time.
            float rank = 0.0f;
        };

        // Groups `speakers`, which Serve then names by their index. Forgets the last plan.
        void Begin(const std::vector<Speaker> &speakers, const CrowdSettings &settings);

        // Serves one listener. `reach` has an entry per speaker. The speakers to send alone are added to
        // `alone`; every other audible one is in a group that now lists the listener.
        void Serve(uint64_t listener, const std::vector<Reach> &reach, std::vector<uint32_t> &alone);

        // The groups somebody listens to, into `out`.
        void Finish(std::vector<CrowdGroup> &out);

      private:
        struct Node {
            uint32_t begin = 0, end = 0; // of _order
            int32_t left = -1, right = -1;
            uint32_t depth = 0;
            uint32_t voice = 0;    // speaker index
            float radius   = 0.0f; // from the voice to the farthest member
            std::vector<uint64_t> listeners;
        };

        // Halves _nodes[index] if it is wider than a small group, adding both halves to _nodes.
        void Split(size_t index);
        void ChooseVoice(Node &node) const;
        // Whether the listener whose `reach` this is hears `node` as one.
        bool CanMix(const Node &node, const std::vector<Reach> &reach) const;

        CrowdSettings _settings;
        const std::vector<Speaker> *_speakers = nullptr;
        // Speaker indices, every node's members side by side.
        std::vector<uint32_t> _order;
        std::vector<Node> _nodes;
        std::vector<int32_t> _roots;
        std::vector<uint32_t> _unmixable;
        // Who groups went out as in the last plan: they are kept while they still fit, so a mix does
        // not hop from one avatar to the next.
        std::unordered_set<uint64_t> _voices;

        // One listener's pass: how many of _order before each place are audible, tolerated, and in an
        // opened leaf, so a node answers for all of its members at once.
        std::vector<uint32_t> _audibleBefore, _toleratedBefore, _openedBefore;
        struct NearLeaf {
            float rank;
            int32_t node;
        };
        std::vector<NearLeaf> _nearLeaves;
        std::vector<uint8_t> _opened;
        std::vector<int32_t> _toVisit;
    };
} // namespace Framework::Voice
