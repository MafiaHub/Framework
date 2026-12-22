/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "frame_signal.h"

#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#else
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Framework::Voice {
#if defined(_WIN32)
    FrameSignal::FrameSignal() {
        // Auto-reset: one wait consumes it.
        _handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }

    FrameSignal::~FrameSignal() {
        if (_handle != nullptr) {
            CloseHandle(_handle);
        }
    }

    void FrameSignal::Notify() noexcept {
        if (_handle != nullptr && _pending.exchange(1, std::memory_order_acq_rel) == 0) {
            SetEvent(_handle);
        }
    }

    bool FrameSignal::Wait(std::chrono::milliseconds timeout) noexcept {
        if (_handle == nullptr) {
            std::this_thread::sleep_for(timeout);
            return false;
        }
        const bool notified = WaitForSingleObject(_handle, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
        _pending.exchange(0, std::memory_order_acq_rel);
        return notified;
    }
#elif defined(__APPLE__)
    FrameSignal::FrameSignal() {
        _handle = dispatch_semaphore_create(0);
    }

    FrameSignal::~FrameSignal() {
        if (_handle != nullptr) {
            dispatch_release(static_cast<dispatch_semaphore_t>(_handle));
        }
    }

    void FrameSignal::Notify() noexcept {
        if (_handle != nullptr && _pending.exchange(1, std::memory_order_acq_rel) == 0) {
            dispatch_semaphore_signal(static_cast<dispatch_semaphore_t>(_handle));
        }
    }

    bool FrameSignal::Wait(std::chrono::milliseconds timeout) noexcept {
        if (_handle == nullptr) {
            std::this_thread::sleep_for(timeout);
            return false;
        }
        const dispatch_time_t deadline = dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(timeout.count()) * NSEC_PER_MSEC);
        const bool notified            = dispatch_semaphore_wait(static_cast<dispatch_semaphore_t>(_handle), deadline) == 0;
        _pending.exchange(0, std::memory_order_acq_rel);
        return notified;
    }
#else
    // The kernel compares and sleeps on _pending itself, so it has to be the bare 32-bit word.
    static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t) && std::atomic<uint32_t>::is_always_lock_free);

    FrameSignal::FrameSignal()  = default;
    FrameSignal::~FrameSignal() = default;

    void FrameSignal::Notify() noexcept {
        if (_pending.exchange(1, std::memory_order_acq_rel) == 0) {
            syscall(SYS_futex, &_pending, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
        }
    }

    bool FrameSignal::Wait(std::chrono::milliseconds timeout) noexcept {
        // A futex rather than a semaphore: FUTEX_WAIT takes a relative timeout on the monotonic
        // clock with any C library, where sem_timedwait takes a wall clock deadline and a clock
        // stepped back would hold a non-signalling source's poll until it caught up.
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (_pending.exchange(0, std::memory_order_acq_rel) == 0) {
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) {
                return false;
            }
            timespec relative {};
            relative.tv_sec  = static_cast<time_t>(left / 1000000000);
            relative.tv_nsec = static_cast<long>(left % 1000000000);
            // Returns at once when a Notify got in since the exchange. Every way it returns, a
            // signal and a spurious wake included, is settled by the exchange above.
            syscall(SYS_futex, &_pending, FUTEX_WAIT_PRIVATE, 0, &relative, nullptr, 0);
        }
        return true;
    }
#endif
} // namespace Framework::Voice
