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

    // The same for anything else that has to become true.
    const auto until = [](const auto &reached) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!reached() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return reached();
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
            // A tick is followed by a wait for the next one, as a tick that keeps its interval.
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

    // What follows is about ticks that come back for the world at once, as one that overran its interval does.
    // But for the sleeps marked as such, none depends on how long anything takes: each waits for a state of the
    // lock and then checks an order the lock has to keep.
    IT("gives a script that waited through a tick the world before the next tick, however soon that one asks", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> scriptHadTurn {false};
        lock.LockForTick();
        std::thread script([&] {
            if (lock.LockForScript()) {
                scriptHadTurn = true;
                lock.UnlockFromScript();
            }
        });
        const bool waiting = until([&] {
            return lock.ScriptWaiting();
        });
        // Back to back: no sleep in between.
        lock.UnlockFromTick();
        lock.LockForTick();
        const bool before = scriptHadTurn.load();
        lock.UnlockFromTick();
        script.join();
        EQUALS(waiting, true);
        EQUALS(before, true);
    });

    IT("gives a script stopped at a safe point its turn between two ticks back to back", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> inTask {false}, stop {false};
        std::atomic<int> turns {0};
        std::thread script([&] {
            lock.LockForScript();
            inTask = true;
            // One task that never ends: it only ever reaches safe points.
            while (!stop) {
                if (lock.YieldToTick()) {
                    ++turns;
                }
            }
            lock.UnlockFromScript();
        });
        EQUALS(waitFor(inTask), true);
        lock.LockForTick();
        int seen[3] = {};
        for (int &count : seen) {
            until([&] {
                return lock.ScriptWaiting();
            });
            lock.UnlockFromTick();
            lock.LockForTick();
            count = turns.load();
        }
        stop = true;
        lock.UnlockFromTick();
        script.join();
        EQUALS(seen[0], 1);
        EQUALS(seen[1], 2);
        EQUALS(seen[2], 3);
    });

    IT("keeps the world through checkpoints for the length of a turn it was owed, and no longer", {
        for (const bool longTurn : {true, false}) {
            Framework::Utils::WorldLock lock;
            lock.SetOwedTurn(longTurn ? std::chrono::hours(1) : std::chrono::hours(0));
            std::atomic<int> asked {0};
            lock.SetContendedHook([&] {
                ++asked;
            });
            std::atomic<bool> scriptHas {false}, go {false}, tickAsking {false}, tickRan {false};
            bool keptWorld = false, sawTickWaiting = false, yielded = false, tickRanFirst = false;
            int askedInTurn = 0;
            lock.LockForTick();
            std::thread script([&] {
                lock.LockForScript();
                scriptHas = true;
                waitFor(go);
                sawTickWaiting = lock.TickWaiting();
                yielded        = lock.YieldToTick();
                askedInTurn    = asked.load();
                keptWorld      = !yielded && lock.Checkpoint() == Framework::Utils::WorldLock::Handoff::None;
                tickRanFirst   = tickRan.load();
                lock.UnlockFromScript();
            });
            const bool waiting = until([&] {
                return lock.ScriptWaiting();
            });
            lock.UnlockFromTick();
            std::thread tick([&] {
                tickAsking = true;
                lock.LockForTick();
                tickRan = true;
                lock.UnlockFromTick();
            });
            // The tick is refused until the script took its turn; from then on it is a tick waiting on a script.
            waitFor(scriptHas);
            waitFor(tickAsking);
            if (longTurn) {
                // Nothing tells from outside that the tick has reached its wait, a turn hides it: time for it to,
                // and for the safe point requests it must not make. Too short only makes this prove less.
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            else {
                until([&] {
                    return lock.TickWaiting();
                });
            }
            go = true;
            tick.join();
            script.join();
            EQUALS(waiting, true);
            EQUALS(keptWorld, longTurn);
            EQUALS(sawTickWaiting, !longTurn);
            EQUALS(yielded, !longTurn);
            EQUALS(tickRanFirst, !longTurn);
            if (longTurn) {
                EQUALS(askedInTurn, 0);
            }
        }
    });

    IT("owes a script nothing when it was not waiting, or when it took the world freely", {
        Framework::Utils::WorldLock lock;
        lock.SetOwedTurn(std::chrono::hours(1));
        lock.LockForTick();
        lock.UnlockFromTick();
        // Took it with no tick around: a tick that comes now is let in at the first checkpoint.
        EQUALS(lock.LockForScript(), true);
        std::atomic<bool> tickRan {false};
        std::thread tick([&] {
            lock.LockForTick();
            tickRan = true;
            lock.UnlockFromTick();
        });
        EQUALS(until([&] {
            return lock.TickWaiting();
        }),
            true);
        EQUALS(lock.Checkpoint() == Framework::Utils::WorldLock::Handoff::Yielded, true);
        EQUALS(tickRan.load(), true);
        lock.UnlockFromScript();
        tick.join();
    });

    IT("owes nothing to a script that was turned away", {
        Framework::Utils::WorldLock lock;
        lock.LockForTick();
        bool got = true;
        std::thread script([&] {
            got = lock.LockForScript();
        });
        until([&] {
            return lock.ScriptWaiting();
        });
        lock.Close();
        // Whether or not the script has left its wait yet: a tick must not wait for a turn nobody will take.
        lock.UnlockFromTick();
        lock.LockForTick();
        lock.UnlockFromTick();
        script.join();
        EQUALS(got, false);
    });

    IT("owes nothing while scripts are evicted, and lets the evicting thread take the world again", {
        Framework::Utils::WorldLock lock;
        std::atomic<bool> scriptHadTurn {false};
        lock.LockForTick();
        lock.EvictScript();
        std::thread script([&] {
            if (lock.LockForScript()) {
                scriptHadTurn = true;
                lock.UnlockFromScript();
            }
        });
        until([&] {
            return lock.ScriptWaiting();
        });
        // As a thread inside a runtime that lets the world go: the eviction is still on.
        lock.UnlockFromTick();
        lock.LockForTick();
        EQUALS(scriptHadTurn.load(), false);
        lock.ReadmitScript();
        lock.UnlockFromTick();
        script.join();
        EQUALS(scriptHadTurn.load(), true);
    });

    IT("owes nothing for a world let go in the middle of a tick to wait for a task", {
        Framework::Utils::WorldLock lock;
        lock.SetOwedTurn(std::chrono::hours(1));
        std::atomic<bool> taskDone {false}, tickBack {false};
        bool leftAtCheckpoint = false;
        lock.LockForTick();
        std::thread script([&] {
            lock.LockForScript();
            // The task the tick waits for.
            taskDone = true;
            // The tick is back for the world: nothing was owed, so the checkpoint after the task lets it in.
            until([&] {
                return lock.TickWaiting();
            });
            leftAtCheckpoint = lock.Checkpoint() == Framework::Utils::WorldLock::Handoff::Yielded && tickBack.load();
            lock.UnlockFromScript();
        });
        until([&] {
            return lock.ScriptWaiting();
        });
        lock.UnlockFromTickForTask();
        EQUALS(waitFor(taskDone), true);
        lock.LockForTick();
        tickBack = true;
        lock.UnlockFromTick();
        script.join();
        EQUALS(leftAtCheckpoint, true);
    });

    IT("ends a turn the script was owed when it is closed", {
        Framework::Utils::WorldLock lock;
        lock.SetOwedTurn(std::chrono::hours(1));
        std::atomic<bool> scriptHas {false}, closed {false}, tickRan {false};
        bool turnedAway = false;
        lock.LockForTick();
        std::thread script([&] {
            lock.LockForScript();
            scriptHas = true;
            waitFor(closed);
            // Whoever shuts the script side down is not made to wait the turn out.
            turnedAway = lock.Checkpoint() == Framework::Utils::WorldLock::Handoff::Closed;
        });
        until([&] {
            return lock.ScriptWaiting();
        });
        lock.UnlockFromTick();
        std::thread tick([&] {
            lock.LockForTick();
            tickRan = true;
            lock.UnlockFromTick();
        });
        waitFor(scriptHas);
        lock.Close();
        // Closed, the turn is over: the tick that is waiting shows again.
        const bool tickShows = until([&] {
            return lock.TickWaiting();
        });
        closed               = true;
        tick.join();
        script.join();
        EQUALS(tickShows, true);
        EQUALS(turnedAway, true);
        EQUALS(tickRan.load(), true);
    });

    IT("gives scripts their turns between two tick-side threads that each come back at once, and holds up neither", {
        Framework::Utils::WorldLock lock;
        lock.SetOwedTurn(std::chrono::microseconds(200));
        constexpr int kRounds = 300;
        std::atomic<bool> stop {false}, overlapped {false};
        std::atomic<int> inside {0}, scriptTurns {0};
        const auto touch = [&] {
            if (inside.fetch_add(1) != 0) {
                overlapped = true;
            }
            inside.fetch_sub(1);
        };
        std::thread script([&] {
            // Scripts that always have something to run: they only leave the world at a checkpoint, for a tick.
            if (!lock.LockForScript()) {
                return;
            }
            ++scriptTurns;
            while (!stop) {
                touch();
                const auto handoff = lock.Checkpoint();
                if (handoff == Framework::Utils::WorldLock::Handoff::Closed) {
                    return;
                }
                if (handoff == Framework::Utils::WorldLock::Handoff::Yielded) {
                    ++scriptTurns;
                }
            }
            lock.UnlockFromScript();
        });
        // The tick, overrunning, and a packet handler entering runtimes one call after the other: neither sleeps
        // between letting the world go and coming back for it.
        std::atomic<int> done[2] = {};
        const auto side          = [&](int index) {
            for (int i = 0; i < kRounds; ++i) {
                lock.LockForTick();
                touch();
                lock.UnlockFromTick();
                ++done[index];
            }
        };
        // With the scripts in the world: until their thread has asked for it they want nothing, and the six
        // hundred rounds, a millisecond of them, can be over before a thread that was just started has run.
        const bool scriptsIn = until([&] {
            return scriptTurns.load() == 1;
        });
        const auto started   = std::chrono::steady_clock::now();
        std::thread tick(side, 0);
        std::thread packets(side, 1);
        const bool finished = until([&] {
            return done[0].load() == kRounds && done[1].load() == kRounds;
        });
        const double tookMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        const int turns     = scriptTurns.load();
        stop                = true;
        lock.Close();
        tick.join();
        packets.join();
        script.join();
        fprintf(stderr, "world_lock: two tick sides, %d rounds each, in %.0f ms with %d script turns\n", kRounds, tookMs, turns);
        EQUALS(scriptsIn, true);
        EQUALS(finished, true);
        EQUALS(overlapped.load(), false);
        // The scripts had the world when the sides started, and leave it only by waiting for it again in the same
        // step: they were waiting at every release, so each was followed by a turn of their own, and the two
        // sides never passed the world between themselves over their head. The turn after the last release may
        // not be counted yet; the one they started in makes up for it.
        GREATEREQ(turns, 2 * kRounds);
    });

    IT("tells how long the script side waited for the world, a wait still going on included", {
        Framework::Utils::WorldLock lock;
        EQUALS(lock.TakeLongestScriptWait().count() == 0, true);
        lock.LockForTick();
        std::thread script([&] {
            if (lock.LockForScript()) {
                lock.UnlockFromScript();
            }
        });
        until([&] {
            return lock.ScriptWaiting();
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        // Still waiting: a script that never gets the world is the one that has to show.
        const auto ongoing = lock.TakeLongestScriptWait();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        lock.UnlockFromTick();
        script.join();
        const auto whole = lock.TakeLongestScriptWait();
        GREATEREQ(std::chrono::duration_cast<std::chrono::milliseconds>(ongoing).count(), 20);
        GREATEREQ(std::chrono::duration_cast<std::chrono::milliseconds>(whole).count(), 40);
        // Asked, it starts over.
        EQUALS(lock.TakeLongestScriptWait().count() == 0, true);
    });
});
