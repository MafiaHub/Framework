/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "networking/replication/entities/text_label_entity.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"

#include <flecs.h>

#include <string>

namespace EntityRegistryTest {
    struct Speed {
        float value = 0.0f;
    };
    struct Walker {
        static constexpr const char *kTypeName = "Test::EntityRegistry::Walker";
        static inline int componentRegistrations = 0;
        static void RegisterComponents(flecs::world &world) {
            ++componentRegistrations;
            world.component<Speed>();
        }
        static void Init(flecs::entity entity) {
            entity.set<Speed>({1.5f});
        }
    };
    // Inherits Walker's kTypeName, as a game's client-side type does.
    struct ClientWalker final: Walker {};
    // A name and nothing else.
    struct Prop final {
        static constexpr const char *kTypeName = "Test::EntityRegistry::Prop";
    };
} // namespace EntityRegistryTest

MODULE(entity_registry, {
    IT("keeps type ids stable on the wire", {
        static_assert(Framework::Networking::Replication::EntityTypeId<Framework::Networking::Replication::Entities::TextLabelEntity>() == 0x1803d2b3u, "Framework::TextLabel wire id changed");
        static_assert(Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::ClientWalker>() == Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::Walker>());
        EQUALS(Framework::Networking::Replication::EntityRegistry::TypeId(Framework::Networking::Replication::Entities::TextLabelEntity::kTypeName), 0x1803d2b3u);
        EQUALS(Framework::Networking::Replication::EntityRegistry::TypeId(std::string(Framework::Networking::Replication::Entities::TextLabelEntity::kTypeName)), 0x1803d2b3u);
    });

    IT("gives a type the id of its name, and a subclass its parent's", {
        const uint32_t walker = Framework::Networking::Replication::EntityRegistry::Get().Register<EntityRegistryTest::Walker>();
        EQUALS(Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::Walker>(), walker);
        EQUALS(Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::ClientWalker>(), walker);
        NEQUALS(Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::Prop>(), walker);
        EQUALS(Framework::Networking::Replication::EntityRegistry::Get().Has(walker), true);
        EQUALS(Framework::Networking::Replication::EntityRegistry::Get().Has(0x12345678u), false);
    });

    IT("keeps what a type brings, and one registration per name", {
        const uint32_t walker = Framework::Networking::Replication::EntityRegistry::Get().Register<EntityRegistryTest::Walker>();
        const uint32_t prop   = Framework::Networking::Replication::EntityRegistry::Get().Register<EntityRegistryTest::Prop>();
        // Again: benign, and still one type.
        EQUALS(Framework::Networking::Replication::EntityRegistry::Get().Register<EntityRegistryTest::Walker>(), walker);

        const Framework::Networking::Replication::EntityRegistry::Type *walkerType = Framework::Networking::Replication::EntityRegistry::Get().Find(walker);
        const Framework::Networking::Replication::EntityRegistry::Type *propType   = Framework::Networking::Replication::EntityRegistry::Get().Find(prop);
        NEQUALS(walkerType, nullptr);
        NEQUALS(propType, nullptr);
        STREQUALS(walkerType->name.c_str(), EntityRegistryTest::Walker::kTypeName);
        EQUALS(static_cast<bool>(walkerType->registerComponents), true);
        EQUALS(static_cast<bool>(walkerType->init), true);
        EQUALS(static_cast<bool>(propType->registerComponents), false);
        EQUALS(static_cast<bool>(propType->init), false);

        flecs::world world;
        const int before = EntityRegistryTest::Walker::componentRegistrations;
        Framework::Networking::Replication::EntityRegistry::Get().RegisterComponents(world);
        EQUALS(EntityRegistryTest::Walker::componentRegistrations, before + 1);
    });

    IT("creates an entity of a type with what its Init gives it, and resolves typed lookups by type id", {
        Framework::Networking::Replication::EntityRegistry::Get().Register<EntityRegistryTest::Walker>();
        Framework::Networking::Replication::EntityRegistry::Get().Register<EntityRegistryTest::Prop>();
        TestWorld::Server server;
        Framework::Networking::Replication::World &world = server.world;

        const uint64_t walker = server.Make<EntityRegistryTest::Walker>();
        const uint64_t prop   = server.Make<EntityRegistryTest::Prop>();
        NEQUALS(walker, uint64_t {0});
        NEQUALS(prop, uint64_t {0});
        EQUALS(world.TypeIdOf(walker), Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::Walker>());
        EQUALS(world.TypeIdOf(prop), Framework::Networking::Replication::EntityTypeId<EntityRegistryTest::Prop>());
        EQUALS(static_cast<bool>(world.Read<EntityRegistryTest::Walker>(walker)), true);
        EQUALS(static_cast<bool>(world.Read<EntityRegistryTest::Prop>(walker)), false);
        EQUALS(world.Read<EntityRegistryTest::Walker>(walker).Get<EntityRegistryTest::Speed>()->value, 1.5f);
        EQUALS(world.Read<EntityRegistryTest::Prop>(prop).Has<EntityRegistryTest::Speed>(), false);
        EQUALS(Framework::Networking::Replication::IsEntityOfType<EntityRegistryTest::Walker>(server.Entity(walker)), true);
        EQUALS(Framework::Networking::Replication::IsEntityOfType<EntityRegistryTest::Prop>(server.Entity(walker)), false);

        int walkers = 0;
        world.ForEach<EntityRegistryTest::Walker>([&walkers](Framework::Networking::Replication::Ref<EntityRegistryTest::Walker> &) {
            ++walkers;
        });
        EQUALS(walkers, 1);
    });
})
