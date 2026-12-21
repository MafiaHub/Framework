/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "fair_shared_mutex.h"

namespace Framework::Utils {
    void FairSharedMutex::lock() {
        std::unique_lock guard(_mutex);
        const uint64_t ticket = _next++;
        const auto mine       = [&] {
            return _serving == ticket && !_writer && _readers == 0;
        };
        if (!mine()) {
            ++_waiting;
            _turn.wait(guard, mine);
            --_waiting;
        }
        _writer = true;
        ++_serving;
    }

    void FairSharedMutex::unlock() {
        bool wake = false;
        {
            std::lock_guard guard(_mutex);
            _writer = false;
            wake    = _waiting != 0;
        }
        if (wake) {
            _turn.notify_all();
        }
    }

    void FairSharedMutex::lock_shared() {
        bool wake = false;
        {
            std::unique_lock guard(_mutex);
            const uint64_t ticket = _next++;
            const auto mine       = [&] {
                return _serving == ticket && !_writer;
            };
            if (!mine()) {
                ++_waiting;
                _turn.wait(guard, mine);
                --_waiting;
            }
            ++_readers;
            ++_serving;
            // The next in line may be a reader too.
            wake = _waiting != 0;
        }
        if (wake) {
            _turn.notify_all();
        }
    }

    void FairSharedMutex::unlock_shared() {
        bool wake = false;
        {
            std::lock_guard guard(_mutex);
            wake = --_readers == 0 && _waiting != 0;
        }
        if (wake) {
            _turn.notify_all();
        }
    }

    uint32_t FairSharedMutex::Waiting() const {
        std::lock_guard guard(_mutex);
        return _waiting;
    }
} // namespace Framework::Utils
