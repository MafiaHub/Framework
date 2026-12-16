/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/replication/components.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"

#include <cstdint>

namespace Framework::World::Archetypes {
    namespace Replication = Framework::Networking::Replication;

    // Hands a streamed entity to a connection (UNASSIGNED_PEER_GUID gives it back to the server),
    // through the handle held on it. Ownership is the server's to give; a client reads it from the
    // replicated Ownership component.
    class StreamingArchetype final {
      public:
        template <typename T>
        void SetupServer(Replication::ReplicationManager &replication, const Replication::Ref<T> &entity, MafiaNet::PeerGuid guid) {
            if (entity) {
                replication.SetOwner(entity.Entity(), guid);
            }
        }
    };
} // namespace Framework::World::Archetypes
