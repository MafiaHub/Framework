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
    using namespace Framework::Networking::Replication;
    using namespace EntityRegistryTest;

    IT("keeps type ids stable on the wire", {
        static_assert(EntityTypeId<Entities::TextLabelEntity>() == 0x1803d2b3u, "Framework::TextLabel wire id changed");
        static_assert(EntityTypeId<ClientWalker>() == EntityTypeId<Walker>());
        EQUALS(EntityRegistry::TypeId(Entities::TextLabelEntity::kTypeName), 0x1803d2b3u);
        EQUALS(EntityRegistry::TypeId(std::string(Entities::TextLabelEntity::kTypeName)), 0x1803d2b3u);
    });

    IT("gives a type the id of its name, and a subclass its parent's", {
        const uint32_t walker = EntityRegistry::Get().Register<Walker>();
        EQUALS(EntityTypeId<Walker>(), walker);
        EQUALS(EntityTypeId<ClientWalker>(), walker);
        NEQUALS(EntityTypeId<Prop>(), walker);
        EQUALS(EntityRegistry::Get().Has(walker), true);
        EQUALS(EntityRegistry::Get().Has(0x12345678u), false);
    });

    IT("keeps what a type brings, and one registration per name", {
        const uint32_t walker = EntityRegistry::Get().Register<Walker>();
        const uint32_t prop   = EntityRegistry::Get().Register<Prop>();
        // Again: benign, and still one type.
        EQUALS(EntityRegistry::Get().Register<Walker>(), walker);

        const EntityRegistry::Type *walkerType = EntityRegistry::Get().Find(walker);
        const EntityRegistry::Type *propType   = EntityRegistry::Get().Find(prop);
        NEQUALS(walkerType, nullptr);
        NEQUALS(propType, nullptr);
        STREQUALS(walkerType->name.c_str(), Walker::kTypeName);
        EQUALS(static_cast<bool>(walkerType->registerComponents), true);
        EQUALS(static_cast<bool>(walkerType->init), true);
        EQUALS(static_cast<bool>(propType->registerComponents), false);
        EQUALS(static_cast<bool>(propType->init), false);

        flecs::world world;
        const int before = Walker::componentRegistrations;
        EntityRegistry::Get().RegisterComponents(world);
        EQUALS(Walker::componentRegistrations, before + 1);
    });

    IT("creates an entity of a type with what its Init gives it, and resolves typed lookups by type id", {
        EntityRegistry::Get().Register<Walker>();
        EntityRegistry::Get().Register<Prop>();
        TestWorld::Server server;
        World &world = server.world;

        const uint64_t walker = server.Make<Walker>();
        const uint64_t prop   = server.Make<Prop>();
        NEQUALS(walker, uint64_t {0});
        NEQUALS(prop, uint64_t {0});
        EQUALS(world.TypeIdOf(walker), EntityTypeId<Walker>());
        EQUALS(world.TypeIdOf(prop), EntityTypeId<Prop>());
        EQUALS(static_cast<bool>(world.Read<Walker>(walker)), true);
        EQUALS(static_cast<bool>(world.Read<Prop>(walker)), false);
        EQUALS(world.Read<Walker>(walker).Get<Speed>()->value, 1.5f);
        EQUALS(world.Read<Prop>(prop).Has<Speed>(), false);
        EQUALS(IsEntityOfType<Walker>(server.Entity(walker)), true);
        EQUALS(IsEntityOfType<Prop>(server.Entity(walker)), false);

        int walkers = 0;
        world.ForEach<Walker>([&walkers](Ref<Walker> &) {
            ++walkers;
        });
        EQUALS(walkers, 1);
    });
})
