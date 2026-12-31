/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "crowd_mixer.h"
#include "crowd_talkers.h"
#include "voice_router.h"

#include <mafianet/voice.h>
#include <networking/rpc/voice_settings.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Framework::Networking {
    class NetworkServer;
} // namespace Framework::Networking

namespace Framework::Networking::Replication {
    class ReplicationManager;
    class World;
} // namespace Framework::Networking::Replication

namespace Framework::Voice {
    // One player starting or stopping talking. Queued rather than dispatched inline: the edges
    // are found inside a packet handler, where a script handler could re-enter the relay.
    struct TalkingChange {
        uint64_t guid = 0;
        bool talking  = false;
    };

    // One player switching voice tier by their own request. Queued for the same reason as
    // TalkingChange; a tier the server set itself is not reported, since its caller knows.
    struct TierChange {
        uint64_t guid  = 0;
        VoiceTier tier = VoiceTier::Normal;
    };

    // Server half of voice: owns the routing rule and forwards frames. RakVoice is attached
    // purely so its relay path can forward payloads: a voice sent one by one is never decoded.
    // Only a crowd's farther groups are, on CrowdMixer's own threads.
    //
    // Frames are relayed on RakPeer's network thread, so a stalled tick does not break anyone's
    // voice up. The router stays off it: Update publishes each speaker's recipients as one
    // immutable table the relay reads, and the relay queues arrivals back for Update.
    // Everything public is safe from any thread: the tick's, a script's, one handling packets.
    // One mutex guards the router and the bookkeeping; it is taken last, so a caller may hold an
    // entity, and nothing here asks for one while it is held.
    class VoiceServer final {
      public:
        VoiceServer();
        // Detaches the plugin if Shutdown() was not called explicitly; see the definition.
        ~VoiceServer();

        // Non-copyable, non-movable: the attached RakVoice member's address is registered with
        // RakPeer, so relocating or duplicating this object would invalidate that pointer.
        VoiceServer(const VoiceServer &)            = delete;
        VoiceServer &operator=(const VoiceServer &) = delete;

        bool Init(Networking::NetworkServer *server);
        // Safe to call more than once.
        void Shutdown();

        // Call once per server tick, after SyncAvatars. Takes in the frames relayed since the last
        // tick and republishes the recipients the relay forwards to.
        void Update();

        // Feeds the router each player's avatar position and virtual world. Call once per tick,
        // before that tick's packets, so its voice frames route on current worlds.
        void SyncAvatars(Networking::Replication::ReplicationManager &replication);

        // What the relay forwards `talker`'s frames to right now: the table Update last published.
        // Rebuilt every kRecipientRefreshMs, on the next Update after anything that decides
        // audibility other than distance changes, and kRecipientTalkStartRefreshMs after the last
        // rebuild once someone starts talking while the cap leaves a speaker out of some
        // listener's set. Each listener gets at most GetMaxTalkersPerListener().
        // A listener in a crowd who hears `talker` through a group is not in it: see GetCrowdGroups.
        std::vector<MafiaNet::RakNetGUID> GetRelayRecipients(uint64_t talker) const;

        // The groups mixed right now, and for whom; empty without a crowd. Each listener hears a
        // talker through GetRelayRecipients or through one of these, never both.
        std::vector<CrowdGroup> GetCrowdGroups() const;

        // When a gathering is mixed, and how (CrowdSettings). Server-side only: a mix reaches a
        // client as one of its members' voices. Ignored while SetMaxTalkersPerListener sets a cap.
        void SetCrowdSettings(const CrowdSettings &settings);
        CrowdSettings GetCrowdSettings() const;
        CrowdMixer::Stats GetCrowdStats() const {
            return _mixer.GetStats();
        }

        // How long a relayed frame may wait in the send queue before it is dropped.
        uint32_t GetFrameLifetimeMs() const {
            return static_cast<uint32_t>(_voice.GetFrameLifetime());
        }

        // How long the relay holds a listener's frames to send them together; kRelayBatchMs unless
        // set. Every listener must read batches (RAKVOICE_RELAY_BATCH_VERSION), so only a wire
        // change in a major release, or a test, sets anything else.
        void SetRelayBatching(uint32_t maxDelayMs) {
            _voice.SetRelayBatching(maxDelayMs);
        }
        uint32_t GetRelayBatching() const {
            return static_cast<uint32_t>(_voice.GetRelayBatching());
        }
        // Frames the relay sent inside batches since it started.
        uint64_t GetRelayBatchedFrames() const {
            return _voice.GetRelayBatchedFrames();
        }

        // The relay, on RakPeer's network thread, for every ID_RAKVOICE_RELAY_DATA packet.
        void OnVoiceFrame(MafiaNet::Packet *packet);

        // Runs fn on the routing rule, under the lock that guards it, and returns what it returns.
        // fn asks and sets; it does not call back into this class's Set* or into the world.
        template <typename Fn>
        auto WithRouter(Fn &&fn) {
            const std::lock_guard lock(_mutex);
            return fn(_router);
        }

        // Server-wide audibility radius, mirrored to connected clients. <= 0 restores
        // kDefaultProximityRange.
        void SetProximityRange(float meters);

        float GetProximityRange() const {
            const std::lock_guard lock(_mutex);
            return _router.GetDefaultRange();
        }

        // One talker's override of the radius above, likewise mirrored. <= 0 returns them to
        // the server-wide range.
        void SetPlayerRange(uint64_t guid, float meters);

        // How many speakers the relay sends one listener at most, the nearest; 0, the default,
        // leaves only the range. Server-side only: clients need not know. A cap is applied with
        // a warning in the log: with one, who a listener hears in a crowd depends on who else
        // stands near them.
        void SetMaxTalkersPerListener(uint32_t count);
        uint32_t GetMaxTalkersPerListener() const;

        // The radius a voice tier carries, likewise mirrored. <= 0 makes the tier carry the
        // server-wide range.
        void SetTierRange(VoiceTier tier, float meters);

        float GetTierRange(VoiceTier tier) const {
            const std::lock_guard lock(_mutex);
            return _router.GetTierRange(tier);
        }

        // Puts a player on a tier, as the server's decision; mirrored like the above.
        void SetPlayerTier(uint64_t guid, VoiceTier tier);

        // The server's word on a player: nobody hears a muted one, and a deaf one hears nobody.
        void SetPlayerMuted(uint64_t guid, bool muted);
        void SetPlayerDeaf(uint64_t guid, bool deaf);

        // Has the relay follow what was set at once, rather than from the next Update.
        void ApplyChanges();

        // The range plus every override and tier in effect, for a freshly connected client.
        void SendSettingsTo(MafiaNet::RakNetGUID guid);

        // Whether a player is emitting voice right now.
        bool IsPlayerTalking(uint64_t guid) const;

        // Moves the edges accumulated since the last call into `out`, which is cleared first.
        // Update() must have run this tick for the stops to be current.
        void DrainTalkingChanges(std::vector<TalkingChange> &out);

        // The client's own voice setting, from the VoicePreference RPC.
        void OnPlayerPreference(uint64_t guid, bool enabled);

        // The players `guid` hears at a volume of their own, from the VoicePlayerVolumes RPC. Not
        // with a handle of `world` held.
        void OnPlayerVolumes(uint64_t guid, const Networking::RPC::VoicePlayerVolumes &payload, Networking::Replication::World &world);

        // The player's own tier switch, from the VoiceTierRequest RPC. One arriving sooner than
        // kTierChangeFloorMs after the last applied switch waits for it, replacing any request
        // already waiting, rather than being dropped: the client already shows it.
        void OnTierRequest(uint64_t guid, uint8_t tier);

        // Moves the tier switches accumulated since the last call into `out`, cleared first.
        void DrainTierChanges(std::vector<TierChange> &out);

        void OnPlayerDisconnect(uint64_t guid);

      private:
        // Moves what the relay heard into the talking set and the speakers the table covers.
        void TakeArrivals();

        // Rebuilds the relay table once it is due or stale.
        void PublishRelayTable();

        // Queues a start edge on the first frame after silence.
        void MarkTalking(uint64_t talker, int64_t nowMs);

        // Applies a player's tier switch unless the last one was too recent; true when it was
        // applied or needed nothing.
        bool ApplyTierRequest(uint64_t guid, VoiceTier tier, int64_t nowMs);

        // The server-wide range and the tier radii, as every client needs them.
        Networking::RPC::VoiceSettings BuildSettings() const;

        // `guid`'s override and tier, as every client needs them.
        Networking::RPC::VoiceSpeakerRange BuildPlayerRange(uint64_t guid) const;

        // A rule changed, so the whole table is suspect -- not just the talker's own set, since
        // one player's change removes them from everyone else's.
        void InvalidateRecipients();

        // Recursive: a tier request applies through SetPlayerTier.
        mutable std::recursive_mutex _mutex;
        Networking::NetworkServer *_server = nullptr;
        bool _attached                     = false;
        MafiaNet::RakVoice _voice;
        VoiceRouter _router;
        std::vector<VoiceRouter::Speaker> _speakerScratch;
        VoiceRouter::RelayTable _tableScratch;
        std::vector<CrowdGroup> _crowdScratch;
        CrowdMixer _mixer;
        // Talkers whose frames the mixer gets, and since when, by the clock and by the mixer's own count.
        struct Followed {
            int64_t sinceMs = 0;
            uint64_t tick   = 0;
            bool ready      = false; // for good, and from the start if nobody heard them before that
        };
        std::unordered_map<uint64_t, Followed> _followed;
        // Those of them left out of their group until they are ready.
        std::vector<uint64_t> _warming;
        // Gives the listeners of a group whoever in it the mixer does not follow yet one by one instead,
        // in _tableScratch, until it does (kCrowdWarmUpMs).
        void WarmUpCrowds(int64_t nowMs);
        CrowdTalkers _crowdTalkers;
        int64_t _crowdTalkersAtMs = 0;
        void TellCrowdTalkers(int64_t nowMs);
        // Someone started talking since the table was built; see PublishRelayTable.
        bool _talkerStarted = false;
        // Every player heard this session: the relay can only forward for a talker in the table,
        // so it covers everyone who has spoken, not just who is talking now. A talker's very
        // first frame lands before they are in it and is dropped.
        std::unordered_set<uint64_t> _speakers;
        bool _relayTableDirty        = false;
        int64_t _relayTableBuiltAtMs = 0;

        // Shared with the relay on the network thread. Held only to swap a pointer or note an
        // arrival, never across a call into RakVoice. Taken inside _mutex, never around it.
        mutable std::mutex _relayMutex;
        // Speaker -> recipients, as the relay sees them. Replaced whole, never edited in place.
        struct Route {
            std::vector<MafiaNet::RakNetGUID> recipients;
            // In a group as well: the mixer gets their frames too.
            bool mixed = false;
        };
        using RouteTable = std::unordered_map<uint64_t, Route>;
        std::shared_ptr<const RouteTable> _relayTable;
        std::shared_ptr<const CrowdPlan> _crowdPlan;
        // Talker -> their latest relayed frame since the last Update.
        std::unordered_map<uint64_t, CrowdPlan::Clock> _arrivals;
        std::unordered_map<uint64_t, CrowdPlan::Clock> _arrivalsTaken;
        // Talker -> arrival time of their most recent frame. Presence is the talking flag.
        std::unordered_map<uint64_t, int64_t> _talking;
        // Talker -> their last frame, kept past the talking flag: for kRelaySlotHoldMs it holds
        // their place in the relay table, and its number is where a mix sent as them takes over.
        std::unordered_map<uint64_t, CrowdPlan::Clock> _lastFrame;
        std::vector<TalkingChange> _talkingChanges;
        // Player -> time of their last applied tier switch, and the switches still waiting on
        // it. The second is empty but for a client pressing faster than the floor.
        std::unordered_map<uint64_t, int64_t> _tierAppliedAtMs;
        std::unordered_map<uint64_t, VoiceTier> _pendingTiers;
        std::vector<TierChange> _tierChanges;
    };
} // namespace Framework::Voice
