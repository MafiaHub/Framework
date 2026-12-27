/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "script_gate.h"

#include "resource_monitor.h"

#include <v8-unwinder.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// An address in the calling function's stack frame.
#ifdef _MSC_VER
#include <intrin.h>
#define FW_STACK_ADDRESS() _AddressOfReturnAddress()
#else
#define FW_STACK_ADDRESS() __builtin_frame_address(0)
#endif

namespace Framework::Scripting {
    namespace {
        std::atomic<ScriptGate *> gGate {nullptr};

        struct IsolateState {
            v8::Isolate *isolate = nullptr;
            // An interrupt was queued in the isolate since the script thread last started running it: one at a time,
            // or an isolate that runs nothing for an hour would collect one per contended tick. Not "is pending":
            // V8 keeps the pending flag with the thread that holds the isolate's lock, and one raised while nobody
            // does is forgotten when the lock is next taken. So the script thread clears this each time it starts
            // running the isolate (OnIsolateRunning), and asks again there if the tick is still waiting.
            std::atomic<bool> requested {false};
            // Calls made back into script by native code that script called, since the outermost call into the
            // isolate began: while one is in progress that native code is on the stack, so this is no safe point.
            // V8 reports when such a call starts and never when it returns, so each is remembered by where it was
            // made from: how deep the script's stack was, and which call in which script was at the top of it. It
            // has returned once the stack is no deeper than that, or that place on the stack holds something else.
            // The script thread's alone.
            struct NestedCall {
                int depth    = 0;
                int scriptId = 0;
                int line     = 0;
                int column   = 0;

                bool operator==(const NestedCall &) const = default;
            };
            static constexpr int kMaxNestedCalls = 32;
            NestedCall nested[kMaxNestedCalls];
            int nestedCount = 0;
            // More of them than are remembered, or made from deeper than is looked at: no safe point until the
            // outermost call returns.
            bool untracked = false;

            // Where a call was made from, by the return addresses on the stack instead of a stack trace. V8 reports
            // every API call that could run script, each Object::Set of a native filling an object among them, and
            // a trace per call was most of what a small native cost.
            //
            // Good only for "this is the stack that was traced before", never for "that call has returned": an
            // address changes under a call in progress when its code moves or is deoptimised. A match is exact
            // all the same: code moves, and its memory is used again, only in a mark-compact, which forgets them
            // all, and a deoptimised frame's address is patched to one of its call site's own.
            struct TracedStack {
                static constexpr int kMaxFrames = 64;
                uint64_t collections            = 0;
                uintptr_t at                    = 0;
                int count                       = 0;
                std::array<void *, kMaxFrames> frames;
                NestedCall call;
            };
            static constexpr size_t kTracedStacks = 32;
            // Made when the first call is traced: most runtimes never need it.
            std::unique_ptr<std::array<TracedStack, kTracedStacks>> traced;
            // Mark-compacts so far. From 1: a TracedStack never filled in matches none.
            uint64_t collections = 1;
        };

        std::mutex gIsolatesMutex;
        std::unordered_map<v8::Isolate *, std::unique_ptr<IsolateState>> gIsolates;
        // States of isolates that left. Kept: an interrupt queued just before can still fire while the isolate runs
        // its last script, and it is handed the state. A few bytes per runtime ever started.
        std::vector<std::unique_ptr<IsolateState>> gRetired;
        // Bumped when an isolate leaves, so a thread's remembered lookup is not trusted past it.
        std::atomic<uint64_t> gIsolatesGeneration {1};

        // NoSafePoint and RuntimeEntry in force on this thread.
        thread_local uint32_t tHeldOff = 0;

        IsolateState *Find(v8::Isolate *isolate) {
            thread_local v8::Isolate *lastIsolate = nullptr;
            thread_local IsolateState *lastState  = nullptr;
            thread_local uint64_t lastGeneration  = 0;
            const uint64_t generation             = gIsolatesGeneration.load(std::memory_order_acquire);
            if (lastIsolate == isolate && lastGeneration == generation) {
                return lastState;
            }
            std::lock_guard lock(gIsolatesMutex);
            const auto it  = gIsolates.find(isolate);
            lastIsolate    = isolate;
            lastState      = it != gIsolates.end() ? it->second.get() : nullptr;
            lastGeneration = generation;
            return lastState;
        }

        // Frames of script looked at; a stack this deep or deeper is not told apart.
        constexpr int kMaxTrackedDepth = 48;

        v8::Local<v8::StackTrace> ScriptStack(v8::Isolate *isolate, int limit) {
            return v8::StackTrace::CurrentStackTrace(isolate, limit, static_cast<v8::StackTrace::StackTraceOptions>(v8::StackTrace::kLineNumber | v8::StackTrace::kColumnOffset | v8::StackTrace::kScriptId));
        }

        // Whether script of this isolate is running further up this thread's stack. The caller is inside the isolate.
        bool ScriptOnStack(v8::Isolate *isolate) {
            v8::HandleScope scope(isolate);
            return v8::StackTrace::CurrentStackTrace(isolate, 1, v8::StackTrace::kOverview)->GetFrameCount() > 0;
        }

        // The return addresses of the script and native frames on this thread's stack, from the native that called
        // the API up. The caller is inside an API call. 0 when there is no script, or V8 cannot tell.
        int SampleStack(v8::Isolate *isolate, void *at, std::array<void *, IsolateState::TracedStack::kMaxFrames> &frames) {
            // V8 starts from where script last left for native code; it wants the stack pointer only as a bound.
            v8::RegisterState registers;
            registers.pc = nullptr;
            registers.fp = nullptr;
            registers.sp = at;
            v8::SampleInfo info {};
            isolate->GetStackSample(registers, frames.data(), frames.size(), &info);
            return static_cast<int>(info.frames_count);
        }

        IsolateState::TracedStack &TracedSlot(IsolateState &state, uintptr_t at, const std::array<void *, IsolateState::TracedStack::kMaxFrames> &frames, int count) {
            if (state.traced == nullptr) {
                state.traced = std::make_unique<std::array<IsolateState::TracedStack, IsolateState::kTracedStacks>>();
            }
            uint64_t hash = at;
            for (int i = 0; i < count; ++i) {
                hash = (hash ^ reinterpret_cast<uintptr_t>(frames[i])) * 0x9E3779B97F4A7C15ull;
            }
            return (*state.traced)[(hash >> 32) % IsolateState::kTracedStacks];
        }

        // Forgets the nested calls that `stack`, the script's stack now, shows to have returned.
        void ForgetReturned(IsolateState &state, v8::Local<v8::StackTrace> stack) {
            v8::Isolate *isolate = state.isolate;
            const int depth      = stack->GetFrameCount();
            const auto returned  = [&](const IsolateState::NestedCall &call) {
                // No deeper than where the call was made from. Otherwise in progress if the frame that made it is
                // still there and still at that call. Frames come top first.
                if (depth <= call.depth) {
                    return true;
                }
                const v8::Local<v8::StackFrame> frame = stack->GetFrame(isolate, static_cast<uint32_t>(depth - call.depth));
                return frame->GetScriptId() != call.scriptId || frame->GetLineNumber() != call.line || frame->GetColumn() != call.column;
            };
            const auto end    = std::remove_if(state.nested, state.nested + state.nestedCount, returned);
            state.nestedCount = static_cast<int>(end - state.nested);
        }

        // Whether native code that called back into script may still be on the stack. Forgets the calls it finds
        // have returned.
        bool UnderNestedCall(IsolateState &state) {
            if (state.untracked) {
                return true;
            }
            if (state.nestedCount == 0) {
                return false;
            }
            v8::Isolate *isolate = state.isolate;
            v8::HandleScope scope(isolate);
            const v8::Local<v8::StackTrace> stack = ScriptStack(isolate, kMaxTrackedDepth);
            if (stack->GetFrameCount() >= kMaxTrackedDepth) {
                return true;
            }
            ForgetReturned(state, stack);
            return state.nestedCount != 0;
        }

        void Request(IsolateState &state) {
            if (!state.requested.exchange(true, std::memory_order_acq_rel)) {
                state.isolate->RequestInterrupt(
                    [](v8::Isolate *, void *data) {
                        auto *self = static_cast<IsolateState *>(data);
                        self->requested.store(false, std::memory_order_release);
                        ScriptGate *gate = gGate.load(std::memory_order_acquire);
                        // Held off: the tick goes on waiting and asks again (it does while it waits), by when what
                        // holds this off may have ended.
                        if (gate != nullptr && gate->OnScriptThread() && tHeldOff == 0 && gate->SafePointWanted() && !UnderNestedCall(*self)) {
                            // The tick's time, not the script's.
                            const ResourceMonitor::Scope parked(nullptr);
                            gate->OnSafePoint();
                        }
                    },
                    &state);
            }
        }

        // What held a safe point off is over: if the tick is still waiting, the script is asked again, since the
        // interrupt that found it held off is spent.
        void AskAgain(IsolateState *state) {
            ScriptGate *gate = gGate.load(std::memory_order_acquire);
            if (gate == nullptr || !gate->OnScriptThread() || !gate->SafePointWanted()) {
                return;
            }
            if (state != nullptr) {
                Request(*state);
            }
            else {
                RequestSafePoint();
            }
        }

        // The script thread holds the isolate's lock and is about to run script in it: a request made before this
        // may be lost, one made from here on is not.
        void Rearm(IsolateState &state) {
            state.requested.store(false, std::memory_order_release);
            ScriptGate *gate = gGate.load(std::memory_order_acquire);
            if (gate != nullptr && gate->OnScriptThread() && gate->SafePointWanted()) {
                Request(state);
            }
        }

        // False when there is no room left for it.
        bool Remember(IsolateState &state, const IsolateState::NestedCall &call) {
            // The same call site again, as a native that calls back once per element does: already remembered.
            if (std::find(state.nested, state.nested + state.nestedCount, call) != state.nested + state.nestedCount) {
                return true;
            }
            if (state.nestedCount == IsolateState::kMaxNestedCalls) {
                return false;
            }
            state.nested[state.nestedCount++] = call;
            return true;
        }

        // Every call the API makes that may run script, whether or not it does. One made while script is already
        // running came from native code that script called; any other is the script thread starting to run the
        // isolate.
        void OnBeforeCall(v8::Isolate *isolate) {
            // Held off: no safe point until whatever holds it off is done, and this call returns before that.
            if (tHeldOff != 0 || gGate.load(std::memory_order_acquire) == nullptr) {
                return;
            }
            IsolateState *state = Find(isolate);
            if (state == nullptr || state->untracked) {
                return;
            }
            void *const at = FW_STACK_ADDRESS();
            std::array<void *, IsolateState::TracedStack::kMaxFrames> frames;
            const uint64_t collections = state->collections;
            const int count            = SampleStack(isolate, at, frames);
            // A full sample may be a part of the stack only, which is not enough to know it by.
            IsolateState::TracedStack *traced = nullptr;
            if (count > 0 && count < IsolateState::TracedStack::kMaxFrames) {
                traced = &TracedSlot(*state, reinterpret_cast<uintptr_t>(at), frames, count);
                if (traced->collections == state->collections && traced->at == reinterpret_cast<uintptr_t>(at) && traced->count == count && std::equal(frames.begin(), frames.begin() + count, traced->frames.begin()) && Remember(*state, traced->call)) {
                    return;
                }
            }

            v8::HandleScope scope(isolate);
            const v8::Local<v8::StackTrace> stack = ScriptStack(isolate, kMaxTrackedDepth);
            const int depth                       = stack->GetFrameCount();
            if (depth == 0) {
                Rearm(*state);
                return;
            }
            if (depth >= kMaxTrackedDepth) {
                state->untracked = true;
                return;
            }
            const v8::Local<v8::StackFrame> top = stack->GetFrame(isolate, 0);
            const IsolateState::NestedCall call {depth, top->GetScriptId(), top->GetLineNumber(), top->GetColumn()};
            if (!Remember(*state, call)) {
                // Most have returned: a script that works through many natives gets here, not one nested this deep.
                ForgetReturned(*state, stack);
                if (!Remember(*state, call)) {
                    state->untracked = true;
                    return;
                }
            }
            // The trace allocates, so it can collect: the addresses sampled before it may be out of date.
            if (traced != nullptr && collections == state->collections) {
                traced->collections = collections;
                traced->at          = reinterpret_cast<uintptr_t>(at);
                traced->count       = count;
                traced->call        = call;
                std::copy_n(frames.begin(), count, traced->frames.begin());
            }
        }

        void OnMarkCompact(v8::Isolate *, v8::GCType, v8::GCCallbackFlags, void *data) {
            ++static_cast<IsolateState *>(data)->collections;
        }

        // The outermost call into the isolate returned: nothing native is left under script there.
        void OnCallCompleted(v8::Isolate *isolate) {
            IsolateState *state = Find(isolate);
            if (state != nullptr && (state->nestedCount != 0 || state->untracked)) {
                state->nestedCount = 0;
                state->untracked   = false;
                AskAgain(state);
            }
        }
    } // namespace

    void ScriptGate::Install(ScriptGate *gate) {
        gGate.store(gate, std::memory_order_release);
    }

    ScriptGate *ScriptGate::Get() {
        return gGate.load(std::memory_order_acquire);
    }

    RuntimeEntry::RuntimeEntry(Into into) {
        ScriptGate *gate = gGate.load(std::memory_order_acquire);
        if (gate == nullptr) {
            return;
        }
        if (!gate->OnScriptThread()) {
            if (into == Into::OwnIsolate) {
                return;
            }
            // The script thread finishes its task before this returns, and may need an isolate this thread has
            // locked to do it: let go of it for the wait. Locals made in it stay valid.
            v8::Isolate *held = v8::Isolate::TryGetCurrent();
            if (held != nullptr && v8::Locker::IsLocked(held)) {
                const v8::Unlocker unlocked(held);
                gate->EnterFromOutside();
            }
            else {
                gate->EnterFromOutside();
            }
            _outside = gate;
            return;
        }
        // Already held off: nothing to find out. Otherwise script further up the stack means native code brought us
        // here, from whichever isolate this thread is in now.
        v8::Isolate *current = v8::Isolate::TryGetCurrent();
        if (tHeldOff != 0 || (current != nullptr && current->InContext() && ScriptOnStack(current))) {
            ++tHeldOff;
            _holdsOff = true;
        }
    }

    RuntimeEntry::~RuntimeEntry() {
        if (_outside != nullptr) {
            _outside->LeaveFromOutside();
        }
        else if (_holdsOff && --tHeldOff == 0) {
            AskAgain(nullptr);
        }
    }

    NoSafePoint::NoSafePoint() {
        ++tHeldOff;
    }

    NoSafePoint::~NoSafePoint() {
        if (--tHeldOff == 0) {
            AskAgain(nullptr);
        }
    }

    void RegisterIsolate(v8::Isolate *isolate) {
        auto state     = std::make_unique<IsolateState>();
        state->isolate = isolate;
        isolate->AddGCEpilogueCallback(&OnMarkCompact, state.get(), v8::kGCTypeMarkSweepCompact);
        {
            std::lock_guard lock(gIsolatesMutex);
            gIsolates[isolate] = std::move(state);
        }
        gIsolatesGeneration.fetch_add(1, std::memory_order_acq_rel);
        isolate->AddBeforeCallEnteredCallback(&OnBeforeCall);
        isolate->AddCallCompletedCallback(&OnCallCompleted);
    }

    void UnregisterIsolate(v8::Isolate *isolate) {
        isolate->RemoveBeforeCallEnteredCallback(&OnBeforeCall);
        isolate->RemoveCallCompletedCallback(&OnCallCompleted);
        {
            std::lock_guard lock(gIsolatesMutex);
            if (const auto it = gIsolates.find(isolate); it != gIsolates.end()) {
                isolate->RemoveGCEpilogueCallback(&OnMarkCompact, it->second.get());
                it->second->traced.reset();
                // Spent: a request that finds it set queues nothing more on an isolate about to go.
                it->second->requested.store(true, std::memory_order_release);
                gRetired.push_back(std::move(it->second));
                gIsolates.erase(it);
            }
        }
        gIsolatesGeneration.fetch_add(1, std::memory_order_acq_rel);
    }

    void OnIsolateRunning(v8::Isolate *isolate) {
        if (gGate.load(std::memory_order_acquire) == nullptr) {
            return;
        }
        if (IsolateState *state = Find(isolate)) {
            Rearm(*state);
        }
    }

    void RequestSafePoint() {
        std::lock_guard lock(gIsolatesMutex);

        for (const auto &[isolate, state] : gIsolates) {
            Request(*state);
        }
    }

    void InterruptIsolates(v8::InterruptCallback callback, void *data) {
        std::lock_guard lock(gIsolatesMutex);
        for (const auto &[isolate, state] : gIsolates) {
            isolate->RequestInterrupt(callback, data);
        }
    }

    void InterruptIsolate(v8::Isolate *isolate, v8::InterruptCallback callback, void *data) {
        // Under the lock: an isolate leaves the table before it is disposed.
        std::lock_guard lock(gIsolatesMutex);
        if (gIsolates.contains(isolate)) {
            isolate->RequestInterrupt(callback, data);
        }
    }
} // namespace Framework::Scripting
