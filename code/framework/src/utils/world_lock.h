/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <function2/function2.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace Framework::Utils {
    // Who may touch the world, between a tick thread and a script thread.
    //
    // A server that runs its scripts on a thread of their own still has one world, so one side has it at a time.
    // What makes that worth doing is how it changes hands: the tick never waits for a script to finish. It asks,
    // and takes the world at the script's next safe point, which is between two tasks or in the middle of one (a
    // script stopped between two of its own instructions keeps its place and carries on when the tick is done). A
    // script that computes for a second costs the tick the distance to its next safe point, not the second.
    //
    // The script side is one thread. The tick side is whichever other thread calls it, one at a time.
    //
    // The tick goes first, but not twice in a row past a script that waited. A tick side that lets the world go
    // while the script side is blocked waiting for it owes the script side a turn: no tick takes the world again
    // before the script side has had it, however soon that tick asks (one that overran its interval asks at once,
    // and would otherwise win every time). The turn lasts up to SetOwedTurn(): until then a tick that comes for
    // the world is not reported as waiting, so the script side goes through its checkpoints and safe points and is
    // not asked to stop. It ends sooner when the script side lets the world go, as it does when it has nothing to
    // run. A turn the script side was not owed (it took the world with no tick around) ends at its first safe
    // point, as before.
    //
    // What that costs: nothing to a tick side that comes for the world later than a turn after it was last let go
    // (a tick that keeps its interval), or while the script side is not waiting. Otherwise LockForTick waits, on
    // top of the distance to the script's next safe point that it always waited, for the script thread to wake up
    // and for what it uses of one turn. One turn at most: only letting the world go creates a debt, and the turn
    // pays it. A script inside native code that cannot stop holds a tick up for as long as it did before.
    class WorldLock final {
      public:
        // Called on the tick side, with nothing held, when a tick has to wait for the script side, and again every
        // millisecond or so for as long as it waits: the hook is how a script that is mid-task gets told to reach
        // a safe point, and a script that could not take one when first asked may be able to by the next time.
        void SetContendedHook(fu2::function<void()> hook);

        // --- Tick side ---
        void LockForTick();
        void UnlockFromTick();
        // In the middle of a tick, to wait for a task of the script side and take the world back after it: owes
        // the script side nothing, so it leaves again at its first checkpoint once the tick asks.
        void UnlockFromTickForTask();

        // While holding the world: make sure the script side is in no task at all, so nothing of a script is on its
        // stack, and keep it out until ReadmitScript(). For a tick that is about to run script itself. A script that
        // had stopped mid-task for this tick is lent the world to finish that task first, so this can take as long
        // as the task does. Lent to the script only: no other thread on the tick side gets the world meanwhile.
        // Calls nest.
        void EvictScript();
        void ReadmitScript();

        // --- Script side ---
        // False once Close() was called: the script side is being shut down.
        bool LockForScript();
        void UnlockFromScript();

        // Mid-task, at a point where the world may change under the script: if a tick is waiting, and this is not a
        // turn the script side was owed that still lasts, lets it run and takes the world back. True if it did.
        bool YieldToTick();
        enum class Handoff : uint8_t {
            None,    // nobody was waiting: the script side kept the world
            Yielded, // it left the world and has it again
            Closed,  // it left the world and was turned away: it no longer has it
        };
        // Between two tasks: if a tick is waiting or scripts are being evicted, leaves the world and comes back for
        // it. Not for a waiting tick during a turn the script side was owed.
        Handoff Checkpoint();

        // --- Either side ---
        // Whether a tick is waiting that the script side has to make way for now: none is reported during a turn
        // the script side was owed.
        bool TickWaiting() const;
        // Whether the script side is blocked waiting for the world.
        bool ScriptWaiting() const;
        // The longest the script side waited for the world since this was last asked, a wait still going on
        // included, and the waits it reported itself (NoteScriptWait).
        std::chrono::steady_clock::duration TakeLongestScriptWait();
        // The script side had this lock and still waited that long for something the tick side kept from it: a
        // wait like the others, which only it can tell of.
        void NoteScriptWait(std::chrono::steady_clock::duration waited);
        // How long a turn the script side was owed lasts at most. None by default: it is then only let in before
        // the next tick, and leaves at its first checkpoint.
        void SetOwedTurn(std::chrono::steady_clock::duration turn);
        // Wakes a script side waiting for the world and turns it away from then on.
        void Close();

      private:
        enum class Owner : uint8_t {
            None,
            Tick,
            Script
        };

        mutable std::mutex _mutex;
        std::condition_variable _changed;
        Owner _owner = Owner::None;
        // Ticks waiting for the world. The script side does not take it while there are any.
        uint32_t _ticksWaiting = 0;
        uint32_t _evictions    = 0;
        // The tick that holds the world has lent it to the script side to finish its task, and takes it back when
        // the task ends. Nobody else may take the world while it is.
        bool _lent = false;
        // Between LockForScript and UnlockFromScript, also while it stopped mid-task for a tick.
        bool _scriptInTask = false;
        bool _closed       = false;
        // The script side is blocked waiting for the world, and since when.
        bool _scriptWaiting = false;
        std::chrono::steady_clock::time_point _scriptWaitingSince {};
        std::chrono::steady_clock::duration _longestScriptWait {};
        // A tick let the world go while the script side was waiting for it: no tick takes it before the script side.
        bool _scriptOwed = false;
        std::chrono::steady_clock::duration _owedTurn {};
        // While the script side has the world in a turn it was owed: when that turn is over.
        std::chrono::steady_clock::time_point _owedTurnEnds {};

        void Unlock(bool owe);
        // Under _mutex.
        bool InOwedTurn(std::chrono::steady_clock::time_point now) const;
        bool MustMakeWay() const;
        bool ScriptWaitsForWorld(std::unique_lock<std::mutex> &lock);
        void ScriptStartsWaiting();
        void ScriptStopsWaiting(std::chrono::steady_clock::time_point now);
        void ScriptTakesWorld();
        fu2::function<void()> _contended;
    };
} // namespace Framework::Utils
