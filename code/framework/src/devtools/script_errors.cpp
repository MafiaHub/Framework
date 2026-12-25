/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "script_errors.h"

#include <algorithm>

namespace Framework::Devtools {
    void ScriptErrors::Add(const std::string &resource, std::string message) {
        message.resize(std::min(message.size(), kMaxMessageBytes));
        {
            const std::lock_guard lock(_mutex);
            History &history = _byResource[resource];
            ++history.total;
            history.last.push_back({++_sequence, resource, message, std::chrono::system_clock::now()});
            if (history.last.size() > kKeptPerResource) {
                history.last.pop_front();
            }
            if (const uint64_t tick = _events->Tick(); history.tick != tick) {
                history.tick         = tick;
                history.eventsInTick = 0;
            }
            if (history.eventsInTick == kMaxEventsPerTick) {
                ++history.eventsDropped;
                return;
            }
            ++history.eventsInTick;
        }
        _events->Record({.kind = "script.error", .data = {{"resource", resource}, {"message", std::move(message)}}});
    }

    ScriptErrors::Answer ScriptErrors::Query(const std::string &resource, size_t limit) const {
        Answer answer;
        const std::lock_guard lock(_mutex);
        for (const auto &[name, history] : _byResource) {
            if (!resource.empty() && name != resource) {
                continue;
            }
            answer.total += history.total;
            answer.eventsDropped += history.eventsDropped;
            answer.errors.insert(answer.errors.end(), history.last.begin(), history.last.end());
        }
        std::ranges::sort(answer.errors, {}, &Error::sequence);
        if (answer.errors.size() > limit) {
            answer.errors.erase(answer.errors.begin(), answer.errors.end() - static_cast<std::ptrdiff_t>(limit));
        }
        answer.truncated = answer.errors.size() < answer.total;
        return answer;
    }
} // namespace Framework::Devtools
