/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "networking/network_client.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/state_bag.h"

#include <mafianet/bit_stream.h>

#include <string>
#include <vector>

// Entity state bags: the StateBag component, its limits, its change notifications and the replicated
// projections (PublicState, OwnerState) the server rebuilds on every write. Who receives a projection
// is MafiaNet's business (Replicate, Audience::Owner): what is pinned here is what goes into each.
MODULE(state_bag, {
    auto text = [](const std::string &value) {
        Framework::Networking::Replication::StateValue out;
        out.type = Framework::Networking::Replication::StateValue::Type::String;
        out.text = value;
        return out;
    };
    auto number = [](double value) {
        Framework::Networking::Replication::StateValue out;
        out.type   = Framework::Networking::Replication::StateValue::Type::Number;
        out.number = value;
        return out;
    };

    // A server with no network: every test makes its entities in it and writes their bags through the
    // flecs entity, which a test on one thread may do without a handle.
    TestWorld::Server server;
    auto *manager = server.manager;
    auto make     = [&server]() {
        return server.Entity(server.Make());
    };
    auto bag = [](flecs::entity entity) -> const Framework::Networking::Replication::StateBag & {
        return *entity.try_get<Framework::Networking::Replication::StateBag>();
    };

    IT("stores and reads back a value", {
        const flecs::entity entity = make();
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith")) == Framework::Networking::Replication::StateBag::WriteResult::Applied, true);
        EQUALS(bag(entity).Has("job"), true);
        STREQUALS(bag(entity).Get("job")->text.c_str(), "blacksmith");
        EQUALS(bag(entity).Size(), size_t(1));
        EQUALS(bag(entity).ScopeOf("job") == Framework::Networking::Replication::StateScope::Broadcast, true);
    });

    IT("reads an unset key as nothing rather than as a default", {
        const flecs::entity entity = make();
        EQUALS(bag(entity).Get("missing") == nullptr, true);
        EQUALS(bag(entity).Has("missing"), false);
        EQUALS(bag(entity).Empty(), true);
    });

    IT("reports an unchanged write instead of resending it", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith")) == Framework::Networking::Replication::StateBag::WriteResult::Unchanged, true);
    });

    IT("treats a scope change on the same value as a real change", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "cuffed", text("yes"), Framework::Networking::Replication::StateScope::Broadcast);
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "cuffed", text("yes"), Framework::Networking::Replication::StateScope::Owner) == Framework::Networking::Replication::StateBag::WriteResult::Applied, true);
        EQUALS(bag(entity).ScopeOf("cuffed") == Framework::Networking::Replication::StateScope::Owner, true);
    });

    IT("refuses a write on a world that is not a running server", {
        TestWorld::Server stopped(false);
        // Not resolved by id: an entity has one only while replication runs.
        const flecs::entity entity = stopped.world.Create(TestWorld::PlainType()).Entity();
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "job", text("x")) == Framework::Networking::Replication::StateBag::WriteResult::NotServer, true);
        EQUALS(Framework::Networking::Replication::StateBag::Remove(entity, "job"), false);
        EQUALS(entity.try_get<Framework::Networking::Replication::StateBag>()->Empty(), true);
    });

    IT("refuses a key longer than the limit, and an empty one", {
        const flecs::entity entity = make();
        const std::string key(Framework::Networking::Replication::StateBag::kMaxKeyLength + 1, 'k');
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, key, text("x")) == Framework::Networking::Replication::StateBag::WriteResult::KeyTooLong, true);
        EQUALS(bag(entity).Has(key), false);
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "", text("x")) == Framework::Networking::Replication::StateBag::WriteResult::KeyTooLong, true);
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, std::string(Framework::Networking::Replication::StateBag::kMaxKeyLength, 'k'), text("x")) == Framework::Networking::Replication::StateBag::WriteResult::Applied, true);
    });

    IT("refuses a value larger than the limit", {
        const flecs::entity entity = make();
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "blob", text(std::string(Framework::Networking::Replication::StateBag::kMaxValueBytes + 1, 'v'))) == Framework::Networking::Replication::StateBag::WriteResult::ValueTooLarge, true);
        EQUALS(bag(entity).Has("blob"), false);
    });

    IT("refuses a new key once the bag is full but still updates an existing one", {
        const flecs::entity entity = make();
        for (size_t i = 0; i < Framework::Networking::Replication::StateBag::kMaxKeys; ++i) {
            Framework::Networking::Replication::StateBag::Set(entity, "k" + std::to_string(i), number(static_cast<double>(i)));
        }
        EQUALS(bag(entity).Size(), Framework::Networking::Replication::StateBag::kMaxKeys);
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "overflow", number(1.0)) == Framework::Networking::Replication::StateBag::WriteResult::TooManyKeys, true);
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "k0", number(99.0)) == Framework::Networking::Replication::StateBag::WriteResult::Applied, true);
    });

    IT("removes a key and reports whether there was one", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        EQUALS(Framework::Networking::Replication::StateBag::Remove(entity, "job"), true);
        EQUALS(bag(entity).Has("job"), false);
        EQUALS(Framework::Networking::Replication::StateBag::Remove(entity, "job"), false);
    });

    IT("lists keys in a stable order", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "zulu", number(1.0));
        Framework::Networking::Replication::StateBag::Set(entity, "alpha", number(2.0));
        Framework::Networking::Replication::StateBag::Set(entity, "mike", number(3.0));

        const std::vector<std::string> keys = bag(entity).Keys();
        EQUALS(keys.size(), size_t(3));
        STREQUALS(keys[0].c_str(), "alpha");
        STREQUALS(keys[1].c_str(), "mike");
        STREQUALS(keys[2].c_str(), "zulu");
    });

    IT("projects each key into the component of its audience, and a Server key into none", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"), Framework::Networking::Replication::StateScope::Broadcast);
        Framework::Networking::Replication::StateBag::Set(entity, "cuffed", text("yes"), Framework::Networking::Replication::StateScope::Owner);
        Framework::Networking::Replication::StateBag::Set(entity, "secret", text("hidden"), Framework::Networking::Replication::StateScope::Server);

        const Framework::Networking::Replication::PublicState *pub = entity.try_get<Framework::Networking::Replication::PublicState>();
        const Framework::Networking::Replication::OwnerState *own  = entity.try_get<Framework::Networking::Replication::OwnerState>();
        NEQUALS(pub, nullptr);
        NEQUALS(own, nullptr);
        EQUALS(pub->values.size(), size_t(1));
        EQUALS(pub->values.contains("job"), true);
        EQUALS(own->values.size(), size_t(1));
        EQUALS(own->values.contains("cuffed"), true);
        STREQUALS(bag(entity).Get("secret")->text.c_str(), "hidden");
    });

    IT("takes a key out of the audience it leaves", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "note", text("public"), Framework::Networking::Replication::StateScope::Broadcast);
        Framework::Networking::Replication::StateBag::Set(entity, "note", text("private"), Framework::Networking::Replication::StateScope::Owner);
        EQUALS(entity.try_get<Framework::Networking::Replication::PublicState>()->values.contains("note"), false);
        STREQUALS(entity.try_get<Framework::Networking::Replication::OwnerState>()->values.at("note").text.c_str(), "private");

        Framework::Networking::Replication::StateBag::Set(entity, "note", text("secret"), Framework::Networking::Replication::StateScope::Server);
        EQUALS(entity.try_get<Framework::Networking::Replication::OwnerState>()->values.contains("note"), false);
        EQUALS(entity.try_get<Framework::Networking::Replication::PublicState>()->values.contains("note"), false);

        Framework::Networking::Replication::StateBag::Set(entity, "gone", text("soon"), Framework::Networking::Replication::StateScope::Owner);
        Framework::Networking::Replication::StateBag::Remove(entity, "gone");
        EQUALS(entity.try_get<Framework::Networking::Replication::OwnerState>()->values.contains("gone"), false);
    });

    IT("raises a change with the entity, the previous value and whether there was one", {
        const flecs::entity entity = make();
        const Framework::Networking::Replication::EntityId id          = Framework::Networking::Replication::IdOf(entity);
        std::vector<Framework::Networking::Replication::StateChange> seen;
        const Framework::Networking::Replication::StateChangeHandle handle = manager->AddStateChangeHandler({}, [&seen](const Framework::Networking::Replication::StateChange &change) {
            seen.push_back(change);
        });

        Framework::Networking::Replication::StateBag::Set(entity, "job", text("farmer"));
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        Framework::Networking::Replication::StateBag::Remove(entity, "job");
        manager->RemoveStateChangeHandler(handle);

        EQUALS(seen.size(), size_t(3));
        EQUALS(seen[0].entity, id);
        EQUALS(seen[0].hadPrevious, false);
        STREQUALS(seen[0].value.text.c_str(), "farmer");
        EQUALS(seen[1].hadPrevious, true);
        STREQUALS(seen[1].previous.text.c_str(), "farmer");
        STREQUALS(seen[1].value.text.c_str(), "blacksmith");
        EQUALS(seen[2].removed, true);
        STREQUALS(seen[2].previous.text.c_str(), "blacksmith");
        EQUALS(seen[2].value.type == Framework::Networking::Replication::StateValue::Type::Null, true);
    });

    IT("raises nothing for a write that changed nothing", {
        const flecs::entity entity = make();
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        size_t raised                  = 0;
        const Framework::Networking::Replication::StateChangeHandle handle = manager->AddStateChangeHandler({}, [&raised](const Framework::Networking::Replication::StateChange &) {
            ++raised;
        });
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        manager->RemoveStateChangeHandler(handle);
        EQUALS(raised, size_t(0));
    });

    IT("delivers only the key and the entity a subscription filtered on", {
        const flecs::entity watched = make();
        const flecs::entity other   = make();

        std::vector<std::string> byKey;
        Framework::Networking::Replication::StateChangeFilter keyFilter;
        keyFilter.key                    = "job";
        const Framework::Networking::Replication::StateChangeHandle keyed    = manager->AddStateChangeHandler(keyFilter, [&byKey](const Framework::Networking::Replication::StateChange &change) {
            byKey.push_back(change.key);
        });
        size_t byEntity = 0;
        Framework::Networking::Replication::StateChangeFilter entityFilter;
        entityFilter.entity              = Framework::Networking::Replication::IdOf(watched);
        const Framework::Networking::Replication::StateChangeHandle entityed = manager->AddStateChangeHandler(entityFilter, [&byEntity](const Framework::Networking::Replication::StateChange &) {
            ++byEntity;
        });
        size_t byBoth = 0;
        Framework::Networking::Replication::StateChangeFilter bothFilter;
        bothFilter.entity             = Framework::Networking::Replication::IdOf(watched);
        bothFilter.key                = "job";
        const Framework::Networking::Replication::StateChangeHandle both  = manager->AddStateChangeHandler(bothFilter, [&byBoth](const Framework::Networking::Replication::StateChange &) {
            ++byBoth;
        });

        Framework::Networking::Replication::StateBag::Set(watched, "job", text("blacksmith"));
        Framework::Networking::Replication::StateBag::Set(watched, "mood", text("cheerful"));
        Framework::Networking::Replication::StateBag::Set(other, "job", text("miller"));
        manager->RemoveStateChangeHandler(keyed);
        manager->RemoveStateChangeHandler(entityed);
        manager->RemoveStateChangeHandler(both);

        EQUALS(byKey.size(), size_t(2));
        EQUALS(byEntity, size_t(2));
        EQUALS(byBoth, size_t(1));
    });

    IT("stops delivering once a subscription is removed, and removes one twice harmlessly", {
        const flecs::entity entity     = make();
        size_t seen                    = 0;
        const Framework::Networking::Replication::StateChangeHandle handle = manager->AddStateChangeHandler({}, [&seen](const Framework::Networking::Replication::StateChange &) {
            ++seen;
        });
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        manager->RemoveStateChangeHandler(handle);
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("miller"));
        EQUALS(seen, size_t(1));
        manager->RemoveStateChangeHandler(handle);
    });

    IT("refuses an empty callback rather than handing out a handle", {
        EQUALS(manager->AddStateChangeHandler({}, nullptr) == Framework::Networking::Replication::kInvalidStateChangeHandle, true);
    });

    IT("honours a subscription that cancels itself while being dispatched", {
        const flecs::entity entity = make();
        size_t seen                = 0;
        Framework::Networking::Replication::StateChangeHandle handle {};
        handle = manager->AddStateChangeHandler({}, [&](const Framework::Networking::Replication::StateChange &) {
            ++seen;
            manager->RemoveStateChangeHandler(handle);
        });
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("miller"));
        EQUALS(seen, size_t(1));
    });

    IT("does not call a subscription added while a change is being dispatched", {
        const flecs::entity entity     = make();
        size_t late                    = 0;
        Framework::Networking::Replication::StateChangeHandle lateHandle   = Framework::Networking::Replication::kInvalidStateChangeHandle;
        const Framework::Networking::Replication::StateChangeHandle handle = manager->AddStateChangeHandler({}, [&](const Framework::Networking::Replication::StateChange &) {
            if (lateHandle == Framework::Networking::Replication::kInvalidStateChangeHandle) {
                lateHandle = manager->AddStateChangeHandler({}, [&late](const Framework::Networking::Replication::StateChange &) {
                    ++late;
                });
            }
        });
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("blacksmith"));
        EQUALS(late, size_t(0));
        Framework::Networking::Replication::StateBag::Set(entity, "job", text("miller"));
        EQUALS(late, size_t(1));
        manager->RemoveStateChangeHandler(handle);
        manager->RemoveStateChangeHandler(lateHandle);
    });

    IT("turns the projections a client receives into its bag, reporting each difference", {
        Framework::Networking::NetworkClient peer("127.0.0.1");
        auto *client = peer.GetReplicationManager();
        client->Init(peer.GetPeer(), false);
        client->Start();
        std::vector<Framework::Networking::Replication::StateChange> seen;
        const Framework::Networking::Replication::StateChangeHandle handle = client->AddStateChangeHandler({}, [&seen](const Framework::Networking::Replication::StateChange &change) {
            seen.push_back(change);
        });

        const flecs::entity entity = client->Flecs().entity();
        // What replication puts on a spawn names it here: the id falls back to the NetworkId component.
        entity.set<MafiaNet::ecs::NetworkId>({777});
        entity.set<Framework::Networking::Replication::PublicState>({{{"job", text("blacksmith")}, {"mood", text("calm")}}});
        EQUALS(seen.size(), size_t(2));
        STREQUALS(entity.try_get<Framework::Networking::Replication::StateBag>()->Get("job")->text.c_str(), "blacksmith");
        EQUALS(seen[0].entity, Framework::Networking::Replication::EntityId {777});

        // The owner's keys join them, and a key dropped from the public one goes.
        seen.clear();
        entity.set<Framework::Networking::Replication::OwnerState>({{{"cuffed", text("yes")}}});
        entity.set<Framework::Networking::Replication::PublicState>({{{"job", text("miller")}}});
        EQUALS(entity.try_get<Framework::Networking::Replication::StateBag>()->Has("cuffed"), true);
        EQUALS(entity.try_get<Framework::Networking::Replication::StateBag>()->Has("mood"), false);
        STREQUALS(entity.try_get<Framework::Networking::Replication::StateBag>()->Get("job")->text.c_str(), "miller");
        EQUALS(seen.size(), size_t(3));

        // Ownership lost: its keys go with it.
        seen.clear();
        entity.remove<Framework::Networking::Replication::OwnerState>();
        EQUALS(entity.try_get<Framework::Networking::Replication::StateBag>()->Has("cuffed"), false);
        EQUALS(seen.size(), size_t(1));
        EQUALS(seen.size() == 1 && seen[0].removed, true);

        // A client only receives: it cannot write.
        EQUALS(Framework::Networking::Replication::StateBag::Set(entity, "job", text("thief")) == Framework::Networking::Replication::StateBag::WriteResult::NotServer, true);

        client->RemoveStateChangeHandler(handle);
        client->Stop();
    });

    IT("round-trips every value type, and reads an unknown tag as null", {
        Framework::Networking::Replication::StateValue flag;
        flag.type    = Framework::Networking::Replication::StateValue::Type::Boolean;
        flag.boolean = true;
        Framework::Networking::Replication::StateValue document;
        document.type = Framework::Networking::Replication::StateValue::Type::Json;
        document.text = R"({"a":1})";
        const std::vector<Framework::Networking::Replication::StateValue> values = {Framework::Networking::Replication::StateValue {}, flag, number(42.5), text("Henry"), document};

        MafiaNet::BitStream bs;
        for (const Framework::Networking::Replication::StateValue &value : values) {
            value.Write(bs);
        }
        for (const Framework::Networking::Replication::StateValue &value : values) {
            Framework::Networking::Replication::StateValue read;
            EQUALS(read.Read(bs), true);
            EQUALS(read == value, true);
        }

        MafiaNet::BitStream unknown;
        unknown.Write(static_cast<uint8_t>(200));
        Framework::Networking::Replication::StateValue value;
        value.type = Framework::Networking::Replication::StateValue::Type::Number;
        EQUALS(value.Read(unknown), true);
        EQUALS(value.type == Framework::Networking::Replication::StateValue::Type::Null, true);

        MafiaNet::BitStream empty;
        EQUALS(Framework::Networking::Replication::StateValue {}.Read(empty), false);
    });
})
