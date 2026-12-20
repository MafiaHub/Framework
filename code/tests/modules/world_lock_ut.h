/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/world_lock.h"

#include <atomic>
#include <chrono>
#include <thread>

MODULE(world_lock, {
    // Spins until `flag`, for at most a few seconds.
    const auto waitFor = [](const std::atomic<bool> &flag) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!flag && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        return flag.load();
    };

    IT("gives the tick the world at once while scripts are idle, without asking them to yield", {
        Framework::Utils::WorldLock lock;
        int asked = 0;
        lock.SetContendedHook([&] {
            ++asked;
        });
        lock.LockForTick();
        lock.UnlockFromTick();
        EQUALS(asked, 0);
        EQUALS(lock.TickWaiting(), false);
    });

    IT("does not make a script yield when no tick is waiting", {
        Framework::Utils::WorldLock lock;
        EQUALS(lock.LockForScript(), true);
        EQUALS(lock.YieldToTick(), false);
        EQUALS(lock.Checkpoint() == Framework::Utils::WorldLock::Handoff::None, true);
        lock.UnlockFromScript();
    });

    IT("hands the world to a waiting tick at the script's next yield, and back when the tick is done", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> asked {false}, scriptInTask {false}, tickDone {false}, stop {false};
        std::atomic<int> yields {0};
        // What the two sides share: only ever touched by the side that holds the world.
        int world              = 0;
        bool scriptSawTickWork = false;
        lock.SetContendedHook([&] {
            asked = true;
        });

        std::thread script([&] {
            lock.LockForScript();
            scriptInTask = true;
            // One long task, as a script that never returns to its loop: it only reaches safe points.
            while (!stop) {
                const int before = world;
                if (lock.YieldToTick()) {
                    ++yields;
                    scriptSawTickWork = scriptSawTickWork || world == before + 1000;
                }
            }
            lock.UnlockFromScript();
        });
        EQUALS(waitFor(scriptInTask), true);

        lock.LockForTick();
        // The script is still inside its task, stopped at a safe point: the world is the tick's.
        world += 1000;
        tickDone = true;
        lock.UnlockFromTick();

        while (yields.load() == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        stop = true;
        script.join();
        EQUALS(asked.load(), true);
        EQUALS(yields.load(), 1);
        EQUALS(scriptSawTickWork, true);
    });

    IT("never lets both sides into the world at once", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> stop {false};
        std::atomic<int> inside {0};
        std::atomic<bool> overlapped {false};
        long scriptWork = 0, tickWork = 0;
        const auto touch = [&](long &mine) {
            if (inside.fetch_add(1) != 0) {
                overlapped = true;
            }
            ++mine;
            inside.fetch_sub(1);
        };

        std::thread script([&] {
            while (!stop) {
                if (!lock.LockForScript()) {
                    return;
                }
                for (int i = 0; i < 200 && !stop; ++i) {
                    touch(scriptWork);
                    // Leaves the world for the length of a tick, then is back inside it.
                    lock.YieldToTick();
                    lock.Checkpoint();
                }
                lock.UnlockFromScript();
            }
        });
        for (int tick = 0; tick < 2000; ++tick) {
            lock.LockForTick();
            touch(tickWork);
            lock.UnlockFromTick();
            // A tick is followed by a wait for the next one; ticks back to back would keep scripts out, by design.
            std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
        stop = true;
        script.join();
        EQUALS(overlapped.load(), false);
        EQUALS(tickWork, 2000L);
        GREATER(scriptWork, 0L);
    });

    IT("lets a waiting tick go before a script that comes back for the world", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> scriptHolds {false}, release {false}, scriptBack {false};
        std::atomic<bool> tickRan {false};
        bool tickRanBeforeScriptCameBack = false;

        std::thread script([&] {
            lock.LockForScript();
            scriptHolds = true;
            while (!release) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            // Between two tasks: the tick that has been waiting goes first.
            lock.Checkpoint();
            tickRanBeforeScriptCameBack = tickRan.load();
            scriptBack                  = true;
            lock.UnlockFromScript();
        });
        EQUALS(waitFor(scriptHolds), true);
        std::thread tick([&] {
            lock.LockForTick();
            tickRan = true;
            lock.UnlockFromTick();
        });
        while (!lock.TickWaiting()) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        release = true;
        tick.join();
        script.join();
        EQUALS(tickRanBeforeScriptCameBack, true);
    });

    IT("puts a script that is mid-task out of the world before the tick enters scripts itself", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> scriptInTask {false}, taskFinished {false}, stop {false};
        std::atomic<bool> scriptReentered {false};

        std::thread script([&] {
            lock.LockForScript();
            scriptInTask = true;
            // Mid-task until told to stop; yields to the tick on the way.
            while (!stop) {
                lock.YieldToTick();
            }
            taskFinished = true;
            lock.UnlockFromScript();
            // The next task has to wait for the tick to be done with scripts and with the world.
            if (lock.LockForScript()) {
                scriptReentered = true;
                lock.UnlockFromScript();
            }
        });
        EQUALS(waitFor(scriptInTask), true);

        lock.LockForTick();
        std::thread finisher([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            stop = true;
        });
        // Returns only once the script has left its task: nothing of it is on a stack mid-call.
        lock.EvictScript();
        EQUALS(taskFinished.load(), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EQUALS(scriptReentered.load(), false);
        lock.ReadmitScript();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        // Readmitted, but the tick still holds the world.
        EQUALS(scriptReentered.load(), false);
        lock.UnlockFromTick();
        finisher.join();
        script.join();
        EQUALS(scriptReentered.load(), true);
    });

    IT("evicts at once a script that is not in a task", {
        Framework::Utils::WorldLock lock;
        lock.LockForTick();
        lock.EvictScript();
        lock.EvictScript();
        lock.ReadmitScript();
        lock.ReadmitScript();
        lock.UnlockFromTick();
        EQUALS(lock.LockForScript(), true);
        lock.UnlockFromScript();
    });

    IT("turns a script away once closed, also one already waiting", {
        Framework::Utils::WorldLock lock;
        lock.LockForTick();
        std::atomic<bool> returned {false};
        bool got = true;
        std::thread script([&] {
            got      = lock.LockForScript();
            returned = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EQUALS(returned.load(), false);
        lock.Close();
        EQUALS(waitFor(returned), true);
        script.join();
        EQUALS(got, false);
        EQUALS(lock.LockForScript(), false);
        lock.UnlockFromTick();
    });

    IT("keeps asking a script for a safe point for as long as the tick waits", {
        Framework::Utils::WorldLock lock;
        std::atomic<int> asked {0};
        std::atomic<bool> scriptInTask {false};
        lock.SetContendedHook([&] {
            ++asked;
        });
        std::thread script([&] {
            lock.LockForScript();
            scriptInTask = true;
            // Cannot stop when first asked: something of its own is in the way for a while.
            while (asked.load() < 5) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            lock.YieldToTick();
            lock.UnlockFromScript();
        });
        EQUALS(waitFor(scriptInTask), true);
        lock.LockForTick();
        lock.UnlockFromTick();
        script.join();
        GREATEREQ(asked.load(), 5);
    });

    IT("lends the world to the script for an eviction, and to nobody else", {
        // Who gets the world when it is lent is a race, so the race is run many times: one win by the wrong
        // thread is a failure.
        int intrusions = 0;
        int rounds     = 0;
        for (int round = 0; round < 300; ++round) {
            Framework::Utils::WorldLock lock;
            std::atomic<bool> scriptInTask {false}, stop {false};
            // Raised by the tick for as long as it is in the middle of its work, the eviction included.
            std::atomic<bool> tickBusy {false};
            std::atomic<bool> intruded {false};

            std::thread script([&] {
                lock.LockForScript();
                scriptInTask = true;
                while (!stop) {
                    lock.YieldToTick();
                }
                lock.UnlockFromScript();
            });
            if (!waitFor(scriptInTask)) {
                stop = true;
                script.join();
                continue;
            }

            lock.LockForTick();
            tickBusy = true;
            // A second thread on the tick side, such as a web worker entering scripts, wants the world too.
            std::thread other([&] {
                lock.LockForTick();
                if (tickBusy) {
                    intruded = true;
                }
                lock.UnlockFromTick();
            });
            while (!lock.TickWaiting()) {
                std::this_thread::yield();
            }
            std::thread finisher([&] {
                std::this_thread::sleep_for(std::chrono::microseconds(200));
                stop = true;
            });
            lock.EvictScript();
            lock.ReadmitScript();
            tickBusy = false;
            lock.UnlockFromTick();
            finisher.join();
            other.join();
            script.join();
            intrusions += intruded ? 1 : 0;
            ++rounds;
        }
        EQUALS(intrusions, 0);
        GREATER(rounds, 250);
    });

    IT("lets a script in between back-to-back overrun ticks within a few ticks, not after the whole overload", {
        // Instance::Update() after a tick over its budget: _nextTick is already due, so the tick thread takes the
        // world again right after letting go of it (a yield, no sleep). Each tick here computes for 18 ms, over the
        // 16.67 ms budget of a 60 Hz server, for about a second. The script side behaves as ScriptThread::Loop()
        // with nothing to run: it gives the world up and comes back for it within a couple of milliseconds.
        Framework::Utils::WorldLock lock;
        constexpr int kTicks     = 60;
        constexpr auto kTickWork = std::chrono::milliseconds(18);
        std::atomic<bool> ticking {true}, scriptStarted {false};
        std::atomic<long long> maxWaitUs {0};
        std::atomic<int> turns {0};

        std::thread script([&] {
            scriptStarted = true;
            while (true) {
                const bool duringTicks = ticking.load();
                const auto asked       = std::chrono::steady_clock::now();
                const bool got         = lock.LockForScript();
                const long long waited = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - asked).count();
                if (duringTicks) {
                    if (waited > maxWaitUs.load()) {
                        maxWaitUs = waited;
                    }
                    if (got && ticking.load()) {
                        ++turns;
                    }
                }
                if (!got) {
                    return;
                }
                lock.UnlockFromScript();
                if (!duringTicks) {
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        EQUALS(waitFor(scriptStarted), true);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

        for (int tick = 0; tick < kTicks; ++tick) {
            lock.LockForTick();
            const auto until = std::chrono::steady_clock::now() + kTickWork;
            while (std::chrono::steady_clock::now() < until) {
                // The tick computes: it keeps its core.
            }
            lock.UnlockFromTick();
            std::this_thread::yield();
        }
        ticking = false;
        lock.Close();
        script.join();

        // Without a hand-off the script can wait out the whole overload (about a second here).
        LESSER(maxWaitUs.load(), 4LL * 18 * 1000);
        GREATER(turns.load(), kTicks / 2);
    });
});
