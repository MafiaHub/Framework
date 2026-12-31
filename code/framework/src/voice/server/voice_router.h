/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "crowd_planner.h"
#include "voice/voice_config.h"

#include <glm/glm.hpp>
#include <mafianet/virtual_world.h>

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Framework::Voice {
    // Decides who hears a given talker. Deliberately free of networking and audio: it is a
    // pure function of positions, virtual worlds, ranges and mute state, so the routing rule
    // can be tested without standing up a server. VoiceServer owns one of these and feeds it.
    //
    // Proximity is evaluated with a linear scan rather than through the replication interest
    // grid: MafiaNet's interest grid is keyed on replicated entities rather than
    // player GUIDs, and at realistic player counts the scan is cheaper than that coupling.
    class VoiceRouter final {
      public:
        // Audibility radius for talkers with no override. <= 0 restores
        // kDefaultProximityRange. Prefer VoiceServer::SetProximityRange, which also tells
        // clients, whose mixers must attenuate over the same distance this culls on.
        void SetDefaultRange(float meters);

        float GetDefaultRange() const {
            return _defaultRange;
        }

        // Upserts a player's world position. Also registers a previously unknown player. A player
        // is routed only once placed, here or through SetPlayerAvatar: the other setters register
        // one too, and an unplaced player standing at the origin would hear whoever is there.
        void SetPlayerPosition(uint64_t guid, const glm::vec3 &pos);

        // Upserts the virtual world a player stands in. Two players hear each other only when
        // MafiaNet::VirtualWorldsCanSee their worlds, the same gate replication streams behind.
        void SetPlayerVirtualWorld(uint64_t guid, MafiaNet::VirtualWorldId world);

        MafiaNet::VirtualWorldId GetPlayerVirtualWorld(uint64_t guid) const;

        // One pass over every avatar, bracketed by Begin/EndAvatarPass. A player the pass does not
        // reach has no avatar and is routed nowhere until placed again, as replication shows a
        // connection with no avatar nothing.
        void BeginAvatarPass();

        // Places a player at their avatar. True when that changes who can hear them at all -- they
        // were unplaced or changed world -- rather than only how far away they are. `avatar` is its
        // network id, which SetHeardApart knows them by.
        bool SetPlayerAvatar(uint64_t guid, const glm::vec3 &pos, MafiaNet::VirtualWorldId world, uint64_t avatar = 0);

        // Unplaces every player the pass did not reach; true when there was one.
        bool EndAvatarPass();

        // Drops all state for a player: position, range, mute flags, and every local-mute and
        // heard-apart entry naming them, so a reused GUID cannot inherit a stale one.
        void RemovePlayer(uint64_t guid);

        // Overrides the audibility radius for one talker, whatever tier they chose.
        // Pass a value <= 0 to fall back to their tier.
        void SetPlayerRange(uint64_t guid, float meters);

        // The override as set, not the effective radius: 0 means "no override".
        float GetPlayerRange(uint64_t guid) const;

        // The radius a tier carries. <= 0 makes it carry the default range, which is what
        // Normal does unless a server says otherwise. Count is ignored.
        void SetTierRange(VoiceTier tier, float meters);

        // The tier's radius with the default already resolved.
        float GetTierRange(VoiceTier tier) const;

        // Every tier's radius as set, 0 where it carries the default range: what clients are
        // sent, so a later change of the default reaches them without a resend.
        const VoiceTierRanges &GetTierRanges() const {
            return _tierRanges;
        }

        // The tier a player chose. Normal until they choose; Count is ignored.
        void SetPlayerTier(uint64_t guid, VoiceTier tier);

        VoiceTier GetPlayerTier(uint64_t guid) const;

        // The radius `guid` is actually heard over: the override, else their tier's.
        float GetEffectivePlayerRange(uint64_t guid) const;

        // Talkers with an override or off Normal, for replaying them to a late-joining
        // client. Order is unspecified.
        std::vector<uint64_t> GetPlayersWithRangeRules() const;

        // Server-wide mute: a muted talker reaches nobody.
        void SetPlayerMuted(uint64_t guid, bool muted);

        bool IsPlayerMuted(uint64_t guid) const;

        // Listener-side mute: `listener` stops receiving `target`.
        void SetLocalMute(uint64_t listener, uint64_t target, bool muted);

        bool IsLocallyMuted(uint64_t listener, uint64_t target) const;

        // `listener` hears the player whose avatar has the network id `avatar` at a volume of their
        // own, so is sent them alone and never in a mix, whose members all play at one volume. By id,
        // as the client that sets it knows them, and so whether or not they have that avatar right
        // now. Ignored past kMaxHeardApart of them.
        void SetHeardApart(uint64_t listener, uint64_t avatar, bool apart);

        // Whether that holds for `target` with the avatar they last had.
        bool IsHeardApart(uint64_t listener, uint64_t target) const;

        // A deaf listener receives nobody.
        void SetPlayerDeaf(uint64_t guid, bool deaf);

        bool IsPlayerDeaf(uint64_t guid) const;

        // The player turned voice off themselves: they neither reach nor receive anyone.
        // Kept apart from mute/deaf so a client toggling its setting cannot clear an
        // administrative mute, nor a script's mute be read back as the player's preference.
        void SetPlayerVoiceDisabled(uint64_t guid, bool disabled);

        bool IsPlayerVoiceDisabled(uint64_t guid) const;

        // Fills `out` with the GUIDs that should receive `talker`'s frames. Clears `out`
        // first. Every eligible listener in range and in a visible virtual world is returned --
        // the per-listener cap is ComputeRelayTable's, and the order is unspecified. The relay
        // does not route by this: it is the uncapped answer for one talker, which the tests hold
        // ComputeRelayTable to.
        void ComputeRecipients(uint64_t talker, std::vector<uint64_t> &out) const;

        // At most this many speakers reach one listener; 0, the default (kMaxRelayedTalkers),
        // leaves only the range.
        void SetMaxTalkersPerListener(uint32_t count) {
            _maxTalkersPerListener = count;
        }

        uint32_t GetMaxTalkersPerListener() const {
            return _maxTalkersPerListener;
        }

        struct Speaker {
            uint64_t guid = 0;
            bool talking  = false;
            // Spoke within kRelaySlotHoldMs: between two words rather than done.
            bool recent = false;
        };

        // Speaker -> the listeners that receive their frames.
        using RelayTable = std::unordered_map<uint64_t, std::vector<uint64_t>>;

        // Every speaker's recipients at once, as ComputeRecipients finds them, but with each
        // listener given only its nearest GetMaxTalkersPerListener() speakers:
        // - talking speakers rank ahead of those between two words (Speaker::recent), and those
        //   ahead of silent ones, which take only the slots left over: a speaker who starts
        //   talking where there is room is heard from their first frame, and one who pauses
        //   mid-sentence keeps their slot from whoever nearer has nothing to say;
        // - a speaker the listener was given by the last call counts as kIncumbentAdvantage
        //   nearer than they are, so two talkers at the edge of the cap do not trade the slot
        //   back and forth mid-sentence.
        // Clears `out`; a speaker nobody receives has no entry.
        //
        // Given `crowds`, a listener in a crowd (CrowdSettings) is in `out` only for the speakers they
        // are sent one by one; the rest of those they hear are each in exactly one group of `crowds`
        // that lists them. Without it, or with a cap, everyone is served one by one.
        void ComputeRelayTable(const std::vector<Speaker> &speakers, RelayTable &out, std::vector<CrowdGroup> *crowds = nullptr);

        // When a gathering is mixed, and how. Whispers never are: they are for whoever stands close.
        void SetCrowdSettings(const CrowdSettings &settings) {
            _crowdSettings = settings;
        }
        const CrowdSettings &GetCrowdSettings() const {
            return _crowdSettings;
        }

        // Whether the last ComputeRelayTable left a speaker out of some listener's set for the
        // cap. While it did not, every speaker already reaches everyone in range of them, so one
        // starting to talk changes nobody's set.
        bool WasLastRelayTableCapped() const {
            return _lastPassCapped;
        }

        // How much nearer a listener's incumbent speaker counts, as a factor on distance: a
        // newcomer takes the slot only from under three quarters of the incumbent's distance.
        static constexpr float kIncumbentAdvantage = 0.75f;

      private:
        struct PlayerState {
            glm::vec3 position {0.0f};
            MafiaNet::VirtualWorldId virtualWorld = MafiaNet::VIRTUAL_WORLD_DEFAULT;
            float range                           = 0.0f; // <= 0 means the tier's range
            VoiceTier tier                        = VoiceTier::Normal;
            bool placed                           = false;
            uint64_t avatar                       = 0; // the network id of the avatar they last had
            uint32_t avatarPass                   = 0; // the pass that last placed them
            bool serverMuted                      = false;
            bool deaf                             = false;
            bool voiceDisabled                    = false;
            std::unordered_set<uint64_t> locallyMuted; // talkers this player does not hear
            std::unordered_set<uint64_t> heardApart;   // avatars whose player this one is never sent in a mix
            // The speakers the ComputeRelayTable pass numbered heardPass gave this player, sorted,
            // for kIncumbentAdvantage. Kept here so a pass allocates nothing to remember them.
            std::vector<uint64_t> heard;
            uint64_t heardPass = 0;
            // The last pass in which this player was in a crowd.
            uint64_t crowdPass = 0;
        };

        const PlayerState *Find(uint64_t guid) const;

        // Whether a speaker can be routed at all: placed, and neither muted nor opted out.
        static bool CanSpeak(const PlayerState &state);

        // Whether a placed, listening player hears `talker` from `talkerState`, whose radius
        // squared is `rangeSq`; their distance squared goes to `distSq`.
        static bool Hears(const PlayerState &listener, uint64_t talker, const PlayerState &talkerState, float rangeSq, float &distSq);

        // One speaker a listener could be given, in a ComputeRelayTable pass.
        struct Candidate {
            uint64_t speaker = 0;
            float rank       = 0.0f; // distance squared, scaled down for an incumbent
            // 2 talking, 1 between two words, 0 silent.
            uint8_t activity = 0;
        };

        // A player who receives anyone, in a ComputeRelayTable pass.
        struct Listener {
            uint64_t guid      = 0;
            PlayerState *state = nullptr;
            std::vector<Candidate> candidates;
            // Talkers among the candidates, and the voices the relay carries for them: each one's own
            // listeners, summed.
            uint32_t talkers = 0;
            uint64_t streams = 0;
        };

        // Whether `listener` is in a crowd, once the candidates are in; harder to leave than to enter.
        bool InCrowd(const Listener &listener, uint64_t lastPass) const;
        // Serves the listeners in a crowd and takes them out of the plain pass.
        void ServeCrowds(const std::vector<Speaker> &speakers, size_t listenerCount, uint64_t lastPass, RelayTable &out, std::vector<CrowdGroup> &crowds);
        // Remembers whom `listener` was sent one by one, for the next pass.
        void RememberHeard(PlayerState &listener) const;

        // The effective radius of one player's state, shared by the public lookups and the scan.
        float ResolveRange(const PlayerState &state) const;

        std::unordered_map<uint64_t, PlayerState> _players;
        uint32_t _maxTalkersPerListener = kMaxRelayedTalkers;
        // Numbers the ComputeRelayTable passes from 1, so a set a player was given longer ago
        // than the last one is told apart from an incumbent's.
        uint64_t _relayPass  = 0;
        bool _lastPassCapped = false;
        // Reused between passes, so a rebuild does not allocate one vector per listener.
        std::vector<Listener> _listeners;
        // The listeners one speaker reaches, by index, while that speaker is looked at.
        std::vector<uint32_t> _audience;
        CrowdSettings _crowdSettings;
        CrowdPlanner _planner;
        std::vector<CrowdPlanner::Speaker> _crowdSpeakers;
        std::vector<CrowdPlanner::Reach> _reach;
        std::vector<uint32_t> _alone;
        float _defaultRange         = kDefaultProximityRange;
        VoiceTierRanges _tierRanges = kDefaultTierRanges;
        uint32_t _avatarPass        = 0;
    };
} // namespace Framework::Voice
