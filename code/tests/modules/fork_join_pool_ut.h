/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/fork_join_pool.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

MODULE(fork_join_pool, {
    IT("runs every iteration exactly once and returns only when all have run", {
        Framework::Utils::ForkJoinPool pool(3);
        EQUALS(pool.Lanes(), static_cast<uint32_t>(4));
        for (int run = 0; run < 50; ++run) {
            std::vector<std::atomic<int>> hits(257);
            std::atomic<bool> laneOutOfRange {false};
            pool.Run(static_cast<uint32_t>(hits.size()), [&](uint32_t i, uint32_t lane) {
                hits[i].fetch_add(1);
                if (lane >= pool.Lanes()) {
                    laneOutOfRange = true;
                }
            });
            for (const auto &hit : hits) {
                EQUALS(hit.load(), 1);
            }
            EQUALS(laneOutOfRange.load(), false);
        }
    });

    IT("shares the work out to the worker threads", {
        Framework::Utils::ForkJoinPool pool(3);
        std::atomic<uint32_t> lanesSeen {0};
        pool.Run(64, [&](uint32_t, uint32_t lane) {
            lanesSeen.fetch_or(1u << lane);
            // Long enough that one lane cannot take every iteration before the others wake.
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        GREATER(std::popcount(lanesSeen.load()), 1);
    });

    IT("runs on the caller alone without workers", {
        Framework::Utils::ForkJoinPool pool(0);
        EQUALS(pool.Lanes(), static_cast<uint32_t>(1));
        const auto caller = std::this_thread::get_id();
        bool elsewhere    = false;
        int count         = 0;
        pool.Run(10, [&](uint32_t, uint32_t lane) {
            elsewhere = elsewhere || lane != 0 || std::this_thread::get_id() != caller;
            ++count;
        });
        EQUALS(count, 10);
        EQUALS(elsewhere, false);
    });

    IT("runs a loop started from inside another on the thread that started it", {
        Framework::Utils::ForkJoinPool pool(3);
        std::vector<std::atomic<int>> hits(8 * 8);
        std::atomic<bool> innerLeftItsThread {false};
        pool.Run(8, [&](uint32_t outer, uint32_t outerLane) {
            const auto self = std::this_thread::get_id();
            // The inner loop keeps the lane too, so scratch indexed by lane stays one thread's.
            pool.Run(8, [&, outer, outerLane](uint32_t inner, uint32_t lane) {
                hits[outer * 8 + inner].fetch_add(1);
                if (std::this_thread::get_id() != self || lane != outerLane) {
                    innerLeftItsThread = true;
                }
            });
        });
        int wrong = 0;
        for (const auto &hit : hits) {
            wrong += hit.load() != 1;
        }
        EQUALS(wrong, 0);
        EQUALS(innerLeftItsThread.load(), false);
    });

    IT("still shares work out after an iteration threw on the caller", {
        Framework::Utils::ForkJoinPool pool(3);
        bool threw = false;
        try {
            // One iteration runs on the caller alone.
            pool.Run(1, [](uint32_t, uint32_t) {
                throw std::runtime_error("iteration failed");
            });
        }
        catch (const std::runtime_error &) {
            threw = true;
        }
        EQUALS(threw, true);
        std::atomic<uint32_t> lanesSeen {0};
        pool.Run(64, [&](uint32_t, uint32_t lane) {
            lanesSeen.fetch_or(1u << lane);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        GREATER(std::popcount(lanesSeen.load()), 1);
    });

    // MafiaNet's interest rebuild runs on the pool through this.
    IT("runs MafiaNet's parallel loops, every index once", {
        Framework::Utils::ForkJoinPool pool(3);
        MafiaNet::ParallelExecutor &executor = pool;
        std::vector<std::atomic<int>> hits(300);
        executor.ParallelFor(static_cast<unsigned int>(hits.size()), [](void *context, unsigned int index) {
            (*static_cast<std::vector<std::atomic<int>> *>(context))[index].fetch_add(1);
        }, &hits);
        int wrong = 0;
        for (const auto &hit : hits) {
            wrong += hit.load() != 1;
        }
        EQUALS(wrong, 0);
    });

    IT("finishes every parallel index before it rethrows the first failure", {
        Framework::Utils::ForkJoinPool pool(3);
        std::atomic<int> ran {0};
        bool threw = false;
        try {
            pool.ParallelFor(64, [](void *context, unsigned int index) {
                static_cast<std::atomic<int> *>(context)->fetch_add(1);
                if (index % 8 == 0) {
                    throw std::runtime_error("index failed");
                }
            }, &ran);
        }
        catch (const std::runtime_error &) {
            threw = true;
        }
        EQUALS(threw, true);
        EQUALS(ran.load(), 64);
    });

    IT("runs a parallel loop on the caller while another thread has the workers", {
        Framework::Utils::ForkJoinPool pool(2);
        std::atomic<bool> started {false};
        std::atomic<bool> release {false};
        std::thread owner([&] {
            pool.Run(3, [&](uint32_t, uint32_t) {
                started = true;
                while (!release) {
                    std::this_thread::yield();
                }
            });
        });
        while (!started) {
            std::this_thread::yield();
        }
        std::atomic<int> ran {0};
        pool.ParallelFor(16, [](void *context, unsigned int) {
            static_cast<std::atomic<int> *>(context)->fetch_add(1);
        }, &ran);
        EQUALS(ran.load(), 16);
        release = true;
        owner.join();
    });
});
