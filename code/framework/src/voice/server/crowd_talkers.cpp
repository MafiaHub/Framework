/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "crowd_talkers.h"

#include <algorithm>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace Framework::Voice {
    void CrowdTalkers::List(const Mix &mix, std::vector<Known> &out) {
        out.push_back({mix.voice, mix.voice, mix.voiceTalks});
        for (const uint64_t talker : mix.talkers) {
            out.push_back({talker, mix.voice, true});
        }
    }

    void CrowdTalkers::Update(const std::vector<CrowdGroup> &groups, IsTalking isTalking, Send send) {
        if (groups.empty() && _mixes.empty()) {
            return;
        }

        std::vector<Mix> mixes;
        mixes.reserve(groups.size());
        for (const CrowdGroup &group : groups) {
            if (group.listeners.empty()) {
                continue;
            }
            Mix &mix  = mixes.emplace_back();
            mix.voice = group.voice;
            for (const uint64_t member : group.members) {
                if (!isTalking(member)) {
                    continue;
                }
                if (member == group.voice) {
                    mix.voiceTalks = true;
                }
                else {
                    mix.talkers.push_back(member);
                }
            }
            mix.listeners = group.listeners;
            std::ranges::sort(mix.talkers);
            std::ranges::sort(mix.listeners);
        }

        std::vector<Listener> listeners;
        std::unordered_map<uint64_t, size_t> indexOf;
        const auto find = [&](uint64_t guid) -> Listener & {
            const auto [at, added] = indexOf.try_emplace(guid, listeners.size());
            if (added) {
                listeners.push_back({guid, {}, {}});
            }
            return listeners[at->second];
        };
        for (uint32_t i = 0; i < _mixes.size(); i++) {
            for (const uint64_t guid : _mixes[i].listeners) {
                find(guid).before.push_back(i);
            }
        }
        for (uint32_t i = 0; i < mixes.size(); i++) {
            for (const uint64_t guid : mixes[i].listeners) {
                find(guid).now.push_back(i);
            }
        }

        std::vector<Known> before;
        std::vector<Known> now;
        std::vector<Known> news;
        for (const Listener &listener : listeners) {
            // Mixes that say what they said are most of them, and are left out on both sides.
            before.clear();
            now.clear();
            std::vector<uint32_t> old = listener.before;
            for (const uint32_t i : listener.now) {
                const auto same = std::ranges::find_if(old, [&](uint32_t j) {
                    return _mixes[j].SaysAsMuchAs(mixes[i]);
                });
                if (same != old.end()) {
                    old.erase(same);
                    continue;
                }
                List(mixes[i], now);
            }
            for (const uint32_t j : old) {
                List(_mixes[j], before);
            }
            if (before.empty() && now.empty()) {
                continue;
            }
            std::ranges::sort(before);
            std::ranges::sort(now);

            // In as many messages as it takes: what a message cannot hold would be lost for good.
            constexpr size_t kMost = Changes::kMaxListed;
            Changes changes;
            const auto flush = [&] {
                send(listener.guid, changes);
                changes = {};
            };
            for (const Known &known : before) {
                const auto still = std::ranges::lower_bound(now, known.player, {}, &Known::player);
                if (still == now.end() || still->player != known.player) {
                    if (changes.gone.size() == kMost) {
                        flush();
                    }
                    changes.gone.push_back(known.player);
                }
            }
            news.clear();
            std::ranges::set_difference(now, before, std::back_inserter(news));
            std::ranges::sort(news, {}, [](const Known &known) {
                return std::pair(known.voice, known.player);
            });
            for (const Known &known : news) {
                if (changes.mixes.empty() || changes.mixes.back().voice != known.voice || changes.mixes.back().talkers.size() == kMost) {
                    if (changes.mixes.size() == kMost) {
                        flush();
                    }
                    const auto voice = std::ranges::lower_bound(now, known.voice, {}, &Known::player);
                    changes.mixes.push_back({known.voice, voice->talks, {}});
                }
                if (known.player != known.voice) {
                    changes.mixes.back().talkers.push_back(known.player);
                }
            }
            if (!changes.gone.empty() || !changes.mixes.empty()) {
                flush();
            }
        }
        _mixes = std::move(mixes);
    }

    void CrowdTalkers::Forget(uint64_t listener) {
        for (Mix &mix : _mixes) {
            const auto at = std::ranges::lower_bound(mix.listeners, listener);
            if (at != mix.listeners.end() && *at == listener) {
                mix.listeners.erase(at);
            }
        }
    }
} // namespace Framework::Voice
