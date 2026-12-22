/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace Framework::Voice {
    // Wakes VoiceClient's capture thread when a microphone frame may be ready, so it is encoded
    // as the sound card delivers it rather than on the next poll. A poll is no substitute: a
    // Windows sleep is rounded up to the system timer, 15.6ms unless the process raises it (and
    // Windows 11 stops honouring that for a minimised window), which is most of a 20ms frame.
    //
    // The audio callback's side never allocates, locks or waits: it is one atomic exchange, and
    // only when the capture thread is not already due to wake, one kernel signal (SetEvent,
    // dispatch_semaphore_signal or a futex wake), none of which block.
    class FrameSignal final {
      public:
        FrameSignal();
        ~FrameSignal();

        FrameSignal(const FrameSignal &)            = delete;
        FrameSignal &operator=(const FrameSignal &) = delete;

        // Any thread, a real-time audio callback included. Call it after the frame is readable:
        // several calls before the next Wait wake it once.
        void Notify() noexcept;

        // The one waiting thread. True when notified since the last Wait returned, false when
        // `timeout` ran out first. A Notify that races a timeout costs one spurious wake later,
        // never a lost one.
        bool Wait(std::chrono::milliseconds timeout) noexcept;

      private:
        // Whether a wake is already owed, so that a callback that runs every few milliseconds
        // makes one kernel call per drain, not one per block.
        std::atomic<uint32_t> _pending {0};
#if defined(_WIN32) || defined(__APPLE__)
        // The platform's event or semaphore. Elsewhere the futex is _pending.
        void *_handle = nullptr;
#endif
    };
} // namespace Framework::Voice
