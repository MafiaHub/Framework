/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "audio_thread_priority.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <avrt.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#endif

namespace Framework::Voice {
    AudioThreadPriority::AudioThreadPriority() {
#if defined(_WIN32)
        DWORD taskIndex = 0;
        _task           = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
        if (_task == nullptr) {
            _raised = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != 0;
        }
#elif defined(__APPLE__)
        _raised = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;
#endif
    }

    AudioThreadPriority::~AudioThreadPriority() {
#if defined(_WIN32)
        if (_task != nullptr) {
            AvRevertMmThreadCharacteristics(_task);
        }
        else if (_raised) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        }
#elif defined(__APPLE__)
        (void)_task;
        if (_raised) {
            pthread_set_qos_class_self_np(QOS_CLASS_DEFAULT, 0);
        }
#else
        (void)_task;
        (void)_raised;
#endif
    }
} // namespace Framework::Voice
