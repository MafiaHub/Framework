/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "entity.h"
#include "../engine_helpers.h"
#include "../scripting_catalog.h"
#include "state_bag.h"

#include <core_modules.h>

#include <fmt/format.h>
#include <glm/gtc/quaternion.hpp>

#include <sstream>
#include <stdexcept>

namespace Framework::Scripting::Builtins {
    void Entity::RequireExists(uint64_t networkId) {
        auto *replication = CoreModules::GetReplication();
        if (replication == nullptr || !replication->GetWorld().Exists(networkId)) {
            throw std::runtime_error(fmt::format("Entity handle '{}' is not valid!", networkId));
        }
    }

    namespace {
        // Writes the Transform and, for an entity a client owns, pushes it to that client.
        template <typename Fn>
        void WriteTransform(Entity::Held &e, Fn &&fn) {
            e.Modify<Framework::Networking::Replication::Transform>(std::forward<Fn>(fn));
            CoreModules::GetReplication()->ForceState(e.Entity());
        }
    } // namespace

    Vector3 Entity::GetPosition() const {
        if (const auto e = Resolve()) {
            if (const auto *transform = e.Get<Framework::Networking::Replication::Transform>()) {
                return Vector3(transform->position.x, transform->position.y, transform->position.z);
            }
        }
        return Vector3(0, 0, 0);
    }

    void Entity::SetPosition(const Vector3 &pos) {
        if (auto e = Resolve()) {
            WriteTransform(e, [&](Framework::Networking::Replication::Transform &transform) {
                transform.position = pos.vec();
            });
        }
    }

    Quaternion Entity::GetRotation() const {
        if (const auto e = Resolve()) {
            if (const auto *transform = e.Get<Framework::Networking::Replication::Transform>()) {
                return Quaternion(transform->rotation);
            }
        }
        return Quaternion();
    }

    void Entity::SetRotationFromEuler(const Vector3 &rot) {
        if (auto e = Resolve()) {
            WriteTransform(e, [&](Framework::Networking::Replication::Transform &transform) {
                transform.rotation = glm::quat(glm::radians(rot.vec()));
            });
        }
    }

    void Entity::SetRotationFromQuaternion(const Quaternion &quat) {
        if (auto e = Resolve()) {
            WriteTransform(e, [&](Framework::Networking::Replication::Transform &transform) {
                transform.rotation = quat.quat();
            });
        }
    }

    uint32_t Entity::GetVirtualWorld() const {
        if (const auto e = Resolve()) {
            if (const auto *streaming = e.Get<Framework::Networking::Replication::Streaming>()) {
                return streaming->dimension;
            }
        }
        return 0;
    }

    // Held while the manager takes the entity again by id, so the id cannot name another meanwhile.
    void Entity::SetVirtualWorld(uint32_t world) {
        if (const auto e = Resolve()) {
            CoreModules::GetReplication()->SetVirtualWorld(_id, world);
        }
    }

    void Entity::SetVisibleTo(MafiaNet::PeerGuid target) {
        if (const auto e = Resolve()) {
            CoreModules::GetReplication()->SetStreamTarget(_id, target);
        }
    }

    bool Entity::ResolveOwner(MafiaNet::PeerGuid &owner) const {
        const auto e = Resolve();
        if (!e) {
            return false;
        }
        const auto *ownership = e.Get<Networking::Replication::Ownership>();
        owner                 = ownership != nullptr ? ownership->owner : MafiaNet::UNASSIGNED_PEER_GUID;
        return true;
    }

    std::string Entity::ToString() const {
        std::ostringstream ss;
        ss << "Entity{ id: " << _id << " }";
        return ss.str();
    }

    v8pp::class_<Entity> &Entity::GetClass(v8::Isolate *isolate) {
        return _classes.Get(isolate, [isolate]() {
            auto cls = std::make_unique<v8pp::class_<Entity>>(isolate, GetScriptingCatalog(isolate), "Entity", "Base handle for a live replicated network entity.");
            cls->auto_wrap_objects(true);
            cls->ctor<uint64_t>(v8pp::metadata::docs("void", {v8pp::metadata::param("id", "number", false, "Network entity identifier.")}, "Creates a script wrapper for an existing entity with this ID; it does not spawn an entity."), &Entity::ConstructFromScript<Entity>)
                .function("toString", &Entity::ToString, v8pp::metadata::docs("string", {}, "Formats this entity handle for logging and debugging.", "Text containing the network entity ID."))
                .property("id", &Entity::GetId, v8pp::metadata::property_docs("number", "Immutable network entity identifier."))
                .property("virtualWorld", &Entity::GetVirtualWorld, v8pp::metadata::property_docs("number", "Current virtual-world identifier."))
                .property("position", &Entity::GetPosition, &Entity::SetPosition, v8pp::metadata::property_docs("Vector3", "Authoritative world-space position; assignment forces replicated state."));

            // Property: rotation. Getter returns a Quaternion; setter accepts a Quaternion or a Vector3 (euler degrees).
            {
                auto rotationGetter = v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    auto *self = v8pp::class_<Entity>::unwrap_object(info.GetIsolate(), info.This());
                    if (self) {
                        info.GetReturnValue().Set(Quaternion::NewInstance(info.GetIsolate(), self->GetRotation().quat()));
                    }
                });
                auto rotationSetter = v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    auto *self = v8pp::class_<Entity>::unwrap_object(info.GetIsolate(), info.This());
                    if (!self || info.Length() < 1)
                        return;

                    // A vector or quaternion with a component that is no number is refused by Read's own TypeError.
                    double components[ValueClasses::kMaxComponents];
                    if (ValueClasses::IsInstance(info.GetIsolate(), info[0], ValueClasses::Kind::Vector3)) {
                        if (ValueClasses::Read(info.GetIsolate(), info[0], ValueClasses::Kind::Vector3, components)) {
                            self->SetRotationFromEuler(Vector3::FromComponents(components));
                        }
                        return;
                    }
                    if (ValueClasses::IsInstance(info.GetIsolate(), info[0], ValueClasses::Kind::Quaternion)) {
                        if (ValueClasses::Read(info.GetIsolate(), info[0], ValueClasses::Kind::Quaternion, components)) {
                            self->SetRotationFromQuaternion(Quaternion::FromComponents(components));
                        }
                        return;
                    }
                    ThrowTypeError(info.GetIsolate(), "rotation must be a Vector3 (euler degrees) or Quaternion");
                });
                cls->accessor_property("rotation", rotationGetter, rotationSetter, v8pp::metadata::property_docs("Quaternion | Vector3", "Authoritative rotation; reads return a quaternion and assignments accept a quaternion or Euler angles in degrees."));
            }

            // Property: state. Read-only handle onto this entity's state bag — the bag itself is mutable,
            // the binding between entity and bag is not, so there is no setter.
            {
                auto stateGetter = v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    auto *self = v8pp::class_<Entity>::unwrap_object(info.GetIsolate(), info.This());
                    if (self) {
                        info.GetReturnValue().Set(StateBag::NewInstance(info.GetIsolate(), self->GetId(), self->GetIncarnation()));
                    }
                });
                cls->accessor_property("state", stateGetter, v8::Local<v8::FunctionTemplate>(),
                    v8pp::metadata::property_docs("StateBag", "Arbitrary key/value state carried by this entity. The server writes it and every client that can see the entity receives it; see StateBag."));
            }

            // Replication placement is the server's to decide; a client writes only its own replica.
            if (IsClientScripting(isolate)) {
                return cls;
            }

            cls->function("setVirtualWorld", &Entity::SetVirtualWorld, v8pp::metadata::docs("void", {v8pp::metadata::param("world", "number", false, "Virtual-world identifier used to partition replication and visibility.")}, "Moves this entity into another virtual world."));

            // setVisibleTo(player|null): restrict streaming to one player's connection.
            cls->prototype_function(
                "setVisibleTo",
                [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    auto *isolate = info.GetIsolate();
                    auto *self    = v8pp::class_<Entity>::unwrap_object(isolate, info.This());
                    if (!self) {
                        return;
                    }
                    if (info.Length() < 1 || info[0]->IsNullOrUndefined()) {
                        self->SetVisibleTo(MafiaNet::UNASSIGNED_PEER_GUID);
                        return;
                    }
                    auto *target = v8pp::class_<Entity>::unwrap_object(isolate, info[0]);
                    if (!target) {
                        ThrowTypeError(isolate, "setVisibleTo: expected a Player (or null to clear)");
                        return;
                    }
                    // One entity at a time: the target's owner is read and let go before this one is taken.
                    MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
                    if (!target->ResolveOwner(owner) || owner == MafiaNet::UNASSIGNED_PEER_GUID) {
                        isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "setVisibleTo: target has no owning connection")));
                        return;
                    }
                    self->SetVisibleTo(owner);
                },
                v8pp::metadata::docs("void", {v8pp::metadata::param("player", "Entity | null", false, "Player-owned entity whose connection should exclusively receive this entity, or null to clear the restriction.")},
                    "Restricts replication of this entity to one owning connection while preserving normal range and visibility checks."));

            return cls;
        });
    }

    void Entity::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        v8pp::class_<Entity> &cls = GetClass(isolate);
        auto ctx                  = isolate->GetCurrentContext();
        global->Set(ctx, v8pp::to_v8(isolate, "Entity"), cls.js_function_template()->GetFunction(ctx).ToLocalChecked()).Check();
        // StateBag is reached only through `entity.state`, so its class would otherwise not exist
        // until the first read -- long after the metadata export runs, leaving it out of the
        // generated declarations. Build it here instead. It is deliberately not put on the global:
        // there is no bag without an entity, so there is nothing for a script to construct.
        StateBag::GetClass(isolate);
    }

    std::optional<uint64_t> Entity::IncarnationOf(uint64_t networkId) {
        auto *replication = CoreModules::GetReplication();
        if (replication == nullptr || !replication->IsServer()) {
            return std::nullopt;
        }
        return replication->GetWorld().Incarnation(networkId);
    }

    bool Entity::IsWrapperOf(v8::Isolate *isolate, v8::Local<v8::Object> object, uint64_t networkId) {
        return IsWrapperOf(isolate, object, networkId, IncarnationOf(networkId));
    }

    bool Entity::IsWrapperOf(v8::Isolate *isolate, v8::Local<v8::Object> object, uint64_t networkId, std::optional<uint64_t> incarnation) {
        GetClass(isolate);
        const Entity *handle = v8pp::class_<Entity>::unwrap_object(isolate, object);
        return handle != nullptr && handle->GetId() == networkId && handle->GetIncarnation() == incarnation;
    }

    v8::Local<v8::Value> Entity::WrapWith(v8::Isolate *isolate, uint64_t networkId, fu2::function_view<v8::Local<v8::Value>()> make) {
        std::optional<uint64_t> incarnation;
        if (!NamesEntity(networkId, incarnation)) {
            return make();
        }
        // Any Entity handle will do, which is a request of its own.
        static const char anyEntity = 0;
        return GetCached(
            isolate, WrapperCache::Family::Entity, networkId, {&anyEntity, incarnation},
            [&](v8::Local<v8::Object> cached) {
                return IsWrapperOf(isolate, cached, networkId, incarnation);
            },
            make);
    }

    bool Entity::NamesEntity(uint64_t networkId, std::optional<uint64_t> &incarnation) {
        incarnation.reset();
        auto *replication = CoreModules::GetReplication();
        if (replication == nullptr) {
            return false;
        }
        const flecs::entity_t named = replication->GetWorld().Incarnation(networkId);
        if (replication->IsServer()) {
            incarnation = named;
        }
        return named != 0;
    }

    v8::Local<v8::Value> Entity::GetCached(v8::Isolate *isolate, WrapperCache::Family family, uint64_t networkId, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make) {
        return GetCached(isolate, family, networkId, WrapperCache::Request {}, fits, make);
    }

    v8::Local<v8::Value> Entity::GetCached(v8::Isolate *isolate, WrapperCache::Family family, uint64_t networkId, const WrapperCache::Request &request, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make) {
        bool made                        = false;
        const v8::Local<v8::Value> given = WrapperCache::Get(isolate, family, networkId, request, fits, [&]() {
            made = true;
            return make();
        });
        std::optional<uint64_t> incarnation;
        if (made && !NamesEntity(networkId, incarnation)) {
            WrapperCache::Forget(networkId);
        }
        return given;
    }

    void Entity::ForgetDestroyed(flecs::world &world) {
        static constexpr const char *kDestroyed = "fw::Scripting::WrapperDestroyed";
        if (world.lookup(kDestroyed)) {
            return;
        }
        // An observer of its own, as the world's is: the callback a game sets (SetOnEntityDestroyed) is the game's.
        world.observer<const Networking::Replication::EntityType>(kDestroyed).event(flecs::OnRemove).each([](flecs::entity entity, const Networking::Replication::EntityType &) {
            if (const uint64_t id = Networking::Replication::IdOf(entity)) {
                WrapperCache::Forget(id);
            }
        });
    }

    void Entity::ForgetStreamedOut(flecs::world &world) {
        static constexpr const char *kGone = "fw::Scripting::WrapperGone";
        if (world.lookup(kGone)) {
            return;
        }
        // Out of view is out for a script (World::Find no longer answers), though the entity is drawn a
        // little longer; one deleted without that step (a disconnect) goes by its Remote.
        world.observer<const MafiaNet::ecs::Remote>("fw::Scripting::WrapperLeaving").with<MafiaNet::ecs::Despawning>().event(flecs::OnAdd).each([](flecs::entity, const MafiaNet::ecs::Remote &remote) {
            WrapperCache::Forget(remote.networkId);
        });
        world.observer<const MafiaNet::ecs::Remote>(kGone).event(flecs::OnRemove).each([](flecs::entity entity, const MafiaNet::ecs::Remote &remote) {
            // A despawning one was forgotten as it left, and nothing has been kept for it since. The entity may
            // be back in view by now, as a new one with the same id, and what is kept under that id is its.
            if (!entity.has<MafiaNet::ecs::Despawning>()) {
                WrapperCache::Forget(remote.networkId);
            }
        });
    }

    Entity::Held Entity::Resolve() const {
        return ResolveAs<Networking::Replication::AnyEntity>();
    }

    void Entity::UnregisterIsolate(v8::Isolate *isolate) {
        _classes.Unregister(isolate);
    }
} // namespace Framework::Scripting::Builtins
