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

    bool VoiceRouter::SetPlayerAvatar(uint64_t guid, const glm::vec3 &pos, MafiaNet::VirtualWorldId world) {
        PlayerState &state = _players[guid];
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
        _players.erase(guid);

        // A local mute naming the departed player must go too, or a recycled GUID would
        // silently inherit it. So must the slots they held, or it would inherit those.
        for (auto &entry : _players) {
            entry.second.locallyMuted.erase(guid);
        }
        _heardLastPass.erase(guid);
        for (auto &entry : _heardLastPass) {
            entry.second.erase(guid);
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

    void VoiceRouter::ComputeRelayTable(const std::vector<Speaker> &speakers, RelayTable &out) {
        out.clear();

        // Everyone who can receive anyone, in one contiguous pass the speakers scan instead of
        // the player map. Candidate vectors keep their capacity from the last pass.
        size_t listenerCount = 0;
        for (const auto &[guid, state] : _players) {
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
        }

        for (const Speaker &speaker : speakers) {
            const PlayerState *talkerState = Find(speaker.guid);
            if (talkerState == nullptr || !CanSpeak(*talkerState)) {
                continue;
            }

            const float range   = ResolveRange(*talkerState);
            const float rangeSq = range * range;
            for (size_t i = 0; i < listenerCount; i++) {
                Listener &listener = _listeners[i];
                float distSq       = 0.0f;
                if (listener.guid != speaker.guid && Hears(*listener.state, speaker.guid, *talkerState, rangeSq, distSq)) {
                    listener.candidates.push_back({speaker.guid, distSq, speaker.talking});
                }
            }
        }

        const size_t cap                = _maxTalkersPerListener;
        constexpr float kIncumbentScale = kIncumbentAdvantage * kIncumbentAdvantage; // on distance squared
        std::unordered_map<uint64_t, std::unordered_set<uint64_t>> heard;
        for (size_t i = 0; i < listenerCount; i++) {
            Listener &listener = _listeners[i];
            auto &candidates   = listener.candidates;
            if (candidates.empty()) {
                continue;
            }

            size_t admitted = candidates.size();
            if (cap != 0 && candidates.size() > cap) {
                if (const auto last = _heardLastPass.find(listener.guid); last != _heardLastPass.end()) {
                    for (Candidate &candidate : candidates) {
                        if (last->second.contains(candidate.speaker)) {
                            candidate.rank *= kIncumbentScale;
                        }
                    }
                }

                // Talkers first, then by rank; the guid breaks ties so a pass is deterministic.
                std::nth_element(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(cap), candidates.end(), [](const Candidate &a, const Candidate &b) {
                    if (a.talking != b.talking) {
                        return a.talking;
                    }
                    if (a.rank != b.rank) {
                        return a.rank < b.rank;
                    }
                    return a.speaker < b.speaker;
                });
                admitted = cap;
            }

            auto &kept = heard[listener.guid];
            for (size_t c = 0; c < admitted; c++) {
                out[candidates[c].speaker].push_back(listener.guid);
                kept.insert(candidates[c].speaker);
            }
        }

        _heardLastPass = std::move(heard);
    }
} // namespace Framework::Voice
