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

#include <flecs.h>

#include <cstdint>

namespace Framework::World::Archetypes {
    namespace Replication = Framework::Networking::Replication;

    // Configures an entity as a player's avatar: the connection owns it (its Transform is then written
    // by that client) and, on the server, it is the connection's viewer: its Transform and Streaming
    // range drive that client's interest set (ReplicationManager::SetViewer, which also gives it the
    // Avatar component). Player metadata (nickname, hardware id) belongs in the game's own components.
    class PlayerArchetype final {
      public:
        // Server: through the handle held on the entity. The world is the replication manager's, held
        // by the handle, so the calls below nest on it.
        template <typename T>
        void SetupServer(Replication::ReplicationManager &replication, const Replication::Ref<T> &entity, MafiaNet::PeerGuid guid) {
            if (entity) {
                replication.SetOwner(entity.Entity(), guid);
                replication.SetViewer(guid, entity.Id());
            }
        }
    };
} // namespace Framework::World::Archetypes
