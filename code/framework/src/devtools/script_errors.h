/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "event_log.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Framework::Devtools {
    // The last errors of each resource's scripts, also recorded as script.error events. The event log is
    // everybody's: a script failing in a loop is given kMaxEventsPerSecond of it and no more.
    class ScriptErrors final {
      public:
        static constexpr size_t kKeptPerResource      = 32;
        static constexpr uint32_t kMaxEventsPerSecond = 32;
        static constexpr size_t kMaxMessageBytes      = 8192;
        static constexpr size_t kMaxEventMessageBytes = 1024;

        struct Error {
            uint64_t sequence = 0;
            std::string resource;
            std::string message;
            std::chrono::system_clock::time_point time;
        };
        struct Answer {
            std::vector<Error> errors;  // the newest, oldest first
            uint64_t total         = 0; // since the process started
            uint64_t eventsDropped = 0; // of those, the ones without an event
            bool truncated         = false;
        };

        explicit ScriptErrors(std::shared_ptr<EventLog> events): _events(std::move(events)) {}

        void Add(const std::string &resource, std::string message, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
        // Of one resource, or of all for an empty name.
        Answer Query(const std::string &resource, size_t limit) const;

      private:
        struct History {
            std::deque<Error> last;
            uint64_t total         = 0;
            uint64_t eventsDropped = 0;
            std::chrono::steady_clock::time_point secondStart {};
            uint32_t eventsInSecond = 0;
        };

        std::shared_ptr<EventLog> _events;
        mutable std::mutex _mutex;
        std::map<std::string, History, std::less<>> _byResource;
        uint64_t _sequence = 0;
    };
} // namespace Framework::Devtools
