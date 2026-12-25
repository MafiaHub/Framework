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
    // Client -> server, the client's half of the spawn barrier: the initial replication download is
    // applied and the project's spawn is ready. Honoured once per connection, and only after the
    // server built the avatar (ClientJoin); the server answers with ServerSpawnReady.
    struct ClientSpawnReady {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::ClientSpawnReady");
        static constexpr bool kKeepOverRate = true;

        void Serialize(MafiaNet::BitStream *, bool) {}
    };
} // namespace Framework::Networking::RPC
