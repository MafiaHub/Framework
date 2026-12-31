/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_server.h"

#include "voice/voice_config.h"

#include <logging/logger.h>
#include <mafianet/message_identifiers.h>
#include <networking/channels.h>
#include <networking/network_server.h>
#include <networking/replication/components.h>
#include <networking/replication/replication_manager.h>
#include <networking/replication/world.h>
#include <networking/rpc/voice_settings.h>
#include <utils/time.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace Framework::Voice {
    VoiceServer::VoiceServer() {
        _voice.SetFrameLifetime(kFrameLifetimeMs);
    }

    bool VoiceServer::Init(Networking::NetworkServer *server) {
        if (server == nullptr || server->GetPeer() == nullptr) {
            return false;
        }

        _server = server;

        // Relay host only. RakVoice hands every ID_RAKVOICE_RELAY_DATA packet to OnVoiceFrame on
        // RakPeer's network thread, before Receive, so frames keep flowing through a stalled tick.
        //
        // SetRelayMode is deliberately NOT set. It is the flag a talking/listening client
        // enables: it opens a self-keyed encoder channel and makes Update() walk the relay
        // reap branch. A host neither encodes nor decodes -- RelayFrame ignores relayMode
        // entirely -- so setting it would only put the plugin in a contradictory state.
        // No Init() call either, so no codec is ever allocated here.
        _voice.SetRelayHost([this](MafiaNet::Packet *packet) {
            OnVoiceFrame(packet);
        });
        _voice.SetOrderingChannels(Framework::Networking::ToOrderingChannel(Framework::Networking::Channel::VoiceFrames), Framework::Networking::ToOrderingChannel(Framework::Networking::Channel::VoiceControl));
        _voice.SetRelayBatching(kRelayBatchMs);
        server->GetPeer()->AttachPlugin(&_voice);
        _attached = true;

        // The mixes go out as the relay's own frames do. RakPeer takes a datagram from any thread, and
        // Shutdown stops the mixer before the peer can go.
        _mixer.Start([peer = server->GetPeer()](uint64_t listener, const uint8_t *data, uint32_t length) {
            MafiaNet::DatagramSendOptions options;
            options.priority        = MafiaNet::Priority::Immediate;
            options.reliability     = MafiaNet::Reliability::Unreliable;
            options.orderingChannel = Framework::Networking::ToOrderingChannel(Framework::Networking::Channel::VoiceFrames);
            options.lifetimeMs      = kFrameLifetimeMs;
            options.splitIfTooLarge = true;
            peer->SendDatagram(reinterpret_cast<const char *>(data), static_cast<int>(length), options, MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(listener)));
        });

        // Debug, not info: no client on any platform can produce or consume a frame until the
        // client half lands, so announcing this on every server would only mislead operators.
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Voice relay attached");
        return true;
    }

    VoiceServer::~VoiceServer() {
        // RakPeer holds a raw PluginInterface2* and PluginInterface2's destructor does not
        // self-detach, so a VoiceServer destroyed while still attached would leave the peer
        // with a dangling pointer. This object is owned outside NetworkPeer, so its lifetime
        // is not tied to the peer's; detach here rather than depending on member declaration
        // order in whatever owns it.
        Shutdown();
    }

    void VoiceServer::Shutdown() {
        const std::lock_guard lock(_mutex);
        // Idempotent: the explicit shutdown path and the destructor both land here. DetachPlugin
        // waits for a relay in flight, so nothing below races one.
        if (_attached && _server != nullptr && _server->GetPeer() != nullptr) {
            _server->GetPeer()->DetachPlugin(&_voice);
        }
        _attached = false;
        // Its thread takes none of this class's locks.
        _mixer.Stop();
        _server = nullptr;
        {
            std::lock_guard<std::mutex> lock(_relayMutex);
            _relayTable.reset();
            _crowdPlan.reset();
            _arrivals.clear();
        }
        _arrivalsTaken.clear();
        _speakers.clear();
        _relayTableDirty     = false;
        _talkerStarted       = false;
        _relayTableBuiltAtMs = 0;
        _followed.clear();
        _crowdTalkers.Clear();
        _crowdTalkersAtMs = 0;
        _talking.clear();
        _lastFrame.clear();
        _talkingChanges.clear();
        _tierAppliedAtMs.clear();
        _pendingTiers.clear();
        _tierChanges.clear();
    }

    void VoiceServer::Update() {
        const std::lock_guard lock(_mutex);
        TakeArrivals();

        // The tier switches that were waiting on the floor, and retiring talkers who went quiet,
        // since silence produces no packet to notice.
        const int64_t nowMs = Utils::Time::GetTime();
        for (auto it = _pendingTiers.begin(); it != _pendingTiers.end();) {
            it = ApplyTierRequest(it->first, it->second, nowMs) ? _pendingTiers.erase(it) : std::next(it);
        }

        for (auto it = _talking.begin(); it != _talking.end();) {
            if ((nowMs - it->second) <= static_cast<int64_t>(kTalkingTimeoutMs)) {
                ++it;
                continue;
            }

            const uint64_t guid = it->first;
            it                  = _talking.erase(it);
            _talkingChanges.push_back({guid, false});
        }

        PublishRelayTable();
        TellCrowdTalkers(nowMs);
    }

    void VoiceServer::TellCrowdTalkers(int64_t nowMs) {
        if (_server == nullptr || nowMs - _crowdTalkersAtMs < static_cast<int64_t>(kCrowdTalkersMs)) {
            return;
        }
        _crowdTalkersAtMs = nowMs;

        // Only _mutex's holder replaces _crowdPlan.
        static const CrowdPlan kNoCrowd;
        const CrowdPlan &plan = _crowdPlan != nullptr ? *_crowdPlan : kNoCrowd;
        _crowdTalkers.Update(
            plan.groups,
            [&](uint64_t player) {
                // Held across the gaps between words as a client holds those it hears alone.
                const auto last = _lastFrame.find(player);
                return last != _lastFrame.end() && last->second.atMs != 0 && nowMs - last->second.atMs < static_cast<int64_t>(kSpeakerTalkingHoldMs);
            },
            [&](uint64_t listener, CrowdTalkers::Changes &changes) {
                // On voice's own channel: nothing of the game's waits for it, nor it for the game.
                _server->SendRPC(changes, MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(listener)), MafiaNet::Priority::Medium, MafiaNet::Reliability::ReliableOrdered, Networking::Channel::VoiceControl);
            });
    }

    void VoiceServer::TakeArrivals() {
        {
            std::lock_guard<std::mutex> lock(_relayMutex);
            _arrivals.swap(_arrivalsTaken);
        }

        for (const auto &[talker, frame] : _arrivalsTaken) {
            MarkTalking(talker, frame.atMs);
            _lastFrame[talker] = frame;
            _relayTableDirty |= _speakers.insert(talker).second;
        }
        _arrivalsTaken.clear();
    }

    std::vector<MafiaNet::RakNetGUID> VoiceServer::GetRelayRecipients(uint64_t talker) const {
        std::shared_ptr<const RouteTable> table;
        {
            std::lock_guard<std::mutex> lock(_relayMutex);
            table = _relayTable;
        }

        if (table == nullptr) {
            return {};
        }

        const auto it = table->find(talker);
        return it != table->end() ? it->second.recipients : std::vector<MafiaNet::RakNetGUID> {};
    }

    std::vector<CrowdGroup> VoiceServer::GetCrowdGroups() const {
        std::lock_guard<std::mutex> lock(_relayMutex);
        return _crowdPlan != nullptr ? _crowdPlan->groups : std::vector<CrowdGroup> {};
    }

    void VoiceServer::SetCrowdSettings(const CrowdSettings &settings) {
        const std::lock_guard lock(_mutex);
        _router.SetCrowdSettings(settings);
        InvalidateRecipients();
    }

    CrowdSettings VoiceServer::GetCrowdSettings() const {
        const std::lock_guard lock(_mutex);
        return _router.GetCrowdSettings();
    }

    void VoiceServer::WarmUpCrowds(int64_t nowMs) {
        const uint64_t tick = _mixer.GetStats().ticks;
        std::unordered_map<uint64_t, Followed> followed;
        std::vector<uint64_t> audience;
        std::vector<uint64_t> waiting;
        _warming.clear();
        for (CrowdGroup &group : _crowdScratch) {
            std::ranges::sort(group.listeners);
            waiting.clear();
            for (const uint64_t member : group.members) {
                const auto [at, added] = followed.try_emplace(member, Followed {nowMs, tick, false});
                Followed &state        = at->second;
                if (added) {
                    if (const auto known = _followed.find(member); known != _followed.end()) {
                        state = known->second;
                    }
                    else {
                        // Only _mutex's holder replaces _relayTable.
                        const auto route = _relayTable != nullptr ? _relayTable->find(member) : RouteTable::const_iterator {};
                        const auto last  = _lastFrame.find(member);
                        state.ready      = _relayTable == nullptr || route == _relayTable->end() || route->second.recipients.empty() || last == _lastFrame.end() || nowMs - last->second.atMs > static_cast<int64_t>(kRelaySlotHoldMs);
                    }
                    // One more than that: a tick under way when the plan was made still ran on the one before.
                    state.ready = state.ready || (nowMs - state.sinceMs >= static_cast<int64_t>(kCrowdWarmUpMs) && tick - state.tick > kCrowdWarmUpFrames);
                }
                if (!state.ready) {
                    waiting.push_back(member);
                }
            }
            if (waiting.empty()) {
                continue;
            }

            // The others stay mixed: taking a whole group apart for one who walks into it moves every
            // voice in it twice. Not without the voice it goes out as, nor for a single one left.
            const bool whole = group.members.size() - waiting.size() < 2 || std::ranges::find(waiting, group.voice) != waiting.end();
            for (const uint64_t member : whole ? group.members : waiting) {
                _router.ComputeRecipients(member, audience);
                std::vector<uint64_t> &alone = _tableScratch[member];
                std::ranges::copy_if(audience, std::back_inserter(alone), [&group](uint64_t listener) {
                    return std::ranges::binary_search(group.listeners, listener);
                });
            }
            if (whole) {
                group.listeners.clear();
                continue;
            }
            std::erase_if(group.members, [&waiting](uint64_t member) {
                return std::ranges::find(waiting, member) != waiting.end();
            });
            _warming.insert(_warming.end(), waiting.begin(), waiting.end());
        }
        _followed = std::move(followed);
    }

    void VoiceServer::PublishRelayTable() {
        // Rebuilt whole on one clock, so many speakers cost one rebuild per interval rather than
        // one per tick as their individual intervals expire.
        const int64_t nowMs   = Utils::Time::GetTime();
        const int64_t sinceMs = nowMs - _relayTableBuiltAtMs;
        // A talker starting is not a rule change, so it waits out a shorter interval rather than
        // none: every start would otherwise cost a rebuild in a crowd. It lets a nearer newcomer
        // take a full listener's slot without waiting for the refresh, so it counts only while the
        // cap is leaving someone out: otherwise the newcomer already reaches everyone in range.
        const bool talkStartDue = _talkerStarted && _router.WasLastRelayTableCapped() && sinceMs >= static_cast<int64_t>(kRecipientTalkStartRefreshMs);
        const bool due          = _relayTableDirty || sinceMs >= static_cast<int64_t>(kRecipientRefreshMs) || talkStartDue;
        if (!due) {
            return;
        }
        _relayTableDirty     = false;
        _talkerStarted       = false;
        _relayTableBuiltAtMs = nowMs;

        _speakerScratch.clear();
        _speakerScratch.reserve(_speakers.size());
        for (const uint64_t speaker : _speakers) {
            const auto last   = _lastFrame.find(speaker);
            const bool recent = last != _lastFrame.end() && (nowMs - last->second.atMs) <= static_cast<int64_t>(kRelaySlotHoldMs);
            _speakerScratch.push_back({speaker, _talking.contains(speaker), recent});
        }
        _router.ComputeRelayTable(_speakerScratch, _tableScratch, &_crowdScratch);
        WarmUpCrowds(nowMs);

        auto table = std::make_shared<RouteTable>();
        table->reserve(_tableScratch.size());
        for (const auto &[speaker, listeners] : _tableScratch) {
            std::vector<MafiaNet::RakNetGUID> &guids = (*table)[speaker].recipients;
            guids.reserve(listeners.size());
            for (const uint64_t guid : listeners) {
                guids.push_back(MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(guid)));
            }
        }

        // Only this thread, under _mutex, replaces _crowdPlan.
        const std::shared_ptr<const CrowdPlan> last = _crowdPlan;
        std::shared_ptr<CrowdPlan> plan;
        if (!_crowdScratch.empty() || last != nullptr) {
            plan       = std::make_shared<CrowdPlan>();
            plan->atMs = Utils::Time::GetTime();
            plan->groups.swap(_crowdScratch);
            for (const CrowdGroup &group : plan->groups) {
                plan->voices.push_back(_lastFrame[group.voice]);
                for (const uint64_t member : group.members) {
                    (*table)[member].mixed = true;
                }
            }
            plan->warming = _warming;
            for (const uint64_t talker : plan->warming) {
                (*table)[talker].mixed = true;
            }
            for (size_t i = 0; last != nullptr && i < last->groups.size(); i++) {
                const CrowdGroup &group = last->groups[i];
                const auto alone        = _tableScratch.find(group.voice);
                if (alone == _tableScratch.end()) {
                    continue;
                }
                std::vector<uint64_t> &listeners = alone->second;
                std::ranges::sort(listeners);
                for (const uint64_t listener : group.listeners) {
                    if (std::ranges::binary_search(listeners, listener)) {
                        plan->relayed.emplace_back(listener, group.voice);
                    }
                }
            }
            std::ranges::sort(plan->relayed);
            // Those who got a member alone until now, and get them in the group from here on.
            for (const CrowdGroup &group : plan->groups) {
                for (const uint64_t member : group.members) {
                    const auto route = _relayTable != nullptr ? _relayTable->find(member) : RouteTable::const_iterator {};
                    if (member == group.voice || _relayTable == nullptr || route == _relayTable->end()) {
                        continue;
                    }
                    for (const MafiaNet::RakNetGUID &guid : route->second.recipients) {
                        const auto listener = static_cast<uint64_t>(MafiaNet::ToPeerGuid(guid));
                        if (std::ranges::binary_search(group.listeners, listener)) {
                            plan->absorbed.emplace_back(listener, member);
                        }
                    }
                }
            }
            if (plan->groups.empty() && last->groups.empty()) {
                plan.reset();
            }
        }

        // The plan first, so that no frame reaches the mixer before it knows whose it is.
        _mixer.SetPlan(plan);
        std::lock_guard<std::mutex> lock(_relayMutex);
        _relayTable = std::move(table);
        _crowdPlan  = std::move(plan);
    }

    void VoiceServer::SyncAvatars(Networking::Replication::ReplicationManager &replication) {
        // Avatars, not every owned entity: a delegated NPC or ridden horse carries the player's
        // guid too, and taking it would move their voice to wherever that entity stands. They are
        // read under the world's lock, before this class's is taken.
        struct Avatar {
            uint64_t peer;
            glm::vec3 position;
            MafiaNet::VirtualWorldId world;
        };
        std::vector<Avatar> avatars;
        Networking::Replication::World &world = replication.GetWorld();
        for (const auto &[peer, id] : replication.GetViewerIds()) {
            if (const auto avatar = world.Read(id)) {
                const auto *transform = avatar.Get<Networking::Replication::Transform>();
                const auto *streaming = avatar.Get<Networking::Replication::Streaming>();
                avatars.push_back({static_cast<uint64_t>(peer), transform ? transform->position : glm::vec3(0.0f), streaming ? streaming->dimension : 0u});
            }
        }

        const std::lock_guard lock(_mutex);
        bool audibilityChanged = false;
        _router.BeginAvatarPass();
        for (const Avatar &avatar : avatars) {
            audibilityChanged |= _router.SetPlayerAvatar(avatar.peer, avatar.position, avatar.world);
        }
        audibilityChanged |= _router.EndAvatarPass();

        // Moves ride the refresh interval; a world change, or an avatar appearing or going, cuts
        // or restores audio now, in both directions.
        if (audibilityChanged) {
            InvalidateRecipients();
        }
    }

    void VoiceServer::MarkTalking(uint64_t talker, int64_t nowMs) {
        const auto [it, inserted] = _talking.emplace(talker, nowMs);
        it->second                = nowMs;
        if (inserted) {
            _talkingChanges.push_back({talker, true});
            _talkerStarted = true;
        }
    }

    bool VoiceServer::IsPlayerTalking(uint64_t guid) const {
        const std::lock_guard lock(_mutex);
        return _talking.contains(guid);
    }

    void VoiceServer::DrainTalkingChanges(std::vector<TalkingChange> &out) {
        const std::lock_guard lock(_mutex);
        out.clear();
        out.swap(_talkingChanges);
    }

    void VoiceServer::OnPlayerDisconnect(uint64_t guid) {
        const std::lock_guard lock(_mutex);
        _router.RemovePlayer(guid);
        // No stop edge: the avatar is torn down by the replication pass that sees the connection close,
        // which RakNet fires before this runs, so the event could not name the player.
        {
            std::lock_guard<std::mutex> lock(_relayMutex);
            _arrivals.erase(guid);
        }
        _talking.erase(guid);
        _lastFrame.erase(guid);
        _speakers.erase(guid);
        _tierAppliedAtMs.erase(guid);
        _pendingTiers.erase(guid);
        _crowdTalkers.Forget(guid);
        InvalidateRecipients();
    }

    void VoiceServer::InvalidateRecipients() {
        _relayTableDirty = true;
    }

    Networking::RPC::VoiceSettings VoiceServer::BuildSettings() const {
        Networking::RPC::VoiceSettings payload;
        payload.proximityRange = _router.GetDefaultRange();
        payload.tierRanges     = _router.GetTierRanges();
        return payload;
    }

    Networking::RPC::VoiceSpeakerRange VoiceServer::BuildPlayerRange(uint64_t guid) const {
        Networking::RPC::VoiceSpeakerRange payload;
        payload.player = guid;
        payload.range  = _router.GetPlayerRange(guid);
        payload.tier   = static_cast<uint8_t>(_router.GetPlayerTier(guid));
        return payload;
    }

    void VoiceServer::SetProximityRange(float meters) {
        const std::lock_guard lock(_mutex);
        _router.SetDefaultRange(meters);
        InvalidateRecipients();

        if (_server != nullptr) {
            Networking::RPC::VoiceSettings payload = BuildSettings();
            _server->BroadcastRPC(payload);
        }
    }

    void VoiceServer::SetMaxTalkersPerListener(uint32_t count) {
        const std::lock_guard lock(_mutex);
        // Allowed, since a project may have its reasons, but said: a cap decides who each
        // listener loses, and that differs from one listener to the next.
        if (count != 0) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Voice relays at most {} talkers to a listener: in a larger crowd, who is heard depends on who listens", count);
        }
        _router.SetMaxTalkersPerListener(count);
        InvalidateRecipients();
    }

    uint32_t VoiceServer::GetMaxTalkersPerListener() const {
        const std::lock_guard lock(_mutex);
        return _router.GetMaxTalkersPerListener();
    }

    void VoiceServer::SetTierRange(VoiceTier tier, float meters) {
        const std::lock_guard lock(_mutex);
        _router.SetTierRange(tier, meters);
        InvalidateRecipients();

        if (_server != nullptr) {
            Networking::RPC::VoiceSettings payload = BuildSettings();
            _server->BroadcastRPC(payload);
        }
    }

    void VoiceServer::SetPlayerRange(uint64_t guid, float meters) {
        const std::lock_guard lock(_mutex);
        _router.SetPlayerRange(guid, meters);
        InvalidateRecipients();

        // Broadcast, not sent to the talker: it is every listener's mixer that has to know
        // how far this voice carries.
        if (_server != nullptr) {
            Networking::RPC::VoiceSpeakerRange payload = BuildPlayerRange(guid);
            _server->BroadcastRPC(payload);
        }
    }

    void VoiceServer::SetPlayerMuted(uint64_t guid, bool muted) {
        const std::lock_guard lock(_mutex);
        _router.SetPlayerMuted(guid, muted);
        InvalidateRecipients();
    }

    void VoiceServer::SetPlayerDeaf(uint64_t guid, bool deaf) {
        const std::lock_guard lock(_mutex);
        _router.SetPlayerDeaf(guid, deaf);
        InvalidateRecipients();
    }

    void VoiceServer::ApplyChanges() {
        const std::lock_guard lock(_mutex);
        PublishRelayTable();
    }

    void VoiceServer::SetPlayerTier(uint64_t guid, VoiceTier tier) {
        const std::lock_guard lock(_mutex);
        if (tier >= VoiceTier::Count || _router.GetPlayerTier(guid) == tier) {
            return;
        }

        _router.SetPlayerTier(guid, tier);
        InvalidateRecipients();

        // The talker included, for their own indicator.
        if (_server != nullptr) {
            Networking::RPC::VoiceSpeakerRange payload = BuildPlayerRange(guid);
            _server->BroadcastRPC(payload);
        }
    }

    void VoiceServer::SendSettingsTo(MafiaNet::RakNetGUID guid) {
        const std::lock_guard lock(_mutex);
        if (_server == nullptr) {
            return;
        }

        Networking::RPC::VoiceSettings settings = BuildSettings();
        _server->SendRPC(settings, guid);

        for (const uint64_t player : _router.GetPlayersWithRangeRules()) {
            Networking::RPC::VoiceSpeakerRange payload = BuildPlayerRange(player);
            _server->SendRPC(payload, guid);
        }
    }

    void VoiceServer::OnTierRequest(uint64_t guid, uint8_t tier) {
        const std::lock_guard lock(_mutex);
        if (tier >= std::to_underlying(VoiceTier::Count)) {
            return;
        }

        const VoiceTier requested = static_cast<VoiceTier>(tier);
        if (ApplyTierRequest(guid, requested, Utils::Time::GetTime())) {
            _pendingTiers.erase(guid);
        }
        else {
            _pendingTiers[guid] = requested;
        }
    }

    bool VoiceServer::ApplyTierRequest(uint64_t guid, VoiceTier tier, int64_t nowMs) {
        // A request for the tier already held changes nothing anyone needs telling, and is what
        // every client sends on connect.
        if (_router.GetPlayerTier(guid) == tier) {
            return true;
        }

        // Every applied switch is a broadcast to the whole server, so a client that ignores its
        // own pacing is paced here instead.
        const auto it = _tierAppliedAtMs.find(guid);
        if (it != _tierAppliedAtMs.end() && (nowMs - it->second) < static_cast<int64_t>(kTierChangeFloorMs)) {
            return false;
        }

        _tierAppliedAtMs[guid] = nowMs;
        SetPlayerTier(guid, tier);
        _tierChanges.push_back({guid, tier});
        return true;
    }

    void VoiceServer::DrainTierChanges(std::vector<TierChange> &out) {
        const std::lock_guard lock(_mutex);
        out.clear();
        out.swap(_tierChanges);
    }

    void VoiceServer::OnPlayerPreference(uint64_t guid, bool enabled) {
        const std::lock_guard lock(_mutex);
        if (_router.IsPlayerVoiceDisabled(guid) == !enabled) {
            return;
        }

        _router.SetPlayerVoiceDisabled(guid, !enabled);
        InvalidateRecipients();
    }

    void VoiceServer::OnPlayerVolumes(uint64_t guid, const Networking::RPC::VoicePlayerVolumes &payload, Networking::Replication::World &world) {
        // Read under the world's lock, before this class's is taken, as SyncAvatars does. An id that
        // names no avatar is somebody who left while this was on its way.
        std::vector<std::pair<uint64_t, bool>> changes;
        changes.reserve(payload.changes.size());
        for (const Networking::RPC::VoicePlayerVolumes::Change &change : payload.changes) {
            if (const auto entity = world.Read(change.player)) {
                if (const auto *avatar = entity.Get<Networking::Replication::Avatar>()) {
                    changes.emplace_back(static_cast<uint64_t>(avatar->player), change.adjusted);
                }
            }
        }

        // No rebuild for it: nobody is heard more or less, and the next refresh is soon enough.
        const std::lock_guard lock(_mutex);
        for (const auto &[talker, adjusted] : changes) {
            _router.SetHeardApart(guid, talker, adjusted);
        }
    }

    void VoiceServer::OnVoiceFrame(MafiaNet::Packet *packet) {
        if (packet == nullptr || packet->length == 0) {
            return;
        }

        // The relay format is defined from byte 0: MafiaNet writes the id there and both of
        // its readers use fixed offsets from it, so a timestamp-prefixed relay frame cannot
        // be parsed at all. The dispatcher upstream identifies packets through
        // GetPacketDataOffset(), which skips an ID_TIMESTAMP prefix, so the two would
        // disagree if such a frame ever arrived. Assert the invariant here rather than
        // threading an offset through a format that has nowhere to put it -- MafiaNet's
        // RelayFrame rejects the same mismatch, so today this is belt and braces.
        if (packet->data[0] != ID_RAKVOICE_RELAY_DATA) {
            return;
        }

        // A frame carrying nothing past the relay header is useless to every receiver, which
        // drops it on the same test. Rejecting it here denies an amplification primitive: the
        // fan-out below multiplies one inbound packet into one send per in-range listener, so
        // a client spamming header-only frames would cost the server that multiple in egress.
        if (packet->length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE) {
            return;
        }

        // Upper bound for the same reason: RelayFrame forwards the payload verbatim once per
        // recipient, so an oversized "frame" from a modified client would be amplified across
        // the whole proximity set. No legitimate frame exceeds one maximum Opus packet.
        if (packet->length > MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + MafiaNet::RAKVOICE_MAX_OPUS_PACKET_SIZE) {
            return;
        }

        const MafiaNet::RakNetGUID origin = MafiaNet::RakVoice::ReadRelayOrigin(packet);
        if (origin == MafiaNet::UNASSIGNED_RAKNET_GUID) {
            return;
        }

        // A client may only speak as itself. Without this check a modified client could
        // stamp someone else's GUID and impersonate them.
        if (origin != packet->guid) {
            return;
        }

        const uint64_t talker = static_cast<uint64_t>(MafiaNet::ToPeerGuid(origin));
        const int64_t nowMs   = Utils::Time::GetTime();
        uint16_t sequence     = 0;
        std::memcpy(&sequence, packet->data + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, sizeof(sequence));

        // Noted whether or not anyone hears it: a talker with nobody in earshot is still talking.
        std::shared_ptr<const RouteTable> table;
        {
            std::lock_guard<std::mutex> lock(_relayMutex);
            _arrivals[talker] = {sequence, nowMs};
            table             = _relayTable;
        }

        if (table == nullptr) {
            return;
        }

        const auto it = table->find(talker);
        if (it == table->end()) {
            return;
        }

        if (it->second.mixed) {
            _mixer.Push(talker, sequence, packet->data + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, packet->length - MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, nowMs);
        }
        _voice.RelayFrame(packet, it->second.recipients.data(), static_cast<int>(it->second.recipients.size()));
    }
} // namespace Framework::Voice
