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
    using Framework::Networking::Replication::EntityId;
    using Framework::Networking::Replication::OwnerState;
    using Framework::Networking::Replication::PublicState;
    using Framework::Networking::Replication::ServerId;
    using Framework::Networking::Replication::StateBag;
    using Framework::Networking::Replication::StateChange;
    using Framework::Networking::Replication::StateChangeFilter;
    using Framework::Networking::Replication::StateChangeHandle;
    using Framework::Networking::Replication::StateScope;
    using Framework::Networking::Replication::StateValue;

    auto text = [](const std::string &value) {
        StateValue out;
        out.type = StateValue::Type::String;
        out.text = value;
        return out;
    };
    auto number = [](double value) {
        StateValue out;
        out.type   = StateValue::Type::Number;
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
    auto bag = [](flecs::entity entity) -> const StateBag & {
        return *entity.try_get<StateBag>();
    };

    IT("stores and reads back a value", {
        const flecs::entity entity = make();
        EQUALS(StateBag::Set(entity, "job", text("blacksmith")) == StateBag::WriteResult::Applied, true);
        EQUALS(bag(entity).Has("job"), true);
        STREQUALS(bag(entity).Get("job")->text.c_str(), "blacksmith");
        EQUALS(bag(entity).Size(), size_t(1));
        EQUALS(bag(entity).ScopeOf("job") == StateScope::Broadcast, true);
    });

    IT("reads an unset key as nothing rather than as a default", {
        const flecs::entity entity = make();
        EQUALS(bag(entity).Get("missing") == nullptr, true);
        EQUALS(bag(entity).Has("missing"), false);
        EQUALS(bag(entity).Empty(), true);
    });

    IT("reports an unchanged write instead of resending it", {
        const flecs::entity entity = make();
        StateBag::Set(entity, "job", text("blacksmith"));
        EQUALS(StateBag::Set(entity, "job", text("blacksmith")) == StateBag::WriteResult::Unchanged, true);
    });

    IT("treats a scope change on the same value as a real change", {
        const flecs::entity entity = make();
        StateBag::Set(entity, "cuffed", text("yes"), StateScope::Broadcast);
        EQUALS(StateBag::Set(entity, "cuffed", text("yes"), StateScope::Owner) == StateBag::WriteResult::Applied, true);
        EQUALS(bag(entity).ScopeOf("cuffed") == StateScope::Owner, true);
    });

    IT("refuses a write on a world that is not a running server", {
        TestWorld::Server stopped(false);
        const flecs::entity entity = stopped.Entity(stopped.Make());
        EQUALS(StateBag::Set(entity, "job", text("x")) == StateBag::WriteResult::NotServer, true);
        EQUALS(StateBag::Remove(entity, "job"), false);
        EQUALS(entity.try_get<StateBag>()->Empty(), true);
    });

    IT("refuses a key longer than the limit, and an empty one", {
        const flecs::entity entity = make();
        const std::string key(StateBag::kMaxKeyLength + 1, 'k');
        EQUALS(StateBag::Set(entity, key, text("x")) == StateBag::WriteResult::KeyTooLong, true);
        EQUALS(bag(entity).Has(key), false);
        EQUALS(StateBag::Set(entity, "", text("x")) == StateBag::WriteResult::KeyTooLong, true);
        EQUALS(StateBag::Set(entity, std::string(StateBag::kMaxKeyLength, 'k'), text("x")) == StateBag::WriteResult::Applied, true);
    });

    IT("refuses a value larger than the limit", {
        const flecs::entity entity = make();
        EQUALS(StateBag::Set(entity, "blob", text(std::string(StateBag::kMaxValueBytes + 1, 'v'))) == StateBag::WriteResult::ValueTooLarge, true);
        EQUALS(bag(entity).Has("blob"), false);
    });

    IT("refuses a new key once the bag is full but still updates an existing one", {
        const flecs::entity entity = make();
        for (size_t i = 0; i < StateBag::kMaxKeys; ++i) {
            StateBag::Set(entity, "k" + std::to_string(i), number(static_cast<double>(i)));
        }
        EQUALS(bag(entity).Size(), StateBag::kMaxKeys);
        EQUALS(StateBag::Set(entity, "overflow", number(1.0)) == StateBag::WriteResult::TooManyKeys, true);
        EQUALS(StateBag::Set(entity, "k0", number(99.0)) == StateBag::WriteResult::Applied, true);
    });

    IT("removes a key and reports whether there was one", {
        const flecs::entity entity = make();
        StateBag::Set(entity, "job", text("blacksmith"));
        EQUALS(StateBag::Remove(entity, "job"), true);
        EQUALS(bag(entity).Has("job"), false);
        EQUALS(StateBag::Remove(entity, "job"), false);
    });

    IT("lists keys in a stable order", {
        const flecs::entity entity = make();
        StateBag::Set(entity, "zulu", number(1.0));
        StateBag::Set(entity, "alpha", number(2.0));
        StateBag::Set(entity, "mike", number(3.0));

        const std::vector<std::string> keys = bag(entity).Keys();
        EQUALS(keys.size(), size_t(3));
        STREQUALS(keys[0].c_str(), "alpha");
        STREQUALS(keys[1].c_str(), "mike");
        STREQUALS(keys[2].c_str(), "zulu");
    });

    IT("projects each key into the component of its audience, and a Server key into none", {
        const flecs::entity entity = make();
        StateBag::Set(entity, "job", text("blacksmith"), StateScope::Broadcast);
        StateBag::Set(entity, "cuffed", text("yes"), StateScope::Owner);
        StateBag::Set(entity, "secret", text("hidden"), StateScope::Server);

        const PublicState *pub = entity.try_get<PublicState>();
        const OwnerState *own  = entity.try_get<OwnerState>();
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
        StateBag::Set(entity, "note", text("public"), StateScope::Broadcast);
        StateBag::Set(entity, "note", text("private"), StateScope::Owner);
        EQUALS(entity.try_get<PublicState>()->values.contains("note"), false);
        STREQUALS(entity.try_get<OwnerState>()->values.at("note").text.c_str(), "private");

        StateBag::Set(entity, "note", text("secret"), StateScope::Server);
        EQUALS(entity.try_get<OwnerState>()->values.contains("note"), false);
        EQUALS(entity.try_get<PublicState>()->values.contains("note"), false);

        StateBag::Set(entity, "gone", text("soon"), StateScope::Owner);
        StateBag::Remove(entity, "gone");
        EQUALS(entity.try_get<OwnerState>()->values.contains("gone"), false);
    });

    IT("raises a change with the entity, the previous value and whether there was one", {
        const flecs::entity entity = make();
        const EntityId id          = entity.try_get<ServerId>()->value;
        std::vector<StateChange> seen;
        const StateChangeHandle handle = manager->AddStateChangeHandler({}, [&seen](const StateChange &change) {
            seen.push_back(change);
        });

        StateBag::Set(entity, "job", text("farmer"));
        StateBag::Set(entity, "job", text("blacksmith"));
        StateBag::Remove(entity, "job");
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
        EQUALS(seen[2].value.type == StateValue::Type::Null, true);
    });

    IT("raises nothing for a write that changed nothing", {
        const flecs::entity entity = make();
        StateBag::Set(entity, "job", text("blacksmith"));
        size_t raised                  = 0;
        const StateChangeHandle handle = manager->AddStateChangeHandler({}, [&raised](const StateChange &) {
            ++raised;
        });
        StateBag::Set(entity, "job", text("blacksmith"));
        manager->RemoveStateChangeHandler(handle);
        EQUALS(raised, size_t(0));
    });

    IT("delivers only the key and the entity a subscription filtered on", {
        const flecs::entity watched = make();
        const flecs::entity other   = make();

        std::vector<std::string> byKey;
        StateChangeFilter keyFilter;
        keyFilter.key                    = "job";
        const StateChangeHandle keyed    = manager->AddStateChangeHandler(keyFilter, [&byKey](const StateChange &change) {
            byKey.push_back(change.key);
        });
        size_t byEntity = 0;
        StateChangeFilter entityFilter;
        entityFilter.entity              = watched.try_get<ServerId>()->value;
        const StateChangeHandle entityed = manager->AddStateChangeHandler(entityFilter, [&byEntity](const StateChange &) {
            ++byEntity;
        });
        size_t byBoth = 0;
        StateChangeFilter bothFilter;
        bothFilter.entity             = watched.try_get<ServerId>()->value;
        bothFilter.key                = "job";
        const StateChangeHandle both  = manager->AddStateChangeHandler(bothFilter, [&byBoth](const StateChange &) {
            ++byBoth;
        });

        StateBag::Set(watched, "job", text("blacksmith"));
        StateBag::Set(watched, "mood", text("cheerful"));
        StateBag::Set(other, "job", text("miller"));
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
        const StateChangeHandle handle = manager->AddStateChangeHandler({}, [&seen](const StateChange &) {
            ++seen;
        });
        StateBag::Set(entity, "job", text("blacksmith"));
        manager->RemoveStateChangeHandler(handle);
        StateBag::Set(entity, "job", text("miller"));
        EQUALS(seen, size_t(1));
        manager->RemoveStateChangeHandler(handle);
    });

    IT("refuses an empty callback rather than handing out a handle", {
        EQUALS(manager->AddStateChangeHandler({}, nullptr) == Framework::Networking::Replication::kInvalidStateChangeHandle, true);
    });

    IT("honours a subscription that cancels itself while being dispatched", {
        const flecs::entity entity = make();
        size_t seen                = 0;
        StateChangeHandle handle {};
        handle = manager->AddStateChangeHandler({}, [&](const StateChange &) {
            ++seen;
            manager->RemoveStateChangeHandler(handle);
        });
        StateBag::Set(entity, "job", text("blacksmith"));
        StateBag::Set(entity, "job", text("miller"));
        EQUALS(seen, size_t(1));
    });

    IT("does not call a subscription added while a change is being dispatched", {
        const flecs::entity entity     = make();
        size_t late                    = 0;
        StateChangeHandle lateHandle   = Framework::Networking::Replication::kInvalidStateChangeHandle;
        const StateChangeHandle handle = manager->AddStateChangeHandler({}, [&](const StateChange &) {
            if (lateHandle == Framework::Networking::Replication::kInvalidStateChangeHandle) {
                lateHandle = manager->AddStateChangeHandler({}, [&late](const StateChange &) {
                    ++late;
                });
            }
        });
        StateBag::Set(entity, "job", text("blacksmith"));
        EQUALS(late, size_t(0));
        StateBag::Set(entity, "job", text("miller"));
        EQUALS(late, size_t(1));
        manager->RemoveStateChangeHandler(handle);
        manager->RemoveStateChangeHandler(lateHandle);
    });

    IT("turns the projections a client receives into its bag, reporting each difference", {
        Framework::Networking::NetworkClient peer("127.0.0.1");
        auto *client = peer.GetReplicationManager();
        client->Init(peer.GetPeer(), false);
        client->Start();
        std::vector<StateChange> seen;
        const StateChangeHandle handle = client->AddStateChangeHandler({}, [&seen](const StateChange &change) {
            seen.push_back(change);
        });

        const flecs::entity entity = client->Flecs().entity();
        entity.set<ServerId>({777});
        entity.set<PublicState>({{{"job", text("blacksmith")}, {"mood", text("calm")}}});
        EQUALS(seen.size(), size_t(2));
        STREQUALS(entity.try_get<StateBag>()->Get("job")->text.c_str(), "blacksmith");
        EQUALS(seen[0].entity, EntityId {777});

        // The owner's keys join them, and a key dropped from the public one goes.
        seen.clear();
        entity.set<OwnerState>({{{"cuffed", text("yes")}}});
        entity.set<PublicState>({{{"job", text("miller")}}});
        EQUALS(entity.try_get<StateBag>()->Has("cuffed"), true);
        EQUALS(entity.try_get<StateBag>()->Has("mood"), false);
        STREQUALS(entity.try_get<StateBag>()->Get("job")->text.c_str(), "miller");
        EQUALS(seen.size(), size_t(3));

        // Ownership lost: its keys go with it.
        seen.clear();
        entity.remove<OwnerState>();
        EQUALS(entity.try_get<StateBag>()->Has("cuffed"), false);
        EQUALS(seen.size(), size_t(1));
        EQUALS(seen.size() == 1 && seen[0].removed, true);

        // A client only receives: it cannot write.
        EQUALS(StateBag::Set(entity, "job", text("thief")) == StateBag::WriteResult::NotServer, true);

        client->RemoveStateChangeHandler(handle);
        client->Stop();
    });

    IT("round-trips every value type, and reads an unknown tag as null", {
        StateValue flag;
        flag.type    = StateValue::Type::Boolean;
        flag.boolean = true;
        StateValue document;
        document.type = StateValue::Type::Json;
        document.text = R"({"a":1})";
        const std::vector<StateValue> values = {StateValue {}, flag, number(42.5), text("Henry"), document};

        MafiaNet::BitStream bs;
        for (const StateValue &value : values) {
            value.Write(bs);
        }
        for (const StateValue &value : values) {
            StateValue read;
            EQUALS(read.Read(bs), true);
            EQUALS(read == value, true);
        }

        MafiaNet::BitStream unknown;
        unknown.Write(static_cast<uint8_t>(200));
        StateValue value;
        value.type = StateValue::Type::Number;
        EQUALS(value.Read(unknown), true);
        EQUALS(value.type == StateValue::Type::Null, true);

        MafiaNet::BitStream empty;
        EQUALS(StateValue {}.Read(empty), false);
    });
})
