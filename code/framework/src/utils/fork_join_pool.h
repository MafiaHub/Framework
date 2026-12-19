/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <function2/function2.hpp>
#include <mafianet/parallel_executor.h>
#include <mafianet/thread_pool_executor.h>

#include <cstdint>
#include <mutex>

namespace Framework::Utils {
    // Splits one loop of independent iterations across persistent worker threads and returns when
    // every iteration has run: the calling thread works too, and nothing else runs meanwhile, so the
    // iterations may read whatever the caller owns as long as they write only their own results.
    //
    // For a hot path that runs every tick, not general task scheduling (see Jobs::JobSystem). The
    // threads are MafiaNet's ThreadPoolExecutor's; what this adds is Run, which hands each iteration
    // the lane of the thread running it (for per-thread scratch) and makes a second caller wait.
    //
    // It is also MafiaNet's ParallelExecutor: the replication server rebuilds its observers' interest
    // on these threads (ecs::ServerConfig::executor, set by the server Instance).
    class ForkJoinPool final: public MafiaNet::ParallelExecutor {
      public:
        // `workers` extra threads; 0 runs everything on the caller.
        explicit ForkJoinPool(uint32_t workers = 0);
        ~ForkJoinPool() override;

        ForkJoinPool(const ForkJoinPool &)            = delete;
        ForkJoinPool &operator=(const ForkJoinPool &) = delete;

        // Threads that run iterations, the caller included. Lane indices are below this.
        uint32_t Lanes() const {
            return _executor.GetWorkerCount() + 1;
        }

        // Calls fn(iteration, lane) for every iteration in [0, count). `lane` is the running thread's
        // index, so per-thread scratch can be indexed by it without locking. A second caller waits for
        // the first to finish; a loop started from inside an iteration runs on the thread that started
        // it, under that thread's lane. An iteration that throws does not stop the others; the first
        // exception is rethrown once every iteration has returned.
        void Run(uint32_t count, fu2::function_view<void(uint32_t, uint32_t)> fn);

        // MafiaNet::ParallelExecutor: the executor's own (never waits for another caller: while the
        // pool runs someone else's loop, the iterations run on the calling thread).
        void ParallelFor(unsigned int count, void (*fn)(void *context, unsigned int index), void *context) override;

      private:
        MafiaNet::ThreadPoolExecutor _executor;
        // Held for the length of a Run: lanes are numbered per loop.
        std::mutex _runMutex;
    };
} // namespace Framework::Utils
