/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace Framework::Utils {
    // A reader-writer lock that serves in the order it was asked: a thread waits only for those that asked before
    // it. Readers that asked one after the other, with no writer between them, hold it together.
    //
    // std::shared_mutex promises no order, and none of its implementations keeps one: a thread that lets it go and
    // asks again at once takes it past every waiter on libc++, and past waiting writers on glibc. A thread that
    // holds the lock for most of its time, as a server's tick does for its replication pass, then keeps the others
    // out for good. Here it queues behind them like anyone else.
    //
    // Not recursive, like std::shared_mutex. And as with any lock that lets a waiting writer hold new readers back:
    // a thread that holds it must not wait for another thread to take it, shared or not.
    //
    // Meets SharedMutex's lock and unlock requirements (std::unique_lock and std::shared_lock work); no try_lock.
    class FairSharedMutex final {
      public:
        FairSharedMutex()                                   = default;
        FairSharedMutex(const FairSharedMutex &)            = delete;
        FairSharedMutex &operator=(const FairSharedMutex &) = delete;

        void lock();
        void unlock();
        void lock_shared();
        void unlock_shared();

        // Threads that asked and are waiting their turn.
        uint32_t Waiting() const;

      private:
        mutable std::mutex _mutex;
        std::condition_variable _turn;
        // Each thread that asks takes a ticket; the one whose ticket is being served is let in when the lock can be
        // taken the way it asked, and the next ticket is served from then on.
        uint64_t _next    = 0;
        uint64_t _serving = 0;
        uint32_t _readers = 0;
        bool _writer      = false;
        uint32_t _waiting = 0;
    };
} // namespace Framework::Utils
