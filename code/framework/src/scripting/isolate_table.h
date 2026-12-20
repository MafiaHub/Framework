/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <v8.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace Framework::Scripting {
    namespace detail {
        // One sequence for every table in the process, so no two states of any two tables share a number: a table
        // built where another was destroyed starts at one no thread remembers.
        inline uint64_t NextIsolateTableGeneration() {
            static std::atomic<uint64_t> next {1};
            return next.fetch_add(1, std::memory_order_relaxed);
        }
    } // namespace detail

    // isolate -> T*, written rarely under a mutex, read without one by a thread that asks for the isolate it asked
    // for last. Each thread remembers its last answer and the table's generation at the time; every Set and Erase
    // gives the table a new generation, so a remembered answer is worthless once any entry changes: an isolate
    // disposed and another allocated at its address is never answered with the old entry, and a miss is forgotten
    // once the isolate is set. The remembered answer is per thread and per T, shared by every table of that T; the
    // generation tells them apart.
    //
    // The table does not own what it points to. Whoever erases an entry frees it only once no thread can still be
    // using a pointer it was given, which holds where the asker is inside the isolate it asks about.
    template <typename T>
    class IsolateTable final {
      public:
        IsolateTable()                                = default;
        IsolateTable(const IsolateTable &)            = delete;
        IsolateTable &operator=(const IsolateTable &) = delete;

        void Set(v8::Isolate *isolate, T *value) {
            const std::lock_guard lock(_mutex);
            _entries[isolate] = value;
            _generation.store(detail::NextIsolateTableGeneration(), std::memory_order_release);
        }

        void Erase(v8::Isolate *isolate) {
            const std::lock_guard lock(_mutex);
            _entries.erase(isolate);
            _generation.store(detail::NextIsolateTableGeneration(), std::memory_order_release);
        }

        T *Find(v8::Isolate *isolate) const {
            thread_local v8::Isolate *lastIsolate = nullptr;
            thread_local T *lastValue             = nullptr;
            thread_local uint64_t lastGeneration  = 0;
            // Read before the table: an entry changed after this is read leaves a generation that no longer
            // matches, so what is remembered below is asked for again.
            const uint64_t generation = _generation.load(std::memory_order_acquire);
            if (lastIsolate == isolate && lastGeneration == generation) {
                return lastValue;
            }
            const std::lock_guard lock(_mutex);
            const auto it  = _entries.find(isolate);
            lastIsolate    = isolate;
            lastValue      = it != _entries.end() ? it->second : nullptr;
            lastGeneration = generation;
            return lastValue;
        }

      private:
        mutable std::mutex _mutex;
        std::unordered_map<v8::Isolate *, T *> _entries;
        std::atomic<uint64_t> _generation {detail::NextIsolateTableGeneration()};
    };
} // namespace Framework::Scripting
