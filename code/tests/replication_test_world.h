/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/network_server.h"
#include "networking/replication/components.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"

#include <flecs.h>

#include <cstdint>

// Server entities for tests, made and reached through the world as a game's are.
namespace TestWorld {

    // An entity type with nothing but the Framework's components, for tests that need nothing more.
    struct Plain final {
        static constexpr const char *kTypeName = "Test::World::Plain";
    };

    inline uint32_t PlainType() {
        static const uint32_t type = Framework::Networking::Replication::EntityRegistry::Get().Register<Plain>();
        return type;
    }

    // A server-side replication manager with no network behind it. Started by default, so that state
    // bags may be written (they are written on a running server only), but never updated: no pass
    // runs and nothing is sent. Callbacks a test set are dropped before the world goes, since its
    // entities are destroyed with it.
    class Server final {
      public:
        explicit Server(bool start = true) {
            if (start) {
                manager->Start();
            }
        }
        ~Server() {
            manager->SetOnEntityCreated({});
            manager->SetOnEntityDestroyed({});
            manager->SetOnOwnerChanged({});
            manager->Stop();
        }
        Server(const Server &)            = delete;
        Server &operator=(const Server &) = delete;

        Framework::Networking::NetworkServer peer;
        Framework::Networking::Replication::ReplicationManager *manager = peer.GetReplicationManager();
        Framework::Networking::Replication::World &world                = (manager->Init(peer.GetPeer(), true), manager->GetWorld());

        Framework::Networking::Replication::EntityId Make(uint32_t typeId = PlainType()) {
            return world.Create(typeId).Id();
        }
        template <typename T>
        Framework::Networking::Replication::EntityId Make() {
            Framework::Networking::Replication::EntityRegistry::Get().Register<T>();
            return world.template Create<T>().Id();
        }

        // The flecs entity an id names, read without a handle: for a test on one thread, between steps.
        flecs::entity Entity(Framework::Networking::Replication::EntityId id) {
            return world.Find(id);
        }
    };
} // namespace TestWorld
