/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <atomic>
#include <function2/function2.hpp>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <utility>

namespace Framework::Utils {
    using CommandCallback = fu2::function<void(const std::string &) const>;
    class CommandListener final {
      private:
        std::queue<std::string> _queue;
        std::mutex _mutex;
        CommandCallback _cb;
        std::atomic_bool _running = false;
        // The POSIX reader, joined by Shutdown(); the Windows reader is detached.
        std::thread _thread;

        void Push(std::string line);

      public:
        CommandListener();
        ~CommandListener();
        CommandListener(const CommandListener &)            = delete;
        CommandListener &operator=(const CommandListener &) = delete;

        void SetCommandCallback(CommandCallback cb) {
            _cb = std::move(cb);
        }

        void Update();

        void Shutdown();
    };
} // namespace Framework::Utils
