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
#include "node_test_helpers.h"
#include "replication_ut.h"
#include "networking/replication/components.h"
#include "networking/replication/entities/text_label_entity.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"
#include "scripting/builtins/builtins.h"
#include "scripting/builtins/entity.h"
#include "scripting/builtins/entity_collection.h"
#include "scripting/builtins/player.h"
#include "scripting/builtins/state_bag.h"
#include "scripting/builtins/text_label.h"
#include "scripting/builtins/wrapper_cache.h"
#include "scripting/node_engine.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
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

// A server world and two runtimes with the entity classes, as two resources have them: what a script is handed for
// an entity (Entity::Wrap) is one object per entity and isolate.
class EntityWrapRig {
  public:
    using AllEntities = Framework::Scripting::Builtins::EntityCollection<Framework::Scripting::Builtins::Entity, Framework::Networking::Replication::AnyEntity>;
    using AllAsPlayers = Framework::Scripting::Builtins::EntityCollection<Framework::Scripting::Builtins::Player, Framework::Networking::Replication::AnyEntity>;

    EntityHandleWorld world;
    Framework::Scripting::NodeEngine engine;
    std::unique_ptr<Framework::Scripting::NodeRuntime> first;
    std::unique_ptr<Framework::Scripting::NodeRuntime> second;

    EntityWrapRig() {
        engine.Init();
        std::string error;
        first  = engine.CreateRuntime(error);
        second = engine.CreateRuntime(error);
        for (auto *runtime : {first.get(), second.get()}) {
            In(*runtime, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
                v8::Local<v8::Object> global = context->Global();
                Framework::Scripting::Builtins::RegisterValueTypes(isolate, global);
                Framework::Scripting::Builtins::Entity::Register(isolate, global);
                Framework::Scripting::Builtins::Player::Register(isolate, global);
                global->Set(context, v8::String::NewFromUtf8Literal(isolate, "all"), Framework::Scripting::Builtins::CreateCollectionObject<AllEntities>(isolate)).Check();
                global->Set(context, v8::String::NewFromUtf8Literal(isolate, "players"), Framework::Scripting::Builtins::CreateCollectionObject<AllAsPlayers>(isolate)).Check();
            });
        }
    }

    ~EntityWrapRig() {
        for (auto *runtime : {first.get(), second.get()}) {
            Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
        }
        first.reset();
        second.reset();
        engine.Shutdown();
    }

    template <typename Fn>
    static void In(Framework::Scripting::NodeRuntime &runtime, Fn &&fn) {
        v8::Isolate *isolate = runtime.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = runtime.GetContext();
        v8::Context::Scope contextScope(context);
        fn(isolate, context);
    }

    static size_t Cached(Framework::Scripting::NodeRuntime &runtime) {
        size_t count = 0;
        In(runtime, [&](v8::Isolate *isolate, v8::Local<v8::Context>) {
            count = Framework::Scripting::Builtins::WrapperCache::Count(isolate);
        });
        return count;
    }

    // What an event about a player hands its handlers (Instance::ScriptPlayer), with the Framework's own
    // WrapScriptPlayer, left in globalThis[name]. Counts the times that was asked.
    int playerAsked = 0;
    void KeepPlayer(Framework::Scripting::NodeRuntime &runtime, uint64_t id, const char *name) {
        In(runtime, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            v8::Local<v8::Value> player = Framework::Scripting::Builtins::Player::WrapPlayer(isolate, id, [&]() -> v8::Local<v8::Value> {
                ++playerAsked;
                Framework::Scripting::Builtins::Player::GetClass(isolate);
                return v8pp::class_<Framework::Scripting::Builtins::Player>::create_object(isolate, id);
            });
            context->Global()->Set(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked(), player).Check();
        });
    }

    // Wraps the entity as a T and leaves the object in globalThis[name].
    template <typename T>
    static void Keep(Framework::Scripting::NodeRuntime &runtime, uint64_t id, const char *name) {
        In(runtime, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            context->Global()->Set(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked(), Framework::Scripting::Builtins::Entity::Wrap<T>(isolate, id)).Check();
        });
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

    IT("hands a script the same object each time it wraps an entity", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        STREQUALS(NodeTest::Eval(*rig.first, "a === b").c_str(), "true");
        STREQUALS(NodeTest::Eval(*rig.first, "a.id === " + std::to_string(id)).c_str(), "true");
        STREQUALS(NodeTest::Eval(*rig.first, "all.find((e) => e.id === a.id) === a").c_str(), "true");
        const uint64_t other = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, other, "c");
        STREQUALS(NodeTest::Eval(*rig.first, "a === c").c_str(), "false");
    });

    IT("keeps what a script set on the object though the script kept no reference", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::In(*rig.first, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            v8::Local<v8::Object> wrapper = Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, id).As<v8::Object>();
            wrapper->Set(context, v8::String::NewFromUtf8Literal(isolate, "tag"), v8::Number::New(isolate, 7)).Check();
        });
        EntityWrapRig::In(*rig.first, [](v8::Isolate *isolate, v8::Local<v8::Context>) {
            isolate->LowMemoryNotification();
        });
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        STREQUALS(NodeTest::Eval(*rig.first, "a.tag").c_str(), "7");
    });

    IT("makes a new object once the entity was forgotten", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        Framework::Scripting::Builtins::WrapperCache::Forget(id);
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        STREQUALS(NodeTest::Eval(*rig.first, "a === b").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.first, "a.id === b.id").c_str(), "true");
        // And keeps that one.
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "c");
        STREQUALS(NodeTest::Eval(*rig.first, "b === c").c_str(), "true");
    });

    IT("replaces an object made as Entity by the Player asked for later, and keeps the Player", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.first, id, "p");
        STREQUALS(NodeTest::Eval(*rig.first, "a === p").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.first, "p instanceof Player && !(a instanceof Player)").c_str(), "true");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "c");
        STREQUALS(NodeTest::Eval(*rig.first, "c === p").c_str(), "true");
        STREQUALS(NodeTest::Eval(*rig.first, "all.find((e) => e.id === p.id) === p").c_str(), "true");

        // What a game's own wrap would make is not asked for while an Entity handle is cached.
        bool asked = false;
        EntityWrapRig::In(*rig.first, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            v8::Local<v8::Value> given = Framework::Scripting::Builtins::Entity::WrapWith(isolate, id, [&]() -> v8::Local<v8::Value> {
                asked = true;
                return v8::Object::New(isolate);
            });
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "given"), given).Check();
        });
        EQUALS(asked, false);
        STREQUALS(NodeTest::Eval(*rig.first, "given === p").c_str(), "true");
    });

    // The rig hooks nothing to the entity's destruction, so nothing was forgotten: the incarnation alone tells.
    // And nothing is kept for an id that names no entity, which nothing would forget.
    IT("makes a new object for an id whose entity is gone, never the destroyed one's", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        EQUALS(rig.world.server.world.Destroy(id), true);
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        STREQUALS(NodeTest::Eval(*rig.first, "a === b").c_str(), "false");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "c");
        STREQUALS(NodeTest::Eval(*rig.first, "b === c").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.first, "b.id === c.id").c_str(), "true");

        const uint64_t next = rig.world.MakeWithReusedIndex(id);
        EQUALS(next != 0 && next != id, true);
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, next, "d");
        STREQUALS(NodeTest::Eval(*rig.first, "d !== a && d !== b && d.id !== a.id").c_str(), "true");
    });

    IT("gives an entity the same state object each time", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        STREQUALS(NodeTest::Eval(*rig.first, "a.state === a.state").c_str(), "true");
        STREQUALS(NodeTest::Eval(*rig.first, "a.state.mark = 1; a.state.mark").c_str(), "1");
        const uint64_t other = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, other, "b");
        STREQUALS(NodeTest::Eval(*rig.first, "a.state === b.state").c_str(), "false");
        // Forgotten with its entity.
        STREQUALS(NodeTest::Eval(*rig.first, "globalThis.before = a.state; true").c_str(), "true");
        Framework::Scripting::Builtins::WrapperCache::Forget(id);
        STREQUALS(NodeTest::Eval(*rig.first, "before === a.state").c_str(), "false");
    });

    // As the packet thread's runtime meets it: the entity is destroyed and forgotten on another thread while this
    // isolate is not held, and its wrapper is asked for again at once.
    IT("makes a new object after the entity was destroyed and forgotten on another thread", {
        EntityWrapRig rig;
        const uint64_t destroyed = rig.world.server.Make();
        const uint64_t forgotten = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.second, destroyed, "a");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.second, forgotten, "f");
        std::thread([&] {
            rig.world.server.world.Destroy(destroyed);
            Framework::Scripting::Builtins::WrapperCache::Forget(destroyed);
            // With the world held for writing, as a destruction's observer may run.
            if (const auto held = rig.world.server.world.Write(forgotten)) {
                Framework::Scripting::Builtins::WrapperCache::Forget(forgotten);
            }
        }).join();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.second, destroyed, "b");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.second, forgotten, "g");
        STREQUALS(NodeTest::Eval(*rig.second, "a === b").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.second, "f === g").c_str(), "false");
        // The destroyed one's object still answers, with nothing.
        STREQUALS(NodeTest::Eval(*rig.second, "a.position.x + b.position.x").c_str(), "0");
    });

    IT("never shares an object between two isolates", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.second, id, "a");
        STREQUALS(NodeTest::Eval(*rig.first, "a.tag = 3; a.tag").c_str(), "3");
        STREQUALS(NodeTest::Eval(*rig.second, "typeof a.tag").c_str(), "undefined");
        STREQUALS(NodeTest::Eval(*rig.second, "a.id === " + std::to_string(id)).c_str(), "true");
        // Forgotten in both.
        Framework::Scripting::Builtins::WrapperCache::Forget(id);
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.second, id, "b");
        STREQUALS(NodeTest::Eval(*rig.first, "a === b").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.second, "a === b").c_str(), "false");
    });

    IT("leaves what a script constructs itself out of it", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        const std::string made = "new Entity(" + std::to_string(id) + ")";
        STREQUALS(NodeTest::Eval(*rig.first, made + " === a").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.first, made + ".id === a.id").c_str(), "true");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        STREQUALS(NodeTest::Eval(*rig.first, "a === b").c_str(), "true");
    });

    IT("caches what another wrap makes only while it is a handle of that entity", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        int asked         = 0;
        bool same         = true;
        EntityWrapRig::In(*rig.first, [&](v8::Isolate *isolate, v8::Local<v8::Context>) {
            const auto plain = [&]() -> v8::Local<v8::Value> {
                ++asked;
                return v8::Object::New(isolate);
            };
            v8::Local<v8::Value> one = Framework::Scripting::Builtins::Entity::WrapWith(isolate, id, plain);
            v8::Local<v8::Value> two = Framework::Scripting::Builtins::Entity::WrapWith(isolate, id, plain);
            same                     = one->StrictEquals(two);
            // Not an object: handed on, and nothing is kept.
            const auto nothing = [&]() -> v8::Local<v8::Value> {
                ++asked;
                return v8::Undefined(isolate);
            };
            same = same || !Framework::Scripting::Builtins::Entity::WrapWith(isolate, id, nothing)->IsUndefined();
        });
        EQUALS(asked, 3);
        EQUALS(same, false);
        // The last object made stays, the entity being there; it stands for no later request.
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {1});
    });

    IT("hands an event the player object a collection handed out before", {
        EntityWrapRig rig;
        const uint64_t id        = rig.world.server.Make();
        const std::string player = "players.find((e) => e.id === " + std::to_string(id) + ")";
        STREQUALS(NodeTest::Eval(*rig.first, player + ".money = 5; " + player + " instanceof Player").c_str(), "true");
        rig.KeepPlayer(*rig.first, id, "p");
        STREQUALS(NodeTest::Eval(*rig.first, "p.money").c_str(), "5");
        STREQUALS(NodeTest::Eval(*rig.first, "p === " + player).c_str(), "true");
        // Asked what it would make once, to see that it is of the same class; not again.
        EQUALS(rig.playerAsked, 1);
        rig.KeepPlayer(*rig.first, id, "q");
        STREQUALS(NodeTest::Eval(*rig.first, "p === q").c_str(), "true");
        EQUALS(rig.playerAsked, 1);
    });

    IT("hands a collection the player object an event handed out before", {
        EntityWrapRig rig;
        const uint64_t id        = rig.world.server.Make();
        const std::string player = "players.find((e) => e.id === " + std::to_string(id) + ")";
        rig.KeepPlayer(*rig.first, id, "p");
        STREQUALS(NodeTest::Eval(*rig.first, "p.money = 5; " + player + " === p").c_str(), "true");
        STREQUALS(NodeTest::Eval(*rig.first, player + ".money").c_str(), "5");
        rig.KeepPlayer(*rig.first, id, "q");
        STREQUALS(NodeTest::Eval(*rig.first, "p === q && q.money === 5").c_str(), "true");
        EQUALS(rig.playerAsked, 1);
    });

    IT("gives an event the player's object in place of one made as a plain Entity", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        rig.KeepPlayer(*rig.first, id, "p");
        STREQUALS(NodeTest::Eval(*rig.first, "a !== p && p instanceof Player").c_str(), "true");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        rig.KeepPlayer(*rig.first, id, "q");
        STREQUALS(NodeTest::Eval(*rig.first, "b === p && q === p").c_str(), "true");
        EQUALS(rig.playerAsked, 1);
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {1});
    });

    // SetOnEntityDestroyed is a game's to set, after the Framework's own setup: forgetting does not go through it.
    IT("forgets a destroyed entity whatever callback a game set for destructions", {
        EntityWrapRig rig;
        rig.world.server.world.WithFlecs([](flecs::world &world) {
            Framework::Scripting::Builtins::Entity::ForgetDestroyed(world);
            Framework::Scripting::Builtins::Entity::ForgetDestroyed(world);
        });
        uint64_t told = 0;
        rig.world.server.manager->SetOnEntityDestroyed([&told](uint64_t id) {
            told = id;
        });
        const uint64_t id    = rig.world.server.Make();
        const uint64_t other = rig.world.server.Make();
        for (auto *runtime : {rig.first.get(), rig.second.get()}) {
            EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*runtime, id, "a");
            EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*runtime, other, "o");
            STREQUALS(NodeTest::Eval(*runtime, "a.state === a.state").c_str(), "true");
            EQUALS(EntityWrapRig::Cached(*runtime), size_t {2});
        }
        EQUALS(rig.world.server.world.Destroy(id), true);
        Framework::Networking::Replication::World::Settle();
        EQUALS(told, id);
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {1});
        EQUALS(EntityWrapRig::Cached(*rig.second), size_t {1});
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, other, "o2");
        STREQUALS(NodeTest::Eval(*rig.first, "o === o2").c_str(), "true");
    });

    IT("keeps nothing for an entity that is gone, whatever asks for it afterwards", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {1});
        EQUALS(rig.world.server.world.Destroy(id), true);
        Framework::Scripting::Builtins::WrapperCache::Forget(id);
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {0});

        // The bag of a handle a script kept, as read in a disconnect handler.
        STREQUALS(NodeTest::Eval(*rig.first, "a.state !== a.state && a.state.anything === undefined").c_str(), "true");
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {0});
        // And the entity itself, as a queued event about it wraps it.
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "b");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.first, id, "c");
        rig.KeepPlayer(*rig.first, id, "p");
        EntityWrapRig::In(*rig.first, [&](v8::Isolate *isolate, v8::Local<v8::Context>) {
            Framework::Scripting::Builtins::Entity::WrapWith(isolate, id, [&]() -> v8::Local<v8::Value> {
                return v8::Object::New(isolate);
            });
            Framework::Scripting::Builtins::StateBag::NewInstance(isolate, id);
        });
        STREQUALS(NodeTest::Eval(*rig.first, "b.id === a.id && c.id === a.id && p.id === a.id && b !== c && c !== p").c_str(), "true");
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {0});
    });

    IT("keeps nothing for an entity whose wrapper could not be made", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        bool threw        = false;
        EntityWrapRig::In(*rig.first, [&](v8::Isolate *isolate, v8::Local<v8::Context>) {
            try {
                Framework::Scripting::Builtins::Entity::WrapWith(isolate, id, []() -> v8::Local<v8::Value> {
                    throw std::runtime_error("refused");
                });
            }
            catch (const std::runtime_error &) {
                threw = true;
            }
        });
        EQUALS(threw, true);
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {0});
        // One made before stays when a later one cannot be made in its place.
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "a");
        STREQUALS(NodeTest::Eval(*rig.first, "a.state === a.state").c_str(), "true");
        EQUALS(EntityWrapRig::Cached(*rig.first), size_t {1});
    });

    // A client has no incarnation to tell by: its entities are forgotten as they leave its world.
    IT("forgets a client's entity when it streams out", {
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Scripting::Builtins::Entity::ForgetStreamedOut(net.Client()->Flecs());
        Framework::Scripting::Builtins::Entity::ForgetStreamedOut(net.Client()->Flecs());

        Framework::Networking::Replication::World &world = net.replication->GetWorld();
        const uint64_t leaving                           = world.Create<ReplicationTest::Walker>().Id();
        const uint64_t staying                           = world.Create<ReplicationTest::Walker>().Id();
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(leaving)) && static_cast<bool>(net.OnClient(staying));
        }),
            true);

        Framework::Scripting::NodeEngine engine;
        engine.Init();
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> runtime = engine.CreateRuntime(error);
        bool cachedBefore = false, leavingKept = true, stayingKept = false, lateKept = true;
        size_t cachedAfter = 0;
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Context::Scope contextScope(runtime->GetContext());
            const auto wrap = [&](uint64_t id) {
                return Framework::Scripting::Builtins::WrapperCache::Get(
                    isolate, Framework::Scripting::Builtins::WrapperCache::Family::Entity, id,
                    [](v8::Local<v8::Object>) {
                        return true;
                    },
                    [&]() -> v8::Local<v8::Value> {
                        return v8::Object::New(isolate);
                    });
            };
            const v8::Local<v8::Value> leavingObject = wrap(leaving);
            const v8::Local<v8::Value> stayingObject = wrap(staying);
            cachedBefore                             = leavingObject->StrictEquals(wrap(leaving));

            world.Destroy(leaving);
            const bool gone = net.rig.PumpUntil([&] {
                return !net.OnClient(leaving);
            });
            // Asked as a native handing the entity to a script asks, while its copy may still be here, despawning:
            // the world no longer answers for it, so nothing is kept that nothing would forget.
            Framework::CoreModules::SetReplication(net.Client());
            const v8::Local<v8::Value> late = Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, leaving);
            lateKept                        = !gone || late->StrictEquals(Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, leaving));
            Framework::CoreModules::SetReplication(nullptr);
            cachedAfter = Framework::Scripting::Builtins::WrapperCache::Count(isolate);

            leavingKept = !gone || leavingObject->StrictEquals(wrap(leaving));
            stayingKept = stayingObject->StrictEquals(wrap(staying));
        }
        Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
        runtime.reset();
        engine.Shutdown();
        EQUALS(cachedBefore, true);
        EQUALS(lateKept, false);
        EQUALS(cachedAfter, 1u);
        EQUALS(leavingKept, false);
        EQUALS(stayingKept, true);
    });
    IT("asks whether a cached object fits only when the request is not the one it last served", {
        Framework::Scripting::NodeEngine engine;
        engine.Init();
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> runtime = engine.CreateRuntime(error);
        const uint64_t id                                          = 0x100000009ull;
        const char one = 0, other = 0;
        int asked = 0, made = 0;
        bool same = true;
        int afterMade = -1, afterSame = -1, afterOther = -1, afterIncarnation = -1, afterUnnamed = -1, afterCleared = -1, afterRefused = -1;
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Context::Scope contextScope(runtime->GetContext());
            using Request = Framework::Scripting::Builtins::WrapperCache::Request;
            bool fit      = true;
            bool clear    = false;
            Request given;
            const auto wrap = [&](const Request &request) {
                given = request;
                return Framework::Scripting::Builtins::WrapperCache::Get(
                    isolate, Framework::Scripting::Builtins::WrapperCache::Family::Entity, id, given,
                    [&](v8::Local<v8::Object>) {
                        ++asked;
                        if (clear) {
                            given.as = nullptr;
                        }
                        return fit;
                    },
                    [&]() -> v8::Local<v8::Value> {
                        ++made;
                        return v8::Object::New(isolate);
                    });
            };
            // What is made is not taken to fit: the next request asks, once.
            const v8::Local<v8::Value> first = wrap({&one, 1});
            afterMade                        = asked;
            same                             = same && first->StrictEquals(wrap({&one, 1}));
            same                             = same && first->StrictEquals(wrap({&one, 1}));
            same                             = same && first->StrictEquals(wrap({&one, 1}));
            afterSame                        = asked;
            // Another class, another incarnation, and a request that names nothing, each ask.
            same             = same && first->StrictEquals(wrap({&other, 1}));
            same             = same && first->StrictEquals(wrap({&other, 1}));
            afterOther       = asked;
            same             = same && first->StrictEquals(wrap({&other, 2}));
            same             = same && first->StrictEquals(wrap({&other, 2}));
            afterIncarnation = asked;
            same             = same && first->StrictEquals(wrap({}));
            same             = same && first->StrictEquals(wrap({}));
            afterUnnamed     = asked;
            // A request cleared while it was asked about is not remembered.
            clear        = true;
            same         = same && first->StrictEquals(wrap({&one, 1}));
            clear        = false;
            same         = same && first->StrictEquals(wrap({&one, 1}));
            same         = same && first->StrictEquals(wrap({&one, 1}));
            afterCleared = asked;
            // One that does not fit a new request is replaced, though it served another.
            fit          = false;
            same         = same && !first->StrictEquals(wrap({&other, 1}));
            afterRefused = asked;
        }
        Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
        runtime.reset();
        engine.Shutdown();
        EQUALS(same, true);
        EQUALS(afterMade, 0);
        EQUALS(afterSame, 1);
        EQUALS(afterOther, 2);
        EQUALS(afterIncarnation, 3);
        EQUALS(afterUnnamed, 5);
        EQUALS(afterCleared, 7);
        EQUALS(afterRefused, 8);
        EQUALS(made, 2);
    });

    IT("keeps no object for an entity forgotten while it was made, though making it asked for another", {
        Framework::Scripting::NodeEngine engine;
        engine.Init();
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> runtime = engine.CreateRuntime(error);
        const uint64_t id = 0x10000000bull, other = 0x10000000cull;
        int asked = 0, made = 0;
        bool otherKept = false;
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Context::Scope contextScope(runtime->GetContext());
            const auto wrapOther = [&] {
                return Framework::Scripting::Builtins::WrapperCache::Get(
                    isolate, Framework::Scripting::Builtins::WrapperCache::Family::Entity, other,
                    [](v8::Local<v8::Object>) {
                        return true;
                    },
                    [&]() -> v8::Local<v8::Value> {
                        return v8::Object::New(isolate);
                    });
            };
            bool forget     = true;
            const auto wrap = [&] {
                return Framework::Scripting::Builtins::WrapperCache::Get(
                    isolate, Framework::Scripting::Builtins::WrapperCache::Family::Entity, id,
                    [&](v8::Local<v8::Object>) {
                        ++asked;
                        return true;
                    },
                    [&]() -> v8::Local<v8::Value> {
                        ++made;
                        if (forget) {
                            // The entity goes, and the request for another drops what was forgotten so far.
                            Framework::Scripting::Builtins::WrapperCache::Forget(id);
                            wrapOther();
                        }
                        return v8::Object::New(isolate);
                    });
            };
            wrap();
            forget = false;
            // Nothing was kept, so nothing is asked whether it fits: it is made again.
            wrap();
            otherKept = wrapOther()->StrictEquals(wrapOther());
        }
        Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
        runtime.reset();
        engine.Shutdown();
        EQUALS(asked, 0);
        EQUALS(made, 2);
        EQUALS(otherKept, true);
    });

    // v8pp frees the handles behind a class's objects when the class is destroyed, and a cached object is given again
    // without unwrapping.
    IT("gives no object of a class that was destroyed and unregistered while its isolate lives", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.first, id, "before");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.first, id, "again");
        STREQUALS(NodeTest::Eval(*rig.first, "before === again").c_str(), "true");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.second, id, "other");

        EntityWrapRig::In(*rig.first, [](v8::Isolate *isolate, v8::Local<v8::Context>) {
            v8pp::class_<Framework::Scripting::Builtins::Player>::destroy(isolate);
            Framework::Scripting::Builtins::Player::UnregisterIsolate(isolate);
        });
        EQUALS(EntityWrapRig::Cached(*rig.first), 0u);
        EQUALS(EntityWrapRig::Cached(*rig.second), 1u);

        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.first, id, "after");
        STREQUALS(NodeTest::Eval(*rig.first, "after === before").c_str(), "false");
        STREQUALS(NodeTest::Eval(*rig.first, "after.id === " + std::to_string(id)).c_str(), "true");
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Player>(*rig.first, id, "kept");
        STREQUALS(NodeTest::Eval(*rig.first, "after === kept").c_str(), "true");
    });

    // Its old copy is still drawn, despawning, when the entity comes back into view as a new one with the same id.
    IT("keeps the object of an entity that streamed back in when its old copy is deleted", {
        flecs::world world;
        Framework::Scripting::Builtins::Entity::ForgetStreamedOut(world);
        const uint64_t id   = 0x100000007ull;
        flecs::entity first = world.entity().set<MafiaNet::ecs::Remote>({id});

        Framework::Scripting::NodeEngine engine;
        engine.Init();
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> runtime = engine.CreateRuntime(error);
        bool forgotLeaving = false, keptReturned = false, forgotDeleted = false;
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Context::Scope contextScope(runtime->GetContext());
            const auto wrap = [&](uint64_t wrapped) {
                return Framework::Scripting::Builtins::WrapperCache::Get(
                    isolate, Framework::Scripting::Builtins::WrapperCache::Family::Entity, wrapped,
                    [](v8::Local<v8::Object>) {
                        return true;
                    },
                    [&]() -> v8::Local<v8::Value> {
                        return v8::Object::New(isolate);
                    });
            };
            const v8::Local<v8::Value> old = wrap(id);
            first.add<MafiaNet::ecs::Despawning>();
            const v8::Local<v8::Value> returned = wrap(id);
            forgotLeaving                       = !old->StrictEquals(returned);

            flecs::entity second = world.entity().set<MafiaNet::ecs::Remote>({id});
            first.destruct();
            keptReturned = returned->StrictEquals(wrap(id));

            // One deleted without having despawned first (a disconnect) is forgotten by its Remote.
            second.destruct();
            forgotDeleted = !returned->StrictEquals(wrap(id));
        }
        Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
        runtime.reset();
        engine.Shutdown();
        EQUALS(forgotLeaving, true);
        EQUALS(keptReturned, true);
        EQUALS(forgotDeleted, true);
    });
});
