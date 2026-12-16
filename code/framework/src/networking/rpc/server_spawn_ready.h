/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "rpc.h"

namespace Framework::Networking::RPC {
    // Server -> client, closing the spawn barrier: the server ran OnPlayerReady for this connection
    // after its ClientSpawnReady. The client finalizes the connection on it, once.
    struct ServerSpawnReady {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::ServerSpawnReady");

        void Serialize(MafiaNet::BitStream *, bool) {}
    };
} // namespace Framework::Networking::RPC
