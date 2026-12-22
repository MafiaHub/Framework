/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

namespace Framework::Voice {
    // Raises the calling thread to an audio thread's priority for as long as this lives, and
    // puts it back after. For a thread that has to keep pace with a sound card: one at normal
    // priority waits behind every game thread whenever the machine is busy, and the frame it was
    // woken for goes out late.
    //
    // Windows: MMCSS's "Audio" task, the class miniaudio's own device thread joins, falling back
    // to THREAD_PRIORITY_HIGHEST when MMCSS refuses. macOS: the user-interactive QoS class.
    // Linux: unchanged, since raising a thread there takes a privilege a game does not have.
    class AudioThreadPriority final {
      public:
        AudioThreadPriority();
        ~AudioThreadPriority();

        AudioThreadPriority(const AudioThreadPriority &)            = delete;
        AudioThreadPriority &operator=(const AudioThreadPriority &) = delete;

      private:
        // The MMCSS registration, when there is one.
        void *_task  = nullptr;
        bool _raised = false;
    };
} // namespace Framework::Voice
