/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "world_lock.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace Framework::Utils {
    void WorldLock::SetContendedHook(fu2::function<void()> hook) {
        std::lock_guard lock(_mutex);
        _contended = std::move(hook);
    }

    void WorldLock::LockForTick() {
        const auto free = [this] {
            return _owner == Owner::None && !_lent && !_scriptOwed;
        };
        std::unique_lock lock(_mutex);
        if (!free()) {
            ++_ticksWaiting;
            while (!free()) {
                // A turn the script side was owed is waited out, or ends when it lets the world go: it is not
                // asked to stop before.
                if (InOwedTurn(std::chrono::steady_clock::now())) {
                    const auto turnEnds = _owedTurnEnds;
                    _changed.wait_until(lock, turnEnds);
                    continue;
                }
                // Asked again for as long as this waits: a script that could not stop where the first request
                // found it (native code of its own was on its stack) can a moment later.
                if (_owner == Owner::Script && _contended) {
                    // Outside the mutex: the hook reaches into the script side, which may be about to take it.
                    auto hook = _contended;
                    lock.unlock();
                    hook();
                    lock.lock();
                }
                _changed.wait_for(lock, std::chrono::milliseconds(1), [&] {
                    return free() || InOwedTurn(std::chrono::steady_clock::now());
                });
            }
            --_ticksWaiting;
        }
        _owner = Owner::Tick;
        // A script side waiting for no tick to be waiting.
        _changed.notify_all();
    }

    void WorldLock::UnlockFromTick() {
        Unlock(true);
    }

    void WorldLock::UnlockFromTickForTask() {
        Unlock(false);
    }

    void WorldLock::Unlock(bool owe) {
        {
            std::lock_guard lock(_mutex);
            _owner = Owner::None;
            // A script side that waited through this tick goes before the next one, however soon that one comes.
            // Not while it is kept out (it could not take the world) or once it was turned away.
            _scriptOwed = owe && _scriptWaiting && _evictions == 0 && !_closed;
        }
        _changed.notify_all();
    }

    void WorldLock::EvictScript() {
        std::unique_lock lock(_mutex);
        ++_evictions;
        if (!_scriptInTask) {
            return;
        }
        // It stopped mid-task for this tick. Lend it the world so it can finish the task; it leaves at its next
        // checkpoint, where it sees the eviction. Lent, not released: another thread waiting for the world must not
        // get it in between, this tick is still in the middle of its work.
        _owner = Owner::None;
        _lent  = true;
        _changed.notify_all();
        _changed.wait(lock, [this] {
            return !_scriptInTask && _owner == Owner::None;
        });
        _lent  = false;
        _owner = Owner::Tick;
    }

    void WorldLock::ReadmitScript() {
        {
            std::lock_guard lock(_mutex);
            --_evictions;
        }
        _changed.notify_all();
    }

    bool WorldLock::LockForScript() {
        std::unique_lock lock(_mutex);
        return ScriptWaitsForWorld(lock);
    }

    bool WorldLock::ScriptWaitsForWorld(std::unique_lock<std::mutex> &lock) {
        const auto mine = [this] {
            return _closed || (_owner == Owner::None && _evictions == 0 && (_ticksWaiting == 0 || _scriptOwed));
        };
        if (!mine()) {
            ScriptStartsWaiting();
            _changed.wait(lock, mine);
        }
        if (_closed) {
            ScriptStopsWaiting(std::chrono::steady_clock::now());
            return false;
        }
        const bool owed = _scriptOwed;
        ScriptTakesWorld();
        _scriptInTask = true;
        if (owed) {
            // A tick that is waiting already waits for the turn's end from here on.
            lock.unlock();
            _changed.notify_all();
        }
        return true;
    }

    void WorldLock::UnlockFromScript() {
        {
            std::lock_guard lock(_mutex);
            _owner        = Owner::None;
            _scriptInTask = false;
            _owedTurnEnds = {};
        }
        _changed.notify_all();
    }

    bool WorldLock::YieldToTick() {
        std::unique_lock lock(_mutex);
        // On loan from a tick that waits for this task to end: the ticks waiting are waiting for that tick.
        if (!MustMakeWay() || _lent) {
            return false;
        }
        // Still in its task: only the world changes hands.
        _owner        = Owner::None;
        _owedTurnEnds = {};
        _changed.notify_all();
        // Back when no tick is waiting, when the tick that took it lends it back to finish this very task, or when
        // that tick is done and another is already waiting: this waited through one.
        ScriptStartsWaiting();
        _changed.wait(lock, [this] {
            return _owner == Owner::None && (_ticksWaiting == 0 || _lent || _scriptOwed);
        });
        const bool owed = _scriptOwed;
        ScriptTakesWorld();
        if (owed) {
            lock.unlock();
            _changed.notify_all();
        }
        return true;
    }

    WorldLock::Handoff WorldLock::Checkpoint() {
        std::unique_lock lock(_mutex);
        if (!MustMakeWay() && _evictions == 0) {
            return Handoff::None;
        }
        // Leaves and waits in one step: a tick that takes the world and lets it go before this thread got as far
        // as waiting for it would owe it nothing.
        _owner        = Owner::None;
        _scriptInTask = false;
        _owedTurnEnds = {};
        _changed.notify_all();
        return ScriptWaitsForWorld(lock) ? Handoff::Yielded : Handoff::Closed;
    }

    bool WorldLock::TickWaiting() const {
        std::lock_guard lock(_mutex);
        return MustMakeWay();
    }

    bool WorldLock::ScriptWaiting() const {
        std::lock_guard lock(_mutex);
        return _scriptWaiting;
    }

    std::chrono::steady_clock::duration WorldLock::TakeLongestScriptWait() {
        std::lock_guard lock(_mutex);
        auto longest = _longestScriptWait;
        if (_scriptWaiting) {
            longest = std::max(longest, std::chrono::steady_clock::now() - _scriptWaitingSince);
        }
        _longestScriptWait = {};
        return longest;
    }

    void WorldLock::NoteScriptWait(std::chrono::steady_clock::duration waited) {
        std::lock_guard lock(_mutex);
        _longestScriptWait = std::max(_longestScriptWait, waited);
    }

    void WorldLock::SetOwedTurn(std::chrono::steady_clock::duration turn) {
        std::lock_guard lock(_mutex);
        _owedTurn = turn;
    }

    bool WorldLock::InOwedTurn(std::chrono::steady_clock::time_point now) const {
        // Closing ends it: whoever shuts the script side down does not wait a turn out.
        return !_closed && now < _owedTurnEnds;
    }

    bool WorldLock::MustMakeWay() const {
        if (_ticksWaiting == 0) {
            return false;
        }
        // In a turn it was owed the script side keeps the world for a bounded while: a turn that ended at the
        // first checkpoint would be one task a tick for as long as ticks come back to back.
        return _owedTurnEnds == std::chrono::steady_clock::time_point {} || !InOwedTurn(std::chrono::steady_clock::now());
    }

    void WorldLock::ScriptStartsWaiting() {
        _scriptWaiting      = true;
        _scriptWaitingSince = std::chrono::steady_clock::now();
    }

    void WorldLock::ScriptStopsWaiting(std::chrono::steady_clock::time_point now) {
        if (_scriptWaiting) {
            _scriptWaiting     = false;
            _longestScriptWait = std::max(_longestScriptWait, now - _scriptWaitingSince);
        }
    }

    void WorldLock::ScriptTakesWorld() {
        // The clock is read only when it waited: owed, it did.
        if (_scriptWaiting) {
            const auto now = std::chrono::steady_clock::now();
            ScriptStopsWaiting(now);
            _owedTurnEnds = _scriptOwed ? now + _owedTurn : std::chrono::steady_clock::time_point {};
        }
        else {
            _owedTurnEnds = {};
        }
        _scriptOwed = false;
        _owner      = Owner::Script;
    }

    void WorldLock::Close() {
        {
            std::lock_guard lock(_mutex);
            _closed     = true;
            _scriptOwed = false;
        }
        _changed.notify_all();
    }
} // namespace Framework::Utils
