/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <atomic>
#include <cstdint>

namespace Framework::Integrations::Server {
    // How connection requests ended since the server started. Counted on the packet and the script thread.
    struct AdmissionStats {
        std::atomic<uint64_t> admitted {0};
        std::atomic<uint64_t> refused {0};       // by a playerConnecting handler
        std::atomic<uint64_t> handlerFailed {0}; // one threw or rejected
        std::atomic<uint64_t> timedOut {0};
        std::atomic<uint64_t> full {0};
        std::atomic<uint64_t> abandoned {0};   // the client left, or MafiaNet gave the request up
        std::atomic<uint64_t> rateLimited {0}; // its address asked too often
        std::atomic<uint64_t> badIdentity {0}; // none, or an account proof that failed
    };
} // namespace Framework::Integrations::Server
