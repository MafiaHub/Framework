/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "event_log.h"

#include <algorithm>
#include <utility>

namespace Framework::Devtools {
    namespace {
        bool Matches(const Event &event, const EventLog::Filter &filter) {
            if (event.tick < filter.sinceTick || event.tick > filter.untilTick || (filter.entity != 0 && event.entity != filter.entity) || (filter.player != 0 && event.player != filter.player)) {
                return false;
            }
            return filter.kinds.empty() || std::ranges::any_of(filter.kinds, [&event](const std::string &kind) {
                return kind.ends_with('.') ? event.kind.starts_with(kind) : event.kind == kind;
            });
        }
    } // namespace

    void EventLog::Record(Event event) {
        const std::lock_guard lock(_mutex);
        event.sequence = ++_lastSequence;
        event.tick     = _tick.load(std::memory_order_relaxed);
        event.time     = std::chrono::system_clock::now();
        _events.push_back(std::move(event));
        if (_events.size() > kCapacity) {
            _events.pop_front();
        }
    }

    EventLog::Page EventLog::Query(const Filter &filter) const {
        Page page;
        const std::lock_guard lock(_mutex);
        page.tick           = _tick.load(std::memory_order_relaxed);
        page.lastSequence   = _lastSequence;
        page.oldestSequence = _events.empty() ? 0 : _events.front().sequence;
        for (auto event = _events.rbegin(); event != _events.rend() && event->sequence > filter.afterSequence; ++event) {
            if (event->sequence >= filter.beforeSequence || !Matches(*event, filter)) {
                continue;
            }
            if (page.events.size() == filter.limit) {
                page.truncated = true;
                break;
            }
            page.events.push_back(*event);
        }
        std::ranges::reverse(page.events);
        return page;
    }
} // namespace Framework::Devtools
