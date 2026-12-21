/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "world.h"

#include "state_bag.h"

#include <logging/logger.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <limits>
#include <vector>

namespace Framework::Networking::Replication {

    namespace {
        struct Held {
            const World *world = nullptr;
            uint32_t depth     = 0;
            bool exclusive     = false;
        };
        // The worlds this thread holds: one, two in a test that runs a server and a client.
        thread_local std::vector<Held> t_held;
        // What this thread put off until it holds nothing (World::WhenNoneHeld), oldest first.
        thread_local std::deque<fu2::unique_function<void()>> t_deferred;
        thread_local bool t_draining = false;
        thread_local bool t_heldBack = false;
        thread_local fu2::unique_function<void(std::chrono::steady_clock::duration)> t_waited;

        Held *FindHeld(const World *world) {
            for (Held &held : t_held) {
                if (held.world == world) {
                    return &held;
                }
            }
            return nullptr;
        }

        [[noreturn]] void Die(const char *message) {
            const auto logger = Logging::GetLogger(FRAMEWORK_INNER_NETWORKING);
            logger->critical("World: {}", message);
            logger->flush();
            std::abort();
        }
    } // namespace

    namespace Detail {
        WorldHold::WorldHold(World *world, bool exclusive): _world(world) {
            _world->Lock(exclusive);
        }

        void WorldHold::Release() {
            if (_world != nullptr) {
                std::exchange(_world, nullptr)->Unlock();
            }
        }
    } // namespace Detail

    World::World(flecs::world &world, bool isServer): _flecs(world), _isServer(isServer) {
        _flecs.component<OfType>().add(flecs::Exclusive);
        _typesRoot = _flecs.entity("fw::EntityTypes");
        _entities       = _flecs.query_builder<const EntityType>("fw::World::Entities").with<OfType>(flecs::Wildcard).without<MafiaNet::ecs::Despawning>().cached().build();
        _entitiesOfType = _flecs.query_builder<const EntityType>("fw::World::EntitiesOfType").with<OfType>("$type").without<MafiaNet::ecs::Despawning>().cached().build();
        _avatars        = _flecs.query_builder<const Avatar>("fw::World::Avatars").with<EntityType>().without<MafiaNet::ecs::Despawning>().cached().build();

        if (_isServer) {
            _typeObserver = _flecs.observer<const EntityType>("fw::World::Destroyed").event(flecs::OnRemove).each([this](flecs::entity entity, const EntityType &) {
                // The game hears of it once the world is let go of: its handler may create or destroy
                // entities, which an observer must not do while flecs holds the tables locked.
                const EntityId id = IdOf(entity);
                if (id != 0 && _onEntityDestroyed) {
                    WhenNoneHeld([this, id] {
                        if (_onEntityDestroyed) {
                            _onEntityDestroyed(id);
                        }
                    });
                }
            });
        }
        else {
            // The type arrives with the spawn; the relationship that makes it queryable is local.
            _typeObserver = _flecs.observer<const EntityType>("fw::World::RemoteTyped").event(flecs::OnSet).each([this](flecs::entity entity, const EntityType &type) {
                if (const flecs::entity typeEntity = EnsureTypeEntity(type.id)) {
                    entity.add<OfType>(typeEntity);
                }
            });
        }
    }

    World::~World() {
        if (_typeObserver) {
            _typeObserver.destruct();
        }
    }

    void World::Lock(bool exclusive) {
        if (Held *held = FindHeld(this)) {
            if (exclusive && !held->exclusive) {
                Die("a write handle was asked for while this thread holds the world only for reading; take the write handle first");
            }
            ++held->depth;
            return;
        }
        // The clock is read only by a thread that has to wait.
        std::chrono::steady_clock::time_point asked {};
        const auto waits = [&asked] {
            if (asked == std::chrono::steady_clock::time_point {}) {
                asked = std::chrono::steady_clock::now();
            }
        };
        {
            std::unique_lock gate(_gate, std::try_to_lock);
            if (!gate.owns_lock()) {
                waits();
                gate.lock();
            }
            if (exclusive) {
                if (!_mutex.try_lock()) {
                    waits();
                    _mutex.lock();
                }
            }
            else if (!_mutex.try_lock_shared()) {
                waits();
                _mutex.lock_shared();
            }
        }
        t_held.push_back(Held {this, 1, exclusive});
        if (asked != std::chrono::steady_clock::time_point {} && t_waited) {
            t_waited(std::chrono::steady_clock::now() - asked);
        }
    }

    void World::Unlock() {
        Held *held = FindHeld(this);
        if (held == nullptr) {
            Die("a handle was released on a thread that does not hold its world");
        }
        if (--held->depth != 0) {
            return;
        }
        const bool exclusive = held->exclusive;
        *held                = t_held.back();
        t_held.pop_back();
        if (exclusive) {
            _mutex.unlock();
        }
        else {
            _mutex.unlock_shared();
        }
        if (t_held.empty()) {
            Settle();
        }
    }

    bool World::AwaitedByAnotherThread() {
        if (_gate.try_lock()) {
            _gate.unlock();
            return false;
        }
        return true;
    }

    bool World::HeldByThisThread() const {
        return FindHeld(this) != nullptr;
    }

    void World::RequireNoneHeld(const char *what) {
        if (t_held.empty()) {
            return;
        }
        const auto logger = Logging::GetLogger(FRAMEWORK_INNER_NETWORKING);
        logger->critical("World: {} while this thread holds the world", what);
        logger->flush();
        std::abort();
    }

    void World::WhenNoneHeld(fu2::unique_function<void()> fn) {
        if (t_held.empty() && !t_draining && !t_heldBack) {
            fn();
            return;
        }
        t_deferred.push_back(std::move(fn));
    }

    void World::Settle() {
        if (!t_held.empty() || t_draining || t_heldBack) {
            return;
        }
        t_draining = true;
        while (!t_deferred.empty()) {
            auto fn = std::move(t_deferred.front());
            t_deferred.pop_front();
            try {
                t_draining = false;
                fn();
                t_draining = true;
            }
            catch (const std::exception &e) {
                t_draining = true;
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("World: deferred work threw: {}", e.what());
            }
            if (!t_held.empty()) {
                // The callback left something held: the rest waits for that to go.
                break;
            }
        }
        t_draining = false;
    }

    void World::HoldBackDeferred(bool hold) {
        t_heldBack = hold;
    }

    void World::SetOnWaited(fu2::unique_function<void(std::chrono::steady_clock::duration)> waited) {
        t_waited = std::move(waited);
    }

    flecs::entity World::Find(EntityId id) const {
        if (id == 0) {
            return flecs::entity();
        }
        const flecs::entity_t found = MafiaNet::ecs::FindByNetworkId(_flecs, MafiaNet::ecs::NetworkId {id});
        if (found == 0 || !ecs_is_alive(_flecs.c_ptr(), found)) {
            return flecs::entity();
        }
        const flecs::entity entity(_flecs, found);
        return entity.has<EntityType>() && !entity.has<MafiaNet::ecs::Despawning>() ? entity : flecs::entity();
    }

    Ref<AnyEntity> World::Create(uint32_t typeId) {
        const EntityRegistry::Type *type = EntityRegistry::Get().Find(typeId);
        if (!_isServer || type == nullptr) {
            return {};
        }
        Detail::WorldHold hold(this, true);
        flecs::entity entity = _flecs.entity();
        entity.set<EntityType>({typeId});
        entity.set<Transform>({});
        entity.set<Ownership>({});
        entity.set<Streaming>({});
        entity.add<StateBag>();
        entity.add<OfType>(EnsureTypeEntity(typeId));
        if (type->init) {
            type->init(entity);
        }
        entity.add<MafiaNet::ecs::Replicated>();
        // The id replication just reserved, on the entity at once rather than at the next pass, so
        // that IdOf still finds it while the entity is destroyed.
        if (const EntityId id = IdOf(entity)) {
            entity.set<MafiaNet::ecs::NetworkId>({id});
        }

        if (_onEntityCreated) {
            try {
                _onEntityCreated(IdOf(entity));
            }
            catch (...) {
                entity.destruct();
                throw;
            }
        }
        return Ref<AnyEntity>(entity, std::move(hold));
    }

    bool World::Destroy(EntityId id) {
        Detail::WorldHold hold(this, true);
        const flecs::entity entity = Find(id);
        if (!entity || !_isServer) {
            return false;
        }
        entity.destruct();
        return true;
    }

    bool World::Exists(EntityId id) {
        Detail::WorldHold hold(this, false);
        return Find(id).id() != 0;
    }

    flecs::entity_t World::Incarnation(EntityId id) {
        Detail::WorldHold hold(this, false);
        return Find(id).id();
    }

    uint32_t World::TypeIdOf(EntityId id) {
        Detail::WorldHold hold(this, false);
        const flecs::entity entity = Find(id);
        const EntityType *type     = entity ? entity.try_get<EntityType>() : nullptr;
        return type != nullptr ? type->id : 0;
    }

    flecs::entity World::TypeEntity(uint32_t typeId) const {
        const EntityRegistry::Type *type = EntityRegistry::Get().Find(typeId);
        if (type == nullptr) {
            return flecs::entity();
        }
        const flecs::entity_t found = ecs_lookup_child(_flecs.c_ptr(), _typesRoot.id(), type->name.c_str());
        return found != 0 ? flecs::entity(_flecs, found) : flecs::entity();
    }

    flecs::entity World::EnsureTypeEntity(uint32_t typeId) {
        if (const flecs::entity found = TypeEntity(typeId)) {
            return found;
        }
        const EntityRegistry::Type *type = EntityRegistry::Get().Find(typeId);
        if (type == nullptr) {
            return flecs::entity();
        }
        flecs::entity typeEntity = _flecs.entity().child_of(_typesRoot);
        ecs_set_name(_flecs.c_ptr(), typeEntity.id(), type->name.c_str());
        return typeEntity;
    }

    void World::EachEntity(uint32_t typeId, const fu2::function<void(flecs::entity) const> &fn) const {
        std::vector<flecs::entity> entities;
        {
            std::lock_guard lock(_queryMutex);
            const auto collect = [&entities](flecs::entity entity, const EntityType &) {
                entities.push_back(entity);
            };
            if (typeId == 0) {
                _entities.each(collect);
            }
            else if (const flecs::entity typeEntity = TypeEntity(typeId)) {
                _entitiesOfType.set_var("type", typeEntity).each(collect);
            }
        }
        for (const flecs::entity entity : entities) {
            fn(entity);
        }
    }

    void World::EachAvatar(const fu2::function<void(flecs::entity, const Avatar &) const> &fn) const {
        std::vector<std::pair<flecs::entity, Avatar>> avatars;
        {
            std::lock_guard lock(_queryMutex);
            _avatars.each([&avatars](flecs::entity entity, const Avatar &avatar) {
                avatars.emplace_back(entity, avatar);
            });
        }
        for (const auto &[entity, avatar] : avatars) {
            fn(entity, avatar);
        }
    }

    std::vector<EntityId> World::IdsOfType(uint32_t typeId) const {
        std::vector<EntityId> ids;
        EachEntity(typeId, [&ids](flecs::entity entity) {
            ids.push_back(IdOf(entity));
        });
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    size_t World::CountOfType(uint32_t typeId) const {
        std::lock_guard lock(_queryMutex);
        if (typeId == 0) {
            return static_cast<size_t>(_entities.count());
        }
        const flecs::entity typeEntity = TypeEntity(typeId);
        return typeEntity ? static_cast<size_t>(_entitiesOfType.set_var("type", typeEntity).count()) : 0;
    }
} // namespace Framework::Networking::Replication
