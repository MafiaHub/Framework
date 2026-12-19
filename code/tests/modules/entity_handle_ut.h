/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "core_modules.h"
#include "networking/replication/components.h"
#include "networking/replication/entities/text_label_entity.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"
#include "scripting/builtins/entity.h"
#include "scripting/builtins/text_label.h"

#include <cstdint>
#include <vector>

// An id names one entity for good: MafiaNet gives a freed index to a new entity once its quarantine is
// over, with another generation, so another id. Neither a handle kept past its entity's death nor the
// bare id (a number a script kept) reaches the entity that has the index next.
class EntityHandleWorld {
  public:
    TestWorld::Server server;

    EntityHandleWorld() {
        Framework::CoreModules::SetReplication(server.manager);
    }
    ~EntityHandleWorld() {
        Framework::CoreModules::SetReplication(nullptr);
    }

    static uint32_t IndexOf(uint64_t id) {
        return MafiaNet::ecs::NetworkId {id}.Index();
    }

    // Runs passes, making an entity after each, until one is given the index of `id` again (the
    // quarantine is over). The others are kept, so the only index freed is the one waited for. 0 if it
    // never comes back.
    uint64_t MakeWithReusedIndex(uint64_t id, uint32_t typeId = TestWorld::PlainType()) {
        for (int pass = 0; pass < 4096; ++pass) {
            server.manager->Update();
            Framework::Networking::Replication::World::Settle();
            const uint64_t made = server.Make(typeId);
            if (IndexOf(made) == IndexOf(id)) {
                return made;
            }
        }
        return 0;
    }

    glm::vec3 Position(uint64_t id) {
        return server.Entity(id).try_get<Framework::Networking::Replication::Transform>()->position;
    }
};

MODULE(entity_handle, {
    IT("gives the entity that has a dead one's index another id", {
        EntityHandleWorld rig;
        const uint64_t first = rig.server.Make();
        EQUALS(rig.server.world.Destroy(first), true);
        const uint64_t second = rig.MakeWithReusedIndex(first);
        EQUALS(second != 0, true);
        EQUALS(second != first, true);
        EQUALS(rig.server.world.Exists(second), true);
        EQUALS(rig.server.world.Exists(first), false);
        EQUALS(rig.server.world.Incarnation(first), flecs::entity_t {0});
        // Exact as the number a script holds.
        EQUALS(static_cast<uint64_t>(static_cast<double>(second)), second);
    });

    IT("does not reach the entity that has its index once the one it named is gone", {
        EntityHandleWorld rig;
        const uint64_t first = rig.server.Make();
        Framework::Scripting::Builtins::Entity handle(first);
        handle.SetPosition(Framework::Scripting::Builtins::Vector3(1.0f, 2.0f, 3.0f));
        EQUALS(handle.GetPosition().getX(), 1.0f);

        EQUALS(rig.server.world.Destroy(first), true);
        const uint64_t second = rig.MakeWithReusedIndex(first);
        EQUALS(second != 0 && second != first, true);
        if (second == 0 || second == first) {
            break;
        }

        // A handle made for the new entity names it...
        Framework::Scripting::Builtins::Entity fresh(second);
        fresh.SetPosition(Framework::Scripting::Builtins::Vector3(7.0f, 0.0f, 0.0f));
        EQUALS(fresh.GetPosition().getX(), 7.0f);
        // ...the old one stays stale: it neither reads it nor moves it.
        EQUALS(handle.GetId(), first);
        EQUALS(handle.GetPosition().getX(), 0.0f);
        handle.SetPosition(Framework::Scripting::Builtins::Vector3(9.0f, 9.0f, 9.0f));
        handle.SetVirtualWorld(5);
        EQUALS(rig.Position(second).x, 7.0f);
        EQUALS(fresh.GetVirtualWorld(), 0u);
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        EQUALS(handle.ResolveOwner(owner), false);
        EQUALS(fresh.ResolveOwner(owner), true);
        // And so does a handle made now from the id alone, as from a number a script kept.
        Framework::Scripting::Builtins::Entity late(first);
        late.SetPosition(Framework::Scripting::Builtins::Vector3(9.0f, 9.0f, 9.0f));
        EQUALS(late.GetPosition().getX(), 0.0f);
        EQUALS(rig.Position(second).x, 7.0f);
        EQUALS(late.ResolveOwner(owner), false);
    });

    IT("never resolves a handle made for an id whose entity is gone, even once the index is given again", {
        EntityHandleWorld rig;
        const uint64_t first = rig.server.Make();
        EQUALS(rig.server.world.Destroy(first), true);
        // As an entityDestroyed argument is made: for an id that names nothing.
        Framework::Scripting::Builtins::Entity ghost(first);
        EQUALS(ghost.GetIncarnation().has_value(), true);
        EQUALS(*ghost.GetIncarnation(), uint64_t {0});

        const uint64_t second = rig.MakeWithReusedIndex(first);
        EQUALS(second != 0 && second != first, true);
        ghost.SetPosition(Framework::Scripting::Builtins::Vector3(4.0f, 0.0f, 0.0f));
        EQUALS(rig.Position(second).x, 0.0f);
        EQUALS(ghost.GetPosition().getX(), 0.0f);
    });

    IT("is made while the thread holds the world, for reading or for writing", {
        EntityHandleWorld rig;
        const uint64_t id = rig.server.Make();
        std::vector<Framework::Scripting::Builtins::Entity> handles;
        if (const auto held = rig.server.world.Write(id)) {
            handles.emplace_back(id);
        }
        if (const auto held = rig.server.world.Read(id)) {
            handles.emplace_back(id);
        }
        EQUALS(handles.size(), size_t {2});
        for (Framework::Scripting::Builtins::Entity &handle : handles) {
            EQUALS(*handle.GetIncarnation(), rig.server.Entity(id).id());
            handle.SetPosition(Framework::Scripting::Builtins::Vector3(2.0f, 0.0f, 0.0f));
            EQUALS(handle.GetPosition().getX(), 2.0f);
        }
    });

    IT("names the same entity when copied with its incarnation, as a transferred handle is", {
        EntityHandleWorld rig;
        const uint64_t first = rig.server.Make();
        const Framework::Scripting::Builtins::Entity handle(first);
        EQUALS(rig.server.world.Destroy(first), true);
        const uint64_t second = rig.MakeWithReusedIndex(first);
        EQUALS(second != 0 && second != first, true);

        Framework::Scripting::Builtins::Entity copy(handle.GetId());
        copy.SetIncarnation(handle.GetIncarnation());
        copy.SetPosition(Framework::Scripting::Builtins::Vector3(3.0f, 0.0f, 0.0f));
        EQUALS(rig.Position(second).x, 0.0f);
    });

    IT("does not destroy the label given its id once the one it named is gone", {
        EntityHandleWorld rig;
        const uint32_t labelType = Framework::Networking::Replication::EntityRegistry::Get().Register<Framework::Networking::Replication::Entities::TextLabelEntity>();
        const uint64_t first     = rig.server.Make(labelType);
        Framework::Scripting::Builtins::TextLabel label(first);
        EQUALS(rig.server.world.Destroy(first), true);
        const uint64_t second = rig.MakeWithReusedIndex(first, labelType);
        EQUALS(second != 0 && second != first, true);

        label.Destroy();
        EQUALS(rig.server.world.Exists(second), true);
        Framework::Scripting::Builtins::TextLabel(second).Destroy();
        EQUALS(rig.server.world.Exists(second), false);
    });
});
