/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Framework::Devtools {
    // One thing that happened. Whoever records it fills the first part; the log stamps the rest.
    struct Event {
        std::string kind;        // "group.what"
        uint64_t entity     = 0; // the replicated entity it is about (Replication::EntityId), 0: none
        uint64_t player     = 0; // the connection it is about (its guid), 0: none
        nlohmann::json data = nlohmann::json::object();

        uint64_t sequence = 0; // 1, 2, 3...: never twice in a process
        uint64_t tick     = 0;
        std::chrono::system_clock::time_point time {};
    };

    // What happened in this process, in order: the last kCapacity events. The tick, script and packet threads
    // all record, so it is a log of its own and not state of the flecs world.
    class EventLog final {
      public:
        static constexpr size_t kCapacity = 10'000;
        // What an event keeps of a text a player wrote.
        static constexpr size_t kMaxPlayerText = 256;

        struct Filter {
            std::vector<std::string> kinds; // a whole kind, or a prefix ending in '.'; empty: all
            uint64_t entity         = 0;
            uint64_t player         = 0;
            uint64_t sinceTick      = 0; // inclusive, as untilTick
            uint64_t untilTick      = std::numeric_limits<uint64_t>::max();
            uint64_t afterSequence  = 0; // exclusive, as beforeSequence
            uint64_t beforeSequence = std::numeric_limits<uint64_t>::max();
            size_t limit            = 50;
        };
        struct Page {
            std::vector<Event> events; // the newest matches, oldest first
            bool truncated          = false;
            uint64_t tick           = 0;
            uint64_t lastSequence   = 0;
            uint64_t oldestSequence = 0; // 0: the log is empty
        };

        // The tick what is recorded from now on is stamped with.
        void SetTick(uint64_t tick) {
            _tick.store(tick, std::memory_order_relaxed);
        }
        uint64_t Tick() const {
            return _tick.load(std::memory_order_relaxed);
        }
        void Record(Event event);
        Page Query(const Filter &filter) const;

      private:
        std::atomic<uint64_t> _tick {0};
        mutable std::mutex _mutex;
        std::deque<Event> _events;
        uint64_t _lastSequence = 0;
    };
} // namespace Framework::Devtools
