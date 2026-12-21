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

#include <flecs.h>

#include <function2/function2.hpp>

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Framework::Networking::Replication {
    class World;

    // Asks the world for an entity whatever its registered type.
    struct AnyEntity {};

    // Local relationship (OfType, type) from a replicated entity to the entity standing for its
    // registered type (a child of fw::EntityTypes named after the type), so "every T" is a query.
    // Exclusive, not replicated: each peer adds it from EntityType.
    struct OfType {};

    // Entity types are asked for by id (they have a kTypeName, or are AnyEntity); any other type is
    // registered state, of which there is one per type, asked for without an id.
    template <typename T>
    concept EntityKind = std::is_same_v<T, AnyEntity> || requires { T::kTypeName; };

    // What a ForEach callback may return to end the walk early; one that returns nothing visits all.
    enum class Walk : uint8_t {
        Continue,
        Stop
    };

    namespace Detail {
        // The world's lock as the calling thread holds it. The flecs::world is one piece of state, so
        // there is one lock over it: readers share it, a writer has it alone. A thread that holds it
        // may take more handles (nested, on the same lock) as long as it does not ask to write while
        // it only reads, which aborts: a shared lock cannot be upgraded without deadlocking.
        class WorldHold final {
          public:
            WorldHold() = default;
            WorldHold(World *world, bool exclusive);
            WorldHold(WorldHold &&other) noexcept: _world(std::exchange(other._world, nullptr)) {}
            WorldHold &operator=(WorldHold &&other) noexcept {
                if (this != &other) {
                    Release();
                    _world = std::exchange(other._world, nullptr);
                }
                return *this;
            }
            WorldHold(const WorldHold &)            = delete;
            WorldHold &operator=(const WorldHold &) = delete;
            ~WorldHold() {
                Release();
            }

            explicit operator bool() const {
                return _world != nullptr;
            }

          private:
            void Release();
            World *_world = nullptr;
        };
    } // namespace Detail

    // A handle on a replicated entity: the flecs entity, with the world's lock held for as long as the
    // handle lives. Empty when the id does not resolve (or names an entity of another type). Keep it
    // in the scope that took it; what is kept across calls is the id. It belongs to the thread that
    // took it.
    //
    // A write must reach flecs's change detection to replicate: Set(), Modify(), or ensure() followed
    // by modified() on the entity.
    template <bool kWrite>
    class EntityHandle final {
      public:
        EntityHandle() = default;
        EntityHandle(EntityHandle &&) noexcept            = default;
        EntityHandle &operator=(EntityHandle &&) noexcept = default;

        explicit operator bool() const {
            return _entity.id() != 0;
        }
        // The entity's replicated id (its network id, see EntityId), 0 for an empty handle.
        EntityId Id() const {
            return IdOf(_entity);
        }
        uint32_t TypeId() const {
            const EntityType *type = _entity ? _entity.try_get<EntityType>() : nullptr;
            return type != nullptr ? type->id : 0;
        }
        // flecs entities are handles whose methods are all const: through a read handle, only read.
        flecs::entity Entity() const {
            return _entity;
        }
        const flecs::entity *operator->() const {
            return &_entity;
        }

        template <typename C>
        const C *Get() const {
            return _entity.try_get<C>();
        }
        template <typename C>
        bool Has() const {
            return _entity.has<C>();
        }
        template <typename C>
        void Set(C value)
            requires kWrite
        {
            _entity.set<C>(std::move(value));
        }
        // Edits C in place (added default-constructed if missing) and tells flecs it changed.
        template <typename C, typename Fn>
        void Modify(Fn &&fn)
            requires kWrite
        {
            fn(_entity.ensure<C>());
            _entity.modified<C>();
        }
        template <typename C>
        void Add()
            requires kWrite
        {
            _entity.add<C>();
        }
        template <typename C>
        void Remove()
            requires kWrite
        {
            _entity.remove<C>();
        }

        // Lets go now rather than at the end of the scope; the handle is empty afterwards.
        void Reset() {
            _entity = flecs::entity();
            _hold   = Detail::WorldHold();
        }

      private:
        friend class World;
        EntityHandle(flecs::entity entity, Detail::WorldHold &&hold): _entity(entity), _hold(std::move(hold)) {}

        flecs::entity _entity;
        Detail::WorldHold _hold;
    };

    // A handle on registered state: the object, with the world's lock held.
    template <bool kWrite, typename T>
    class StateHandle final {
      public:
        using Pointer = std::conditional_t<kWrite, T *, const T *>;

        StateHandle() = default;
        StateHandle(StateHandle &&) noexcept            = default;
        StateHandle &operator=(StateHandle &&) noexcept = default;

        explicit operator bool() const {
            return _object != nullptr;
        }
        Pointer operator->() const {
            return _object;
        }
        std::remove_pointer_t<Pointer> &operator*() const {
            return *_object;
        }
        void Reset() {
            _object = nullptr;
            _hold   = Detail::WorldHold();
        }

      private:
        friend class World;
        StateHandle(Pointer object, Detail::WorldHold &&hold): _object(object), _hold(std::move(hold)) {}

        Pointer _object = nullptr;
        Detail::WorldHold _hold;
    };

    namespace Detail {
        template <bool kWrite, typename T>
        struct HandleOf {
            using Type = StateHandle<kWrite, T>;
        };
        template <bool kWrite, EntityKind T>
        struct HandleOf<kWrite, T> {
            using Type = EntityHandle<kWrite>;
        };
    } // namespace Detail

    // Ref<Vehicle> and Ref<AnyEntity> are entity handles; Ref<MyState> a state handle.
    template <typename T>
    using Ref = typename Detail::HandleOf<true, T>::Type;
    template <typename T>
    using ConstRef = typename Detail::HandleOf<false, T>::Type;

    // The replicated world, and how every thread reaches it. It wraps the flecs::world the
    // ReplicationManager owns with one reader-writer lock: the tick thread holds it for writing
    // while it runs the world (ReplicationManager::Update), and any other thread (packets, scripts)
    // takes handles, which hold it, to read or change entities and registered mod state.
    //
    // A thread may take further handles while it holds some (nested), so several entities are
    // taken one after the other with no lock-order rules. What it may not do is ask to write while
    // it holds only a read: that logs and aborts.
    //
    // On a client there is one thread and the lock costs nothing; ClientEntities reads the world
    // directly.
    class World final {
      public:
        World(flecs::world &world, bool isServer);
        ~World();
        World(const World &)            = delete;
        World &operator=(const World &) = delete;

        // --- Entities ---
        template <EntityKind T = AnyEntity>
        ConstRef<T> Read(EntityId id) {
            Detail::WorldHold hold(this, false);
            const flecs::entity entity = Resolve<T>(id);
            return entity ? ConstRef<T>(entity, std::move(hold)) : ConstRef<T>();
        }
        template <EntityKind T = AnyEntity>
        Ref<T> Write(EntityId id) {
            Detail::WorldHold hold(this, true);
            const flecs::entity entity = Resolve<T>(id);
            return entity ? Ref<T>(entity, std::move(hold)) : Ref<T>();
        }
        // Several at once: one id per entity type in order, none for state types.
        template <typename A, typename B, typename... Rest, typename... Ids>
        std::tuple<ConstRef<A>, ConstRef<B>, ConstRef<Rest>...> Read(Ids... ids) {
            static_assert(sizeof...(Ids) == kEntityCount<A, B, Rest...>, "World::Read: one id per entity type");
            const EntityId list[] = {static_cast<EntityId>(ids)..., 0};
            size_t next           = 0;
            return std::tuple<ConstRef<A>, ConstRef<B>, ConstRef<Rest>...> {TakeNext<false, A>(list, next), TakeNext<false, B>(list, next), TakeNext<false, Rest>(list, next)...};
        }
        template <typename A, typename B, typename... Rest, typename... Ids>
        std::tuple<Ref<A>, Ref<B>, Ref<Rest>...> Write(Ids... ids) {
            static_assert(sizeof...(Ids) == kEntityCount<A, B, Rest...>, "World::Write: one id per entity type");
            const EntityId list[] = {static_cast<EntityId>(ids)..., 0};
            size_t next           = 0;
            return std::tuple<Ref<A>, Ref<B>, Ref<Rest>...> {TakeNext<true, A>(list, next), TakeNext<true, B>(list, next), TakeNext<true, Rest>(list, next)...};
        }

        // Visits every T (every entity, for AnyEntity) with the world held for writing. The callback
        // takes a Ref<T> & and returns nothing, or a Walk to stop before the rest.
        template <EntityKind T, typename Fn>
        void ForEach(Fn &&fn) {
            Detail::WorldHold hold(this, true);
            for (const EntityId id : IdsOfType(TypeIdFor<T>())) {
                if (Ref<T> entity = Write<T>(id)) {
                    if (Visit(fn, entity) == Walk::Stop) {
                        return;
                    }
                }
            }
        }
        template <EntityKind T, typename Fn>
        void ForEachRead(Fn &&fn) {
            Detail::WorldHold hold(this, false);
            for (const EntityId id : IdsOfType(TypeIdFor<T>())) {
                if (ConstRef<T> entity = Read<T>(id)) {
                    if (Visit(fn, entity) == Walk::Stop) {
                        return;
                    }
                }
            }
        }

        // Server: creates a replicated entity of type T and returns it held. Empty if the type is not
        // registered, or on a client.
        template <EntityKind T>
            requires(!std::is_same_v<T, AnyEntity>)
        Ref<T> Create() {
            return Create(EntityTypeId<T>());
        }
        Ref<AnyEntity> Create(uint32_t typeId);

        // Server: destroys the entity (it despawns on the clients). False if the id did not resolve.
        bool Destroy(EntityId id);

        bool Exists(EntityId id);
        // The flecs id, generation included, of the entity an id names now, or 0 when it names none.
        // A second check on top of the id's own generation (see EntityId): a handle that keeps it
        // also tells its entity from any other by the flecs id.
        flecs::entity_t Incarnation(EntityId id);
        // The registered type id of the entity an id names, 0 when it names none.
        uint32_t TypeIdOf(EntityId id);
        template <EntityKind T>
        bool Is(EntityId id) {
            if constexpr (std::is_same_v<T, AnyEntity>) {
                return Exists(id);
            }
            else {
                return TypeIdOf(id) == EntityTypeId<T>();
            }
        }
        template <EntityKind T>
        std::vector<EntityId> IdsOf() {
            Detail::WorldHold hold(this, false);
            return IdsOfType(TypeIdFor<T>());
        }
        // How many T there are (every entity, for AnyEntity).
        template <EntityKind T>
        size_t Count() {
            Detail::WorldHold hold(this, false);
            return CountOfType(TypeIdFor<T>());
        }

        // --- Registered state: one object per type, kept for the world's life ---
        template <typename T>
            requires(!EntityKind<T>)
        void RegisterState(std::unique_ptr<T> state) {
            Detail::WorldHold hold(this, true);
            std::unique_ptr<void, void (*)(void *)> owned(state.release(), [](void *object) {
                delete static_cast<T *>(object);
            });
            _states.insert_or_assign(StateKey<T>(), std::move(owned));
        }
        template <typename T, typename... Args>
        void EmplaceState(Args &&...args) {
            RegisterState(std::make_unique<T>(std::forward<Args>(args)...));
        }
        template <typename T>
            requires(!EntityKind<T>)
        ConstRef<T> Read() {
            Detail::WorldHold hold(this, false);
            const T *state = FindState<T>();
            return state ? ConstRef<T>(state, std::move(hold)) : ConstRef<T>();
        }
        template <typename T>
            requires(!EntityKind<T>)
        Ref<T> Write() {
            Detail::WorldHold hold(this, true);
            T *state = FindState<T>();
            return state ? Ref<T>(state, std::move(hold)) : Ref<T>();
        }

        // --- The flecs world itself ---
        // For what the handles do not cover (queries, observers, singletons): fn runs with the world
        // held for writing, and is handed it.
        template <typename Fn>
        decltype(auto) WithFlecs(Fn &&fn) {
            Detail::WorldHold hold(this, true);
            return fn(_flecs);
        }
        // The world unguarded: only for a thread that already holds a handle, or for a client.
        flecs::world &Flecs() {
            return _flecs;
        }

        // The local flecs entity a replicated id names (on a client, the copy of that server entity),
        // or an empty entity. For a caller that holds the world.
        flecs::entity Find(EntityId id) const;

        // The entity standing for a registered type (the target of OfType), or an empty entity when
        // no entity of it has been seen. For a caller that holds the world.
        flecs::entity TypeEntity(uint32_t typeId) const;
        // Visits the live (not despawning) replicated entities, of one registered type or of all (0),
        // in no particular order, with cached queries. For a caller that holds the world; fn must not
        // add or remove components (snapshot the ids first for that).
        void EachEntity(uint32_t typeId, const fu2::function<void(flecs::entity) const> &fn) const;
        // Visits every live avatar. Same rules as EachEntity.
        void EachAvatar(const fu2::function<void(flecs::entity, const Avatar &) const> &fn) const;

        // --- Threads ---
        // Whether the calling thread holds this world.
        bool HeldByThisThread() const;
        // Logs and aborts if the calling thread holds any world: for what must not run inside a handle.
        static void RequireNoneHeld(const char *what);
        // Runs fn once the calling thread holds no world: at once, or when it lets go of its last handle.
        static void WhenNoneHeld(fu2::unique_function<void()> fn);
        // Runs what the calling thread put off (nothing, if it still holds a world).
        static void Settle();
        // While held back, the calling thread runs nothing it put off, not even when it lets go of its last
        // handle: for a thread that lets the world go before it is ready for what waited, which runs at the
        // first Settle() or released handle after it stops holding back.
        static void HoldBackDeferred(bool hold);

        // For the calling thread: `waited` is called, with how long, each time the thread had to wait for a
        // world before it held it (a handle asked for while another thread kept the world). With the world
        // held, so it reaches for no handle. Empty to stop.
        static void SetOnWaited(fu2::unique_function<void(std::chrono::steady_clock::duration)> waited);

        // Whether a thread is at the gate now, on its way to the world: while the caller holds the world,
        // a thread that waits for it and gets it before the caller can have it again. For tests.
        bool AwaitedByAnotherThread();

        // Fired on the server with the new entity's id, after its type's Init, while the creator still
        // holds it; and with the id when an entity is destroyed.
        void SetOnEntityCreated(fu2::function<void(EntityId) const> callback) {
            _onEntityCreated = std::move(callback);
        }
        void SetOnEntityDestroyed(fu2::function<void(EntityId) const> callback) {
            _onEntityDestroyed = std::move(callback);
        }

      private:
        friend class Detail::WorldHold;
        friend class ReplicationManager;

        template <typename... Ts>
        static constexpr size_t kEntityCount = (size_t {0} + ... + (EntityKind<Ts> ? 1 : 0));

        template <typename Fn, typename Handle>
        static Walk Visit(Fn &fn, Handle &entity) {
            if constexpr (std::is_void_v<std::invoke_result_t<Fn &, Handle &>>) {
                fn(entity);
                return Walk::Continue;
            }
            else {
                return fn(entity);
            }
        }

        template <bool kWrite, typename T>
        auto TakeNext(const EntityId *ids, size_t &next) {
            if constexpr (EntityKind<T>) {
                const EntityId id = ids[next++];
                if constexpr (kWrite) {
                    return Write<T>(id);
                }
                else {
                    return Read<T>(id);
                }
            }
            else {
                if constexpr (kWrite) {
                    return Write<T>();
                }
                else {
                    return Read<T>();
                }
            }
        }

        template <EntityKind T>
        static constexpr uint32_t TypeIdFor() {
            if constexpr (std::is_same_v<T, AnyEntity>) {
                return 0;
            }
            else {
                return EntityTypeId<T>();
            }
        }

        template <EntityKind T>
        flecs::entity Resolve(EntityId id) const {
            const flecs::entity entity = Find(id);
            if (!entity) {
                return flecs::entity();
            }
            if constexpr (!std::is_same_v<T, AnyEntity>) {
                if (!IsEntityOfType<T>(entity)) {
                    return flecs::entity();
                }
            }
            return entity;
        }

        // Ascending; every replicated entity for 0.
        std::vector<EntityId> IdsOfType(uint32_t typeId) const;
        size_t CountOfType(uint32_t typeId) const;
        // The type entity, made on first use. Needs the world held for writing.
        flecs::entity EnsureTypeEntity(uint32_t typeId);

        template <typename T>
        static const void *StateKey() {
            static const char key = 0;
            return &key;
        }
        template <typename T>
        T *FindState() const {
            const auto it = _states.find(StateKey<T>());
            return it != _states.end() ? static_cast<T *>(it->second.get()) : nullptr;
        }

        void Lock(bool exclusive);
        void Unlock();

        flecs::world &_flecs;
        bool _isServer;
        // Every thread passes the gate to take the mutex, and keeps the gate while it waits for it. The tick
        // holds the mutex for its whole pass and is back for it within microseconds: std::shared_mutex alone
        // gives it straight back (libc++ past every waiter, glibc past waiting writers), and a packet handler
        // then waits for seconds. With the gate, the thread that waits for the mutex is the next to have it,
        // and whoever let go queues at the gate. Between several threads at the gate the order is
        // std::mutex's, which promises none: one of two waiters can be served a tick later than the other.
        std::mutex _gate;
        std::shared_mutex _mutex;
        std::unordered_map<const void *, std::unique_ptr<void, void (*)(void *)>> _states;
        flecs::entity _typesRoot;
        // Live replicated entities: all of them, those of one type ($type), and avatars.
        flecs::query<const EntityType> _entities;
        flecs::query<const EntityType> _entitiesOfType;
        flecs::query<const Avatar> _avatars;
        // Captures this; taken down with it, before the flecs world (and its last entities) go.
        flecs::observer _typeObserver;
        // flecs iterators allocate from the world's stack allocator, which is not thread safe, and
        // readers hold the world only shared: one query iterates at a time.
        mutable std::mutex _queryMutex;
        fu2::function<void(EntityId) const> _onEntityCreated;
        fu2::function<void(EntityId) const> _onEntityDestroyed;
    };
} // namespace Framework::Networking::Replication
