/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "stack_thread.h"

#include <cerrno>
#include <exception>
#include <memory>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>

#include <process.h>
#endif

namespace Framework::Utils {
    namespace {
#ifdef _WIN32
        unsigned __stdcall Entry(void *argument) {
            const std::unique_ptr<std::function<void()>> entry(static_cast<std::function<void()> *>(argument));
            (*entry)();
            return 0;
        }
#else
        void *Entry(void *argument) {
            const std::unique_ptr<std::function<void()>> entry(static_cast<std::function<void()> *>(argument));
            (*entry)();
            return nullptr;
        }
#endif
    } // namespace

    StackThread::StackThread(size_t stackBytes, std::function<void()> entry) {
        auto argument = std::make_unique<std::function<void()>>(std::move(entry));
#ifdef _WIN32
        // The size is what to reserve; without the flag it is what to commit at once, on the default reserve.
        _handle = reinterpret_cast<void *>(_beginthreadex(nullptr, static_cast<unsigned>(stackBytes), &Entry, argument.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
        if (_handle == nullptr) {
            throw std::system_error(errno, std::generic_category(), "StackThread");
        }
#else
        pthread_attr_t attributes;
        int error = pthread_attr_init(&attributes);
        if (error == 0) {
            error = pthread_attr_setstacksize(&attributes, stackBytes);
            if (error == 0) {
                error = pthread_create(&_thread, &attributes, &Entry, argument.get());
            }
            pthread_attr_destroy(&attributes);
        }
        if (error != 0) {
            throw std::system_error(error, std::generic_category(), "StackThread");
        }
#endif
        // The thread's from here on.
        (void)argument.release();
        _started = true;
    }

    StackThread::~StackThread() {
        if (_started) {
            std::terminate();
        }
    }

#ifdef _WIN32
    StackThread::StackThread(StackThread &&other) noexcept: _handle(std::exchange(other._handle, nullptr)), _started(std::exchange(other._started, false)) {}
#else
    StackThread::StackThread(StackThread &&other) noexcept: _thread(std::exchange(other._thread, pthread_t {})), _started(std::exchange(other._started, false)) {}
#endif

    StackThread &StackThread::operator=(StackThread &&other) noexcept {
        if (_started) {
            std::terminate();
        }
#ifdef _WIN32
        _handle = std::exchange(other._handle, nullptr);
#else
        _thread = std::exchange(other._thread, pthread_t {});
#endif
        _started = std::exchange(other._started, false);
        return *this;
    }

    void StackThread::Join() {
#ifdef _WIN32
        WaitForSingleObject(_handle, INFINITE);
        CloseHandle(_handle);
        _handle = nullptr;
#else
        pthread_join(_thread, nullptr);
#endif
        _started = false;
    }
} // namespace Framework::Utils
