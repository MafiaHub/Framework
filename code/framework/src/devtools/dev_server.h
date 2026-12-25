/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "instance_file.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace httplib {
    class Server;
}

namespace Framework::Devtools {
    class Registry;

    // A TCP port of 127.0.0.1 nothing listens on now, for a library that only takes a number; 0 when there is none.
    int FreeLocalPort();

    // The registry over HTTP, on 127.0.0.1 and a port the system picks, for whoever can read the instance file:
    //   GET /commands                 [{name, description, paramsSchema, affinity, effect}]
    //   POST /call {name, params}     {ok: true, result} or {ok: false, error}
    // Each request needs the instance file's token in X-Fw-Token. It serves on threads of its own.
    class DevServer final {
      public:
        // `registry` must outlive it.
        DevServer(Registry &registry, std::string role, std::string name);
        ~DevServer();
        DevServer(const DevServer &)            = delete;
        DevServer &operator=(const DevServer &) = delete;

        // Listens, then writes the instance file. False, with nothing left open, when either fails.
        bool Start();
        // Waits for the requests in hand: Registry::Close() first, or one waits out its timeout.
        void Stop();

        uint16_t Port() const {
            return _info.port;
        }
        const std::string &Token() const {
            return _info.token;
        }
        const std::filesystem::path &InstancePath() const {
            return _file.Path();
        }

        // How long a call waits for its thread to take it (5 s). One that was taken is waited for to its end.
        void SetCallTimeout(std::chrono::milliseconds timeout) {
            _callTimeoutMs.store(timeout.count());
        }

      private:
        Registry &_registry;
        InstanceInfo _info;
        InstanceFile _file;
        std::unique_ptr<httplib::Server> _server;
        std::thread _thread;
        std::atomic<std::chrono::milliseconds::rep> _callTimeoutMs {5000};
    };
} // namespace Framework::Devtools
