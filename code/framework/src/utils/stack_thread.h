/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstddef>
#include <functional>

#ifndef _WIN32
#include <pthread.h>
#endif

namespace Framework::Utils {
    // A thread with a stack of the size asked for, which std::thread cannot be given. For the threads that run
    // script: V8 lets a script go down to 984 KB below where its thread's stack starts, whatever the stack's size,
    // and a thread's default is 512 KB on macOS and 1 MB on Windows. On less than V8 counts on, a script that
    // recurses without end runs off the stack before V8 answers it with a RangeError.
    class StackThread final {
      public:
        // The stack of a thread that runs script, as Node gives its Workers.
        static constexpr size_t kScriptStackBytes = size_t {4} * 1024 * 1024;

        StackThread() = default;
        // Throws std::system_error when the thread cannot be started, as std::thread does.
        StackThread(size_t stackBytes, std::function<void()> entry);
        // Of a thread joined or never started, as std::thread's.
        ~StackThread();

        StackThread(StackThread &&other) noexcept;
        StackThread &operator=(StackThread &&other) noexcept;
        StackThread(const StackThread &)            = delete;
        StackThread &operator=(const StackThread &) = delete;

        bool Joinable() const {
            return _started;
        }
        void Join();

      private:
#ifdef _WIN32
        void *_handle = nullptr;
#else
        pthread_t _thread {};
#endif
        bool _started = false;
    };
} // namespace Framework::Utils
