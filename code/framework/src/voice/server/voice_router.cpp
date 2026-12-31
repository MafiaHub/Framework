/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_router.h"

#include <algorithm>
#include <cstddef>

namespace Framework::Voice {
    const VoiceRouter::PlayerState *VoiceRouter::Find(uint64_t guid) const {
        const auto it = _players.find(guid);
        return it == _players.end() ? nullptr : &it->second;
    }

    void VoiceRouter::SetDefaultRange(float meters) {
        _defaultRange = meters > 0.0f ? meters : kDefaultProximityRange;
    }

    void VoiceRouter::SetPlayerPosition(uint64_t guid, const glm::vec3 &pos) {
        PlayerState &state = _players[guid];
        state.position     = pos;
        state.placed       = true;
        state.avatarPass   = _avatarPass;
    }

    void VoiceRouter::SetPlayerVirtualWorld(uint64_t guid, MafiaNet::VirtualWorldId world) {
        _players[guid].virtualWorld = world;
    }

    MafiaNet::VirtualWorldId VoiceRouter::GetPlayerVirtualWorld(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state ? state->virtualWorld : MafiaNet::VIRTUAL_WORLD_DEFAULT;
    }

    void VoiceRouter::BeginAvatarPass() {
        _avatarPass++;
    }

    bool VoiceRouter::SetPlayerAvatar(uint64_t guid, const glm::vec3 &pos, MafiaNet::VirtualWorldId world, uint64_t avatar) {
        PlayerState &state = _players[guid];
        state.avatar       = avatar;
        const bool changed = !state.placed || state.virtualWorld != world;
        state.position     = pos;
        state.virtualWorld = world;
        state.placed       = true;
        state.avatarPass   = _avatarPass;
        return changed;
    }

    bool VoiceRouter::EndAvatarPass() {
        bool changed = false;
        for (auto &[guid, state] : _players) {
            if (state.placed && state.avatarPass != _avatarPass) {
                state.placed = false;
                changed      = true;
            }
        }

        return changed;
    }

    void VoiceRouter::RemovePlayer(uint64_t guid) {
        const PlayerState *leaving = Find(guid);
        const uint64_t avatar      = leaving != nullptr ? leaving->avatar : 0;
        _players.erase(guid);

        // A local mute naming the departed player must go too, or a recycled GUID would
        // silently inherit it. So must the slots they held, or it would inherit those.
        for (auto &entry : _players) {
            entry.second.locallyMuted.erase(guid);
            entry.second.heardApart.erase(avatar);
            std::erase(entry.second.heard, guid);
        }
    }

    void VoiceRouter::SetPlayerRange(uint64_t guid, float meters) {
        _players[guid].range = meters > 0.0f ? meters : 0.0f;
    }

    float VoiceRouter::GetPlayerRange(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state ? state->range : 0.0f;
    }

    void VoiceRouter::SetTierRange(VoiceTier tier, float meters) {
        if (tier >= VoiceTier::Count) {
            return;
        }

        _tierRanges[static_cast<size_t>(tier)] = meters > 0.0f ? meters : 0.0f;
    }

    float VoiceRouter::GetTierRange(VoiceTier tier) const {
        const float range = tier < VoiceTier::Count ? _tierRanges[static_cast<size_t>(tier)] : 0.0f;
        return range > 0.0f ? range : _defaultRange;
    }

    void VoiceRouter::SetPlayerTier(uint64_t guid, VoiceTier tier) {
        if (tier >= VoiceTier::Count) {
            return;
        }

        _players[guid].tier = tier;
    }

    VoiceTier VoiceRouter::GetPlayerTier(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state ? state->tier : VoiceTier::Normal;
    }

    float VoiceRouter::ResolveRange(const PlayerState &state) const {
        return state.range > 0.0f ? state.range : GetTierRange(state.tier);
    }

    float VoiceRouter::GetEffectivePlayerRange(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state ? ResolveRange(*state) : _defaultRange;
    }

    std::vector<uint64_t> VoiceRouter::GetPlayersWithRangeRules() const {
        std::vector<uint64_t> out;
        for (const auto &[guid, state] : _players) {
            if (state.range > 0.0f || state.tier != VoiceTier::Normal) {
                out.push_back(guid);
            }
        }

        return out;
    }

    void VoiceRouter::SetPlayerMuted(uint64_t guid, bool muted) {
        _players[guid].serverMuted = muted;
    }

    bool VoiceRouter::IsPlayerMuted(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state && state->serverMuted;
    }

    void VoiceRouter::SetLocalMute(uint64_t listener, uint64_t target, bool muted) {
        auto &state = _players[listener];
        if (muted) {
            state.locallyMuted.insert(target);
        }
        else {
            state.locallyMuted.erase(target);
        }
    }

    bool VoiceRouter::IsLocallyMuted(uint64_t listener, uint64_t target) const {
        const PlayerState *state = Find(listener);
        return state && state->locallyMuted.count(target) != 0;
    }

    void VoiceRouter::SetHeardApart(uint64_t listener, uint64_t avatar, bool apart) {
        auto &avatars = _players[listener].heardApart;
        if (!apart) {
            avatars.erase(avatar);
        }
        else if (avatar != 0 && avatars.size() < kMaxHeardApart) {
            avatars.insert(avatar);
        }
    }

    bool VoiceRouter::IsHeardApart(uint64_t listener, uint64_t target) const {
        const PlayerState *state  = Find(listener);
        const PlayerState *talker = Find(target);
        return state && talker && state->heardApart.contains(talker->avatar);
    }

    void VoiceRouter::SetPlayerDeaf(uint64_t guid, bool deaf) {
        _players[guid].deaf = deaf;
    }

    bool VoiceRouter::IsPlayerDeaf(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state && state->deaf;
    }

    void VoiceRouter::SetPlayerVoiceDisabled(uint64_t guid, bool disabled) {
        _players[guid].voiceDisabled = disabled;
    }

    bool VoiceRouter::IsPlayerVoiceDisabled(uint64_t guid) const {
        const PlayerState *state = Find(guid);
        return state && state->voiceDisabled;
    }

    bool VoiceRouter::CanSpeak(const PlayerState &state) {
        return state.placed && !state.serverMuted && !state.voiceDisabled;
    }

    bool VoiceRouter::Hears(const PlayerState &listener, uint64_t talker, const PlayerState &talkerState, float rangeSq, float &distSq) {
        if (!listener.placed || listener.deaf || listener.voiceDisabled || listener.locallyMuted.contains(talker)) {
            return false;
        }
        // Separate maps keep their own origins, so a player in another world can be "close".
        if (!MafiaNet::VirtualWorldsCanSee(talkerState.virtualWorld, listener.virtualWorld)) {
            return false;
        }

        const glm::vec3 delta = listener.position - talkerState.position;
        distSq                = glm::dot(delta, delta);
        return distSq <= rangeSq;
    }

    void VoiceRouter::ComputeRecipients(uint64_t talker, std::vector<uint64_t> &out) const {
        out.clear();

        const auto talkerIt = _players.find(talker);
        if (talkerIt == _players.end() || !CanSpeak(talkerIt->second)) {
            return;
        }

        const auto &talkerState = talkerIt->second;
        const float range       = ResolveRange(talkerState);
        const float rangeSq     = range * range;

        // Order is unspecified -- callers must not read anything into it.
        out.reserve(_players.size());

        for (const auto &[guid, state] : _players) {
            float distSq = 0.0f;
            if (guid != talker && Hears(state, talker, talkerState, rangeSq, distSq)) {
                out.push_back(guid);
            }
        }
    }

    bool VoiceRouter::InCrowd(const Listener &listener, uint64_t lastPass) const {
        // Three quarters of what it took to get in, so a gathering at the edge does not switch back and
        // forth with every breath.
        const uint64_t scale = lastPass != 0 && listener.state->crowdPass == lastPass ? 3 : 4;
        return listener.talkers * uint64_t {4} > _crowdSettings.talkers * scale && listener.streams * 4 > _crowdSettings.streams * scale;
    }

    void VoiceRouter::RememberHeard(PlayerState &listener) const {
        std::ranges::sort(listener.heard);
        listener.heardPass = _relayPass;
    }

    void VoiceRouter::ServeCrowds(const std::vector<Speaker> &speakers, size_t listenerCount, uint64_t lastPass, RelayTable &out, std::vector<CrowdGroup> &crowds) {
        bool planned = false;
        for (size_t i = 0; i < listenerCount; i++) {
            Listener &listener = _listeners[i];
            if (!InCrowd(listener, lastPass)) {
                continue;
            }

            // The groups are the same for every listener, and nobody pays for them outside a crowd.
            if (!planned) {
                planned = true;
                _crowdSpeakers.clear();
                for (const Speaker &speaker : speakers) {
                    const PlayerState *state = Find(speaker.guid);
                    if (state == nullptr || !CanSpeak(*state)) {
                        continue;
                    }
                    const bool whisper = state->range <= 0.0f && state->tier == VoiceTier::Whisper;
                    _crowdSpeakers.push_back({speaker.guid, state->position, state->virtualWorld, ResolveRange(*state), speaker.talking || speaker.recent, !whisper});
                }
                _planner.Begin(_crowdSpeakers, _crowdSettings);
            }

            PlayerState &state = *listener.state;
            _reach.assign(_crowdSpeakers.size(), {});
            for (size_t at = 0; at < _crowdSpeakers.size(); at++) {
                const CrowdPlanner::Speaker &speaker = _crowdSpeakers[at];
                const PlayerState &talker            = *Find(speaker.guid);
                const float rangeSq                  = speaker.range * speaker.range;
                float distSq                         = 0.0f;
                if (speaker.guid == listener.guid || !Hears(state, speaker.guid, talker, rangeSq * kCrowdRangeSlack * kCrowdRangeSlack, distSq)) {
                    continue;
                }
                const bool incumbent = std::ranges::binary_search(state.heard, speaker.guid);
                _reach[at]           = {distSq <= rangeSq, !state.heardApart.contains(talker.avatar), incumbent ? distSq * kIncumbentAdvantage * kIncumbentAdvantage : distSq};
            }

            _alone.clear();
            _planner.Serve(listener.guid, _reach, _alone);

            state.crowdPass = _relayPass;
            state.heard.clear();
            for (const uint32_t at : _alone) {
                out[_crowdSpeakers[at].guid].push_back(listener.guid);
                state.heard.push_back(_crowdSpeakers[at].guid);
            }
            RememberHeard(state);
            listener.candidates.clear();
        }

        if (planned) {
            _planner.Finish(crowds);
        }
    }

    void VoiceRouter::ComputeRelayTable(const std::vector<Speaker> &speakers, RelayTable &out, std::vector<CrowdGroup> *crowds) {
        out.clear();
        if (crowds != nullptr) {
            crowds->clear();
        }

        const size_t cap        = _maxTalkersPerListener;
        const uint64_t lastPass = _relayPass++;
        _lastPassCapped         = false;

        // Everyone who can receive anyone, in one contiguous pass the speakers scan instead of
        // the player map. Candidate vectors keep their capacity from the last pass.
        size_t listenerCount = 0;
        for (auto &[guid, state] : _players) {
            if (!state.placed || state.deaf || state.voiceDisabled) {
                continue;
            }
            if (listenerCount == _listeners.size()) {
                _listeners.emplace_back();
            }
            Listener &listener = _listeners[listenerCount++];
            listener.guid      = guid;
            listener.state     = &state;
            listener.candidates.clear();
            listener.talkers = 0;
            listener.streams = 0;
            // A set the player was given longer ago than the last pass makes nobody an incumbent.
            if (state.heardPass != lastPass) {
                state.heard.clear();
            }
        }

        // Talkers first, then those between two words, then by rank; the guid breaks ties so a
        // pass is deterministic.
        const auto ahead = [](const Candidate &a, const Candidate &b) {
            if (a.activity != b.activity) {
                return a.activity > b.activity;
            }
            if (a.rank != b.rank) {
                return a.rank < b.rank;
            }
            return a.speaker < b.speaker;
        };
        constexpr float kIncumbentScale = kIncumbentAdvantage * kIncumbentAdvantage; // on distance squared
        const bool mayCrowd             = crowds != nullptr && cap == 0 && _crowdSettings.enabled;

        for (const Speaker &speaker : speakers) {
            const PlayerState *talkerState = Find(speaker.guid);
            if (talkerState == nullptr || !CanSpeak(*talkerState)) {
                continue;
            }

            const float range   = ResolveRange(*talkerState);
            const float rangeSq = range * range;
            _audience.clear();
            for (size_t i = 0; i < listenerCount; i++) {
                Listener &listener = _listeners[i];
                float distSq       = 0.0f;
                if (listener.guid == speaker.guid || !Hears(*listener.state, speaker.guid, *talkerState, rangeSq, distSq)) {
                    continue;
                }

                auto &candidates = listener.candidates;
                Candidate candidate {speaker.guid, distSq, static_cast<uint8_t>(speaker.talking ? 2 : (speaker.recent ? 1 : 0))};
                if (cap == 0) {
                    candidates.push_back(candidate);
                    if (mayCrowd && candidate.activity > 0) {
                        _audience.push_back(static_cast<uint32_t>(i));
                    }
                    continue;
                }

                // Only the best `cap` are kept, as a heap with the one to give up first on top, so
                // a listener in a crowd costs a slot's worth of memory rather than the crowd's.
                const std::vector<uint64_t> &heard = listener.state->heard;
                if (std::binary_search(heard.begin(), heard.end(), candidate.speaker)) {
                    candidate.rank *= kIncumbentScale;
                }
                if (candidates.size() < cap) {
                    candidates.push_back(candidate);
                    std::push_heap(candidates.begin(), candidates.end(), ahead);
                    continue;
                }
                _lastPassCapped = true;
                if (ahead(candidate, candidates.front())) {
                    std::pop_heap(candidates.begin(), candidates.end(), ahead);
                    candidates.back() = candidate;
                    std::push_heap(candidates.begin(), candidates.end(), ahead);
                }
            }
            for (const uint32_t i : _audience) {
                _listeners[i].talkers++;
                _listeners[i].streams += _audience.size();
            }
        }

        if (mayCrowd) {
            ServeCrowds(speakers, listenerCount, lastPass, out, *crowds);
        }

        for (size_t i = 0; i < listenerCount; i++) {
            Listener &listener = _listeners[i];
            if (listener.candidates.empty()) {
                continue;
            }

            for (const Candidate &candidate : listener.candidates) {
                out[candidate.speaker].push_back(listener.guid);
            }

            // Without a cap nobody is ever ranked, so there is nothing to remember.
            if (cap != 0) {
                std::vector<uint64_t> &heard = listener.state->heard;
                heard.clear();
                for (const Candidate &candidate : listener.candidates) {
                    heard.push_back(candidate.speaker);
                }
                RememberHeard(*listener.state);
            }
        }
    }
} // namespace Framework::Voice
