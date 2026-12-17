/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "fork_join_pool.h"

#include <atomic>
#include <utility>

namespace Framework::Utils {
    namespace {
        // The pool and loop this thread is inside, and the lane it runs there.
        thread_local const ForkJoinPool *tRunning = nullptr;
        thread_local uint64_t tRun                = 0;
        thread_local uint32_t tLane               = 0;
        // The lane this thread was numbered in the last loop it took part in; it keeps it for the
        // rest of that loop.
        thread_local const ForkJoinPool *tNumberedPool = nullptr;
        thread_local uint64_t tNumberedRun             = 0;
        thread_local uint32_t tNumberedLane            = 0;

        // Loops of every pool, numbered across pools: a pool made where a destroyed one was must not
        // look like it.
        std::atomic<uint64_t> gRuns {0};

        struct Loop {
            const ForkJoinPool *pool;
            uint64_t run;
            fu2::function_view<void(uint32_t, uint32_t)> *fn;
            std::atomic<uint32_t> nextLane {0};
        };

        // Marks this thread as inside a pool's loop, and puts back what it was, however the iteration
        // ends: one that throws must not leave the thread looking as if it were still in there.
        class InLoop final {
          public:
            InLoop(const ForkJoinPool *pool, uint64_t run, uint32_t lane): _pool(std::exchange(tRunning, pool)), _run(std::exchange(tRun, run)), _lane(std::exchange(tLane, lane)) {}
            ~InLoop() {
                tRunning = _pool;
                tRun     = _run;
                tLane    = _lane;
            }
            InLoop(const InLoop &)            = delete;
            InLoop &operator=(const InLoop &) = delete;

          private:
            const ForkJoinPool *_pool;
            uint64_t _run;
            uint32_t _lane;
        };

        void RunIteration(void *context, unsigned int index) {
            Loop &loop = *static_cast<Loop *>(context);
            // The first iteration a thread takes in this loop numbers it: the caller and the workers,
            // so never more lanes than Lanes().
            if (tNumberedPool != loop.pool || tNumberedRun != loop.run) {
                tNumberedPool = loop.pool;
                tNumberedRun  = loop.run;
                tNumberedLane = loop.nextLane.fetch_add(1, std::memory_order_relaxed);
            }
            const uint32_t lane = tNumberedLane;
            const InLoop inLoop(loop.pool, loop.run, lane);
            (*loop.fn)(index, lane);
        }
    } // namespace

    ForkJoinPool::ForkJoinPool(uint32_t workers): _executor(workers) {}

    ForkJoinPool::~ForkJoinPool() = default;

    void ForkJoinPool::Run(uint32_t count, fu2::function_view<void(uint32_t, uint32_t)> fn) {
        if (count == 0) {
            return;
        }
        // Started from inside one of this pool's own iterations: the workers are busy with the outer loop, so the
        // inner one stays on this thread, under the lane it already has.
        if (tRunning == this) {
            for (uint32_t i = 0; i < count; ++i) {
                fn(i, tLane);
            }
            return;
        }
        const std::lock_guard run(_runMutex);
        Loop loop {this, gRuns.fetch_add(1, std::memory_order_relaxed) + 1, &fn};
        _executor.ParallelFor(count, &RunIteration, &loop);
    }

    void ForkJoinPool::ParallelFor(unsigned int count, void (*fn)(void *context, unsigned int index), void *context) {
        _executor.ParallelFor(count, fn, context);
    }
} // namespace Framework::Utils
