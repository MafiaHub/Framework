/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/fair_shared_mutex.h"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

// Each test waits for a state of the lock (how many threads wait their turn) and then checks an order it has to
// keep; none depends on how long anything takes.
MODULE(fair_shared_mutex, {
    const auto waiting = [](const Framework::Utils::FairSharedMutex &lock, uint32_t count) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (lock.Waiting() != count && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return lock.Waiting() == count;
    };

    IT("serves a writer that waited before the writer that lets go and asks again at once", {
        Framework::Utils::FairSharedMutex lock;
        std::atomic<int> turns {0};
        int seen[3] = {};
        lock.lock();
        std::thread other([&] {
            for (int i = 0; i < 3; ++i) {
                lock.lock();
                ++turns;
                lock.unlock();
            }
        });
        for (int &count : seen) {
            const bool queued = waiting(lock, 1);
            lock.unlock();
            lock.lock();
            count = queued ? turns.load() : -1;
        }
        lock.unlock();
        other.join();
        EQUALS(seen[0], 1);
        EQUALS(seen[1], 2);
        EQUALS(seen[2], 3);
    });

    IT("serves a reader that waited before the writer that lets go and asks again at once", {
        Framework::Utils::FairSharedMutex lock;
        std::atomic<int> turns {0};
        int seen[3] = {};
        lock.lock();
        std::thread other([&] {
            for (int i = 0; i < 3; ++i) {
                lock.lock_shared();
                ++turns;
                lock.unlock_shared();
            }
        });
        for (int &count : seen) {
            const bool queued = waiting(lock, 1);
            lock.unlock();
            lock.lock();
            count = queued ? turns.load() : -1;
        }
        lock.unlock();
        other.join();
        EQUALS(seen[0], 1);
        EQUALS(seen[1], 2);
        EQUALS(seen[2], 3);
    });

    IT("lets readers in together, and a writer only once they are all out", {
        Framework::Utils::FairSharedMutex lock;
        lock.lock_shared();
        lock.lock_shared();
        std::atomic<bool> wrote {false};
        std::thread writer([&] {
            lock.lock();
            wrote = true;
            lock.unlock();
        });
        EQUALS(waiting(lock, 1), true);
        lock.unlock_shared();
        EQUALS(wrote.load(), false);
        EQUALS(lock.Waiting(), 1u);
        lock.unlock_shared();
        writer.join();
        EQUALS(wrote.load(), true);
    });

    IT("keeps a reader that asks after a waiting writer behind it, and lets the readers behind a writer in together", {
        Framework::Utils::FairSharedMutex lock;
        std::atomic<int> order {0};
        std::atomic<int> readersInside {0};
        std::atomic<bool> release {false};
        int writerAt = 0, readerAt[2] = {};
        bool together = false;
        lock.lock_shared();
        std::thread writer([&] {
            lock.lock();
            writerAt = ++order;
            lock.unlock();
        });
        EQUALS(waiting(lock, 1), true);
        std::vector<std::thread> readers;
        for (int i = 0; i < 2; ++i) {
            readers.emplace_back([&, i] {
                lock.lock_shared();
                readerAt[i] = ++order;
                ++readersInside;
                while (!release) {
                    std::this_thread::yield();
                }
                lock.unlock_shared();
            });
            EQUALS(waiting(lock, static_cast<uint32_t>(2 + i)), true);
        }
        // A reader holds it, and still the two that asked after the writer wait.
        EQUALS(order.load(), 0);
        lock.unlock_shared();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (readersInside.load() != 2 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        together = readersInside.load() == 2;
        release  = true;
        writer.join();
        for (std::thread &reader : readers) {
            reader.join();
        }
        EQUALS(writerAt, 1);
        EQUALS(together, true);
        GREATER(readerAt[0], 1);
        GREATER(readerAt[1], 1);
    });

    IT("never lets a writer in with anyone else", {
        Framework::Utils::FairSharedMutex lock;
        std::atomic<int> writers {0}, readers {0};
        std::atomic<bool> overlapped {false};
        std::vector<std::thread> threads;
        for (int thread = 0; thread < 6; ++thread) {
            threads.emplace_back([&, thread] {
                for (int i = 0; i < 2000; ++i) {
                    if ((i + thread) % 3 == 0) {
                        lock.lock();
                        if (writers.fetch_add(1) != 0 || readers.load() != 0) {
                            overlapped = true;
                        }
                        writers.fetch_sub(1);
                        lock.unlock();
                    }
                    else {
                        lock.lock_shared();
                        readers.fetch_add(1);
                        if (writers.load() != 0) {
                            overlapped = true;
                        }
                        readers.fetch_sub(1);
                        lock.unlock_shared();
                    }
                }
            });
        }
        for (std::thread &thread : threads) {
            thread.join();
        }
        EQUALS(overlapped.load(), false);
        EQUALS(lock.Waiting(), 0u);
    });
});
