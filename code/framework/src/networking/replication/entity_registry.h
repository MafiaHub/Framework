/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "components.h"

#include <utils/hashing.h>

#include <flecs.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Framework::Networking::Replication {
    template <typename T>
    concept HasRegisterComponents = requires(flecs::world &world) { T::RegisterComponents(world); };
    template <typename T>
    concept HasInit = requires(flecs::entity entity) { T::Init(entity); };

    // Process-wide registry of entity types. A type is a name (its wire id is the CRC32 of it), the
    // components it brings to the protocol, and what a new entity of it starts with on the server.
    // A client learns an entity's type from its EntityType component. Both peers must register the
    // same set, so keep the list in shared code; register every type at startup, before the
    // ReplicationManager starts (the protocol is frozen from then on).
    class EntityRegistry final {
      public:
        struct Type {
            std::string name;
            // Both peers: registers the type's components with their traits. May be empty.
            std::function<void(flecs::world &)> registerComponents;
            // Server: adds the type's components to a new entity. May be empty.
            std::function<void(flecs::entity)> init;
        };

        static EntityRegistry &Get();

        // Registers a type and returns its id. Logs if two distinct names collide on the same CRC32.
        uint32_t Register(Type type);

        // T has a kTypeName, and optionally static RegisterComponents(flecs::world &) and
        // Init(flecs::entity).
        template <typename T>
        uint32_t Register() {
            Type type;
            type.name = T::kTypeName;
            if constexpr (HasRegisterComponents<T>) {
                type.registerComponents = [](flecs::world &world) {
                    T::RegisterComponents(world);
                };
            }
            if constexpr (HasInit<T>) {
                type.init = [](flecs::entity entity) {
                    T::Init(entity);
                };
            }
            return Register(std::move(type));
        }

        const Type *Find(uint32_t typeId) const;
        bool Has(uint32_t typeId) const {
            return Find(typeId) != nullptr;
        }

        // Registers every type's components with `world`.
        void RegisterComponents(flecs::world &world) const;

        // The wire id of a type name: CRC32 of the bytes.
        static constexpr uint32_t TypeId(std::string_view name) {
            return Utils::Hashing::CalculateCRC32(name);
        }

      private:
        std::unordered_map<uint32_t, Type> _types;
        std::vector<uint32_t> _order;
    };

    // T's wire id, folded at compile time from T::kTypeName.
    template <typename T>
    constexpr uint32_t EntityTypeId() {
        return EntityRegistry::TypeId(std::string_view(T::kTypeName));
    }

    // Whether `entity` is of the registered type T.
    template <typename T>
    bool IsEntityOfType(flecs::entity entity) {
        const EntityType *type = entity.try_get<EntityType>();
        return type != nullptr && type->id == EntityTypeId<T>();
    }
} // namespace Framework::Networking::Replication
