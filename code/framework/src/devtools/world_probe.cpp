/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "world_probe.h"

#include "text.h"

#include <networking/replication/components.h>
#include <networking/replication/entity_registry.h>

#include <mafianet/ecs.h>

#include <vector>

namespace Framework::Devtools {
    namespace {
        // Marks a world Attach() has been through: a client's world is replaced when its peer starts again.
        struct Probed {};

        nlohmann::json TypeNameOf(flecs::entity entity) {
            const auto *type       = entity.try_get<Networking::Replication::EntityType>();
            const auto *registered = type != nullptr ? Networking::Replication::EntityRegistry::Get().Find(type->id) : nullptr;
            return registered != nullptr ? nlohmann::json(registered->name) : nlohmann::json(nullptr);
        }
    } // namespace

    void WorldProbe::Attach(flecs::world &world, bool isServer) {
        world.add<Probed>();
        _systems.clear();
        RegisterReflection(world);
        ecs_measure_system_time(world, true);

        // They hold the log, not this: a world outlives neither, but is torn down after the probe on a client.
        // The server names an entity once it is complete (World::Create); a client learns its type as it spawns.
        const auto spawned = [events = _events](flecs::entity entity) {
            events->Record({.kind = "entity.spawn", .entity = Networking::Replication::IdOf(entity), .data = {{"type", TypeNameOf(entity)}}});
        };
        if (!isServer) {
            world.observer<const Networking::Replication::EntityType>("fw::Devtools::Spawned").event(flecs::OnSet).each([spawned](flecs::entity entity, const Networking::Replication::EntityType &) {
                spawned(entity);
            });
        }
        else {
            world.observer("fw::Devtools::Spawned").with<MafiaNet::ecs::NetworkId>().event(flecs::OnAdd).each([spawned](flecs::entity entity) {
                spawned(entity);
            });
        }
        world.observer<const Networking::Replication::EntityType>("fw::Devtools::Despawned").event(flecs::OnRemove).each([events = _events](flecs::entity entity, const Networking::Replication::EntityType &) {
            events->Record({.kind = "entity.despawn", .entity = Networking::Replication::IdOf(entity), .data = {{"type", TypeNameOf(entity)}}});
        });
        world.observer<const Networking::Replication::Ownership>("fw::Devtools::Owned").event(flecs::OnSet).each([events = _events](flecs::entity entity, const Networking::Replication::Ownership &ownership) {
            // An entity being created is given its first, unowned, Ownership before it has an id.
            if (const auto id = Networking::Replication::IdOf(entity)) {
                const bool owned = ownership.owner != MafiaNet::UNASSIGNED_PEER_GUID;
                events->Record({.kind = "entity.owner", .entity = id, .player = owned ? static_cast<uint64_t>(ownership.owner) : 0});
            }
        });
    }

    void WorldProbe::Sample(Networking::Replication::ReplicationManager &manager) {
        manager.GetWorld().WithFlecs([&](flecs::world &world) {
            if (!world.has<Probed>()) {
                Attach(world, manager.IsServer());
            }
            ecs_iter_t it = ecs_each_id(world, EcsSystem);
            while (ecs_each_next(&it)) {
                for (int32_t row = 0; row < it.count; ++row) {
                    const ecs_system_t *data = ecs_system_get(world, it.entities[row]);
                    if (data == nullptr) {
                        continue;
                    }
                    System &system = _systems[it.entities[row]];
                    if (data->time_spent > system.spentBefore) {
                        system.window.Push(static_cast<double>(data->time_spent) - static_cast<double>(system.spentBefore));
                    }
                    system.spentBefore = data->time_spent;
                }
            }
            std::erase_if(_systems, [&world](const auto &entry) {
                return !ecs_is_alive(world, entry.first);
            });
        });
    }
} // namespace Framework::Devtools
