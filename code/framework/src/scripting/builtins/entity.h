/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "quaternion.h"
#include "vector3.h"

#include "../class_cache.h"

#include <core_modules.h>
#include <networking/replication/components.h>
#include <networking/replication/replication_manager.h>
#include <networking/replication/world.h>

#include <v8.h>
#include <v8pp/class.hpp>
#include <v8pp/convert.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace Framework::Scripting::Builtins {
    // Base scripting handle for a replicated entity, reusable across mods. Wraps the entity's
    // replicated id (Networking::Replication::EntityId, MafiaNet's network id) and resolves the live
    // flecs entity on demand through the replication world, so a stale JS handle to a destroyed entity
    // resolves to nothing instead of dangling. On the server it also keeps which entity the id named
    // (its incarnation), so it stays stale once MafiaNet reuses the id for another entity. What
    // Resolve gives holds the world for the scope that keeps it: take it, use the entity, let go
    // before calling into script. Exposes the common Transform (position/rotation); writing it is
    // followed by ReplicationManager::ForceState, so the server's value is authoritative even over an
    // entity a client owns. Mods derive their own handles (player, vehicle)
    // via v8pp inherit<Entity>() and add their game-specific properties.
    class Entity {
      public:
        // Takes no handle: it reads the world's id table (World::Incarnation, a read nested in any
        // handle the thread holds), so one may be built while a handle is held (an event argument
        // made inside a handler) and for an id whose entity is already gone, which it never resolves.
        // Every method resolves when it is called and answers with nothing for a stale handle.
        Entity(uint64_t networkId): _id(networkId), _incarnation(IncarnationOf(networkId)) {}
        virtual ~Entity() = default;

        uint64_t GetId() const {
            return _id;
        }

        // Which entity the handle names beyond its id, for a copy of the handle (ValueTransfer) to
        // name the same one rather than whatever has the id when the copy is made.
        std::optional<uint64_t> GetIncarnation() const {
            return _incarnation;
        }
        void SetIncarnation(std::optional<uint64_t> incarnation) {
            _incarnation = incarnation;
        }

        // Server: the flecs id (generation included) of the entity the network id names now, 0 when it
        // names none. Empty on a client, whose copy of an entity is made anew each time it streams in:
        // there a handle goes by its id alone.
        static std::optional<uint64_t> IncarnationOf(uint64_t networkId);
        // Whether a resolved entity is the one a handle with this incarnation names.
        static bool IsIncarnation(const std::optional<uint64_t> &incarnation, const flecs::entity &entity) {
            return !incarnation || entity.id() == *incarnation;
        }

        using Held = Networking::Replication::Ref<Networking::Replication::AnyEntity>;

        Held GetHandle() const {
            return Resolve();
        }

        // The connection that owns the entity. False when the handle is stale; an entity the server
        // owns answers true with the unassigned guid.
        bool ResolveOwner(MafiaNet::PeerGuid &owner) const;

        Vector3 GetPosition() const;
        void SetPosition(const Vector3 &pos);

        Quaternion GetRotation() const;
        void SetRotationFromEuler(const Vector3 &rot);
        void SetRotationFromQuaternion(const Quaternion &quat);

        uint32_t GetVirtualWorld() const;
        void SetVirtualWorld(uint32_t world);

        // Restrict streaming to a single player's connection (unassigned clears). Range/visibility
        // still apply.
        void SetVisibleTo(MafiaNet::PeerGuid target);

        virtual std::string ToString() const;

        static v8pp::class_<Entity> &GetClass(v8::Isolate *isolate);

        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);

        static void UnregisterIsolate(v8::Isolate *isolate);

        // What `new T(id)` runs in a script, for T an Entity or a handle derived from it: unlike a
        // wrapper made natively, it refuses an id that names no entity, since a script that types one
        // in should hear that it is wrong. Asks the world's table of ids only (World::Exists).
        // Throws std::runtime_error, which v8pp hands the script.
        template <typename T>
        static T *ConstructFromScript(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const uint64_t id = args.Length() > 0 ? v8pp::from_v8<uint64_t>(args.GetIsolate(), args[0]) : 0;
            RequireExists(id);
            return new T(id);
        }

      protected:
        static void RequireExists(uint64_t networkId);
        Held Resolve() const;
        // The same as a concrete type, empty if the entity is of another.
        template <typename T>
        Networking::Replication::Ref<T> ResolveAs() const {
            auto *replication                    = CoreModules::GetReplication();
            Networking::Replication::Ref<T> held = replication ? replication->GetWorld().Write<T>(_id) : Networking::Replication::Ref<T>();
            if (held && !IsIncarnation(_incarnation, held.Entity())) {
                held.Reset();
            }
            return held;
        }

        uint64_t _id = 0;
        // See IncarnationOf. A plain id rather than a flecs::entity: it is only compared, and a handle
        // may outlive the world.
        std::optional<uint64_t> _incarnation;
        inline static ClassCache<Entity> _classes;
    };
} // namespace Framework::Scripting::Builtins
