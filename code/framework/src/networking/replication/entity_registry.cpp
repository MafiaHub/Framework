/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "entity_registry.h"

#include <logging/logger.h>

#include <cassert>

namespace Framework::Networking::Replication {
    EntityRegistry &EntityRegistry::Get() {
        static EntityRegistry instance;
        return instance;
    }

    uint32_t EntityRegistry::Register(Type type) {
        const uint32_t id   = TypeId(type.name);
        const auto existing = _types.find(id);
        // Re-registering the same name is benign (e.g. a second init); a different name on the same id
        // is a CRC32 collision that would silently shadow the first type — surface it loudly.
        if (existing != _types.end() && existing->second.name != type.name) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("EntityRegistry: CRC32 collision — '{}' and '{}' both hash to {}; rename one of the entity types", existing->second.name, type.name, id);
            assert(false && "EntityRegistry: CRC32 type-id collision between two distinct entity names");
            // release builds (assert compiled out): keep the first registration, don't shadow it.
            return id;
        }
        if (existing == _types.end()) {
            _order.push_back(id);
        }
        _types[id] = std::move(type);
        return id;
    }

    const EntityRegistry::Type *EntityRegistry::Find(uint32_t typeId) const {
        const auto it = _types.find(typeId);
        return it != _types.end() ? &it->second : nullptr;
    }

    void EntityRegistry::RegisterComponents(flecs::world &world) const {
        // In registration order, so both peers build the protocol the same way.
        for (const uint32_t id : _order) {
            const Type &type = _types.at(id);
            if (type.registerComponents) {
                type.registerComponents(world);
            }
        }
    }
} // namespace Framework::Networking::Replication
