/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "resource_monitor.h"

#include <v8.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace Framework::Scripting {
    /**
     * Notices, from a thread of its own, that the script a monitor charges has run past a limit without returning, and
     * has the script's isolate call back on the thread that runs it. It decides nothing: by the time the callback runs
     * the script may have returned and another be running, so the callback asks the monitor again
     * (ResourceMonitor::RunningMs), on the one thread where the answer holds still.
     *
     * It asks for as long as the script stays over the limit: V8 can forget a request made while nobody holds the
     * isolate's lock, and native code between the script and its caller may call into script again.
     *
     * What does not come back to V8 (a synchronous child process, a native call that blocks) is not interrupted before
     * it does.
     */
    class ScriptWatchdog final {
      public:
        // `monitor` and whatever `data` is outlive this, and `data` every isolate the monitor tracks.
        ScriptWatchdog(const ResourceMonitor &monitor, std::chrono::milliseconds limit, v8::InterruptCallback callback, void *data);
        ~ScriptWatchdog();

        ScriptWatchdog(const ScriptWatchdog &)            = delete;
        ScriptWatchdog &operator=(const ScriptWatchdog &) = delete;

      private:
        void Watch(std::chrono::milliseconds limit, v8::InterruptCallback callback, void *data);

        const ResourceMonitor &_monitor;
        std::mutex _mutex;
        std::condition_variable _wake;
        bool _stop = false;
        // Last: it reads the rest from its first instruction.
        std::thread _thread;
    };
} // namespace Framework::Scripting
