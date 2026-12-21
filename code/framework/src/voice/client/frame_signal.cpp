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
#include <cerrno>
#include <ctime>
#include <new>
#include <semaphore.h>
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
        if (_handle != nullptr && !_pending.exchange(true, std::memory_order_acq_rel)) {
            SetEvent(_handle);
        }
    }

    bool FrameSignal::Wait(std::chrono::milliseconds timeout) noexcept {
        if (_handle == nullptr) {
            std::this_thread::sleep_for(timeout);
            return false;
        }
        const bool notified = WaitForSingleObject(_handle, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
        _pending.exchange(false, std::memory_order_acq_rel);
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
        if (_handle != nullptr && !_pending.exchange(true, std::memory_order_acq_rel)) {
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
        _pending.exchange(false, std::memory_order_acq_rel);
        return notified;
    }
#else
    FrameSignal::FrameSignal() {
        auto *semaphore = new (std::nothrow) sem_t;
        if (semaphore != nullptr && sem_init(semaphore, 0, 0) != 0) {
            delete semaphore;
            semaphore = nullptr;
        }
        _handle = semaphore;
    }

    FrameSignal::~FrameSignal() {
        if (_handle != nullptr) {
            sem_destroy(static_cast<sem_t *>(_handle));
            delete static_cast<sem_t *>(_handle);
        }
    }

    void FrameSignal::Notify() noexcept {
        // Only on the false-to-true edge: a semaphore is a counter, and this is used as an
        // event. A post that lands after a timed-out Wait leaves a spare count, which costs a
        // spurious wake and nothing more.
        if (_handle != nullptr && !_pending.exchange(true, std::memory_order_acq_rel)) {
            sem_post(static_cast<sem_t *>(_handle));
        }
    }

    bool FrameSignal::Wait(std::chrono::milliseconds timeout) noexcept {
        if (_handle == nullptr) {
            std::this_thread::sleep_for(timeout);
            return false;
        }

        // On the monotonic clock where the C library can wait on one (glibc 2.30): a wall clock
        // stepped back would otherwise hold a non-signalling source's poll until it caught up.
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
        constexpr clockid_t kClock = CLOCK_MONOTONIC;
#else
        constexpr clockid_t kClock = CLOCK_REALTIME;
#endif
        timespec deadline {};
        clock_gettime(kClock, &deadline);
        const long long nanoseconds = static_cast<long long>(deadline.tv_nsec) + static_cast<long long>(timeout.count()) * 1000000LL;
        deadline.tv_sec += static_cast<time_t>(nanoseconds / 1000000000LL);
        deadline.tv_nsec = static_cast<long>(nanoseconds % 1000000000LL);

        int result = 0;
        do {
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
            result = sem_clockwait(static_cast<sem_t *>(_handle), kClock, &deadline);
#else
            result = sem_timedwait(static_cast<sem_t *>(_handle), &deadline);
#endif
        } while (result != 0 && errno == EINTR);

        _pending.exchange(false, std::memory_order_acq_rel);
        return result == 0;
    }
#endif
} // namespace Framework::Voice
