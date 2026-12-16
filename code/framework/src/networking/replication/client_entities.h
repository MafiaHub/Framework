/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "components.h"
#include "entity_registry.h"
#include "replication_manager.h"

#include <flecs.h>

#include <function2/function2.hpp>

namespace Framework::Networking::Replication {
    // Client: replicated entities as flecs entities. A client has one thread, so it reads its world
    // directly; an entity stays valid until the server despawns it (check is_alive() on one kept
    // across frames). Remote values to draw are Interpolated<T> where an entity has them (entities
    // this client does not control), T otherwise.
    class ClientEntities final {
      public:
        explicit ClientEntities(ReplicationManager &manager): _manager(manager) {}

        flecs::world &Flecs() const {
            return _manager.Flecs();
        }

        // The local copy of the server entity with this id, or an empty entity.
        flecs::entity Find(EntityId id) const {
            return _manager.GetWorld().Find(id);
        }
        // The same, only if it is of the registered type T.
        template <EntityKind T>
        flecs::entity Get(EntityId id) const {
            const flecs::entity entity = Find(id);
            if constexpr (!std::is_same_v<T, AnyEntity>) {
                if (entity && !IsEntityOfType<T>(entity)) {
                    return flecs::entity();
                }
            }
            return entity;
        }

        void ForEachEntity(const fu2::function<void(flecs::entity) const> &fn) const {
            Flecs().each([&fn](flecs::entity entity, const ServerId &) {
                if (!entity.has<MafiaNet::ecs::Despawning>()) {
                    fn(entity);
                }
            });
        }
        template <EntityKind T>
        void ForEach(const fu2::function<void(flecs::entity) const> &fn) const {
            ForEachEntity([&fn](flecs::entity entity) {
                if constexpr (std::is_same_v<T, AnyEntity>) {
                    fn(entity);
                }
                else if (IsEntityOfType<T>(entity)) {
                    fn(entity);
                }
            });
        }
        // Every player's avatar with the guid of the player it stands for.
        void ForEachAvatar(const fu2::function<void(MafiaNet::PeerGuid, flecs::entity) const> &fn) const {
            Flecs().each([&fn](flecs::entity entity, const Avatar &avatar) {
                if (!entity.has<MafiaNet::ecs::Despawning>()) {
                    fn(avatar.player, entity);
                }
            });
        }

      private:
        ReplicationManager &_manager;
    };
} // namespace Framework::Networking::Replication
