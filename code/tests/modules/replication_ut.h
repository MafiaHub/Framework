/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "connection_admission_ut.h"
#include "networking/replication/client_entities.h"
#include "networking/replication/components.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/state_bag.h"
#include "networking/replication/world.h"

#include <glm/glm.hpp>
#include <mafianet/delegation.h>
#include <mafianet/ecs.h>

#include <cmath>
#include <optional>
#include <vector>

// The Framework's components and ReplicationManager's model on top of MafiaNet's replication: first on a
// server with no network, then end to end over loopback, a server and a client in this process.
namespace ReplicationTest {
    using namespace Framework::Networking::Replication;

    // Server-written, as a game's health would be.
    struct Health {
        uint32_t value = 100;
    };
    // Written by the owning client.
    struct Input {
        uint32_t presses = 0;
    };
    struct Walker final {
        static constexpr const char *kTypeName = "Test::Replication::Walker";
        static void RegisterComponents(flecs::world &world) {
            world.component<Health>().set(MafiaNet::ecs::Replicate {}).set(MafiaNet::ecs::Codec::Bytes<Health>());
            world.component<Input>().set(MafiaNet::ecs::Replicate {MafiaNet::ecs::Audience::All, MafiaNet::ecs::Writer::Owner}).set(MafiaNet::ecs::Codec::Bytes<Input>());
        }
        static void Init(flecs::entity entity) {
            entity.set<Health>({});
            entity.set<Input>({});
        }
    };

    // A loopback server with one connected client whose replication runs.
    struct Loopback final {
        ConnectionAdmissionRig rig;
        Framework::Networking::NetworkServer *server = nullptr;
        ReplicationManager *replication              = nullptr;

        Loopback() {
            EntityRegistry::Get().Register<Walker>();
            rig.StartServer(false);
            server      = rig.server.get();
            replication = server->GetReplicationManager();
            replication->Start();
        }

        bool Connect() {
            return rig.port != 0 && rig.Connect("") && rig.PumpUntil([this] {
                return replication->HasConnection(ClientGuid());
            });
        }

        MafiaNet::PeerGuid ClientGuid() const {
            return MafiaNet::ToPeerGuid(rig.client->GetPeer()->GetMyGUID());
        }
        ReplicationManager *Client() const {
            return rig.client->GetReplicationManager();
        }
        flecs::entity OnClient(EntityId id) const {
            return ClientEntities(*Client()).Find(id);
        }
    };
} // namespace ReplicationTest

MODULE(replication, {
    using namespace ReplicationTest;

    IT("admits a viewer by its filter: only, except and the followed player", {
        const MafiaNet::PeerGuid a = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(1));
        const MafiaNet::PeerGuid b = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(2));
        const MafiaNet::PeerGuid c = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(3));

        ViewerFilter open;
        EQUALS(open.Open(), true);
        EQUALS(open.Admits(a), true);

        ViewerFilter except;
        except.except.push_back(b);
        EQUALS(except.Open(), false);
        EQUALS(except.Admits(a), true);
        EQUALS(except.Admits(b), false);

        ViewerFilter only;
        only.only = std::vector<MafiaNet::PeerGuid> {a, b};
        EQUALS(only.Admits(a) && only.Admits(b), true);
        EQUALS(only.Admits(c), false);
        // Set and empty is nobody, which is not open.
        ViewerFilter nobody;
        nobody.only.emplace();
        EQUALS(nobody.Open(), false);
        EQUALS(nobody.Admits(a), false);

        // Except wins over only, and the followed player is kept out apart from except.
        only.except.push_back(b);
        EQUALS(only.Admits(b), false);
        ViewerFilter followed;
        followed.exceptFollowed = c;
        EQUALS(followed.Open(), false);
        EQUALS(followed.Admits(c), false);
        EQUALS(followed.Admits(a), true);
        EQUALS(followed == followed, true);
        EQUALS(followed == open, false);
    });

    IT("interpolates a transform along the short arc, and keeps going past the ends", {
        Transform from;
        Transform to;
        to.position = glm::vec3(10.0f, 0.0f, -4.0f);
        to.velocity = glm::vec3(2.0f, 0.0f, 0.0f);
        to.rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));

        const Transform half = LerpTransform(from, to, 0.5f);
        EQUALS(half.position == glm::vec3(5.0f, 0.0f, -2.0f), true);
        EQUALS(half.velocity == glm::vec3(1.0f, 0.0f, 0.0f), true);
        EQUALS(std::abs(glm::length(half.rotation) - 1.0f) < 1e-5f, true);
        EQUALS(std::abs(glm::angle(half.rotation) - glm::radians(45.0f)) < 1e-3f, true);

        EQUALS(LerpTransform(from, to, 0.0f).position == from.position, true);
        EQUALS(LerpTransform(from, to, 1.0f).position == to.position, true);
        EQUALS(LerpTransform(from, to, 1.5f).position == glm::vec3(15.0f, 0.0f, -6.0f), true);

        // The same rotation written with the other sign is no rotation at all.
        Transform flipped;
        flipped.rotation = -from.rotation;
        EQUALS(std::abs(glm::angle(LerpTransform(from, flipped, 0.5f).rotation)) < 1e-3f, true);
    });

    IT("moves an entity between virtual worlds, and turns delegation on and off, through the manager", {
        TestWorld::Server server;
        ReplicationManager *manager = server.manager;
        const EntityId id           = server.Make<Walker>();

        manager->SetVirtualWorld(id, 7);
        EQUALS(server.Entity(id).try_get<Streaming>()->dimension, MafiaNet::VirtualWorldId {7});

        manager->SetDelegation(id, MafiaNet::DelegationPolicy {});
        EQUALS(server.Entity(id).has<MafiaNet::ecs::Delegated>(), true);
        manager->SetDelegation(id, std::nullopt);
        EQUALS(server.Entity(id).has<MafiaNet::ecs::Delegated>(), false);

        // Ids that name nothing are ignored.
        manager->SetVirtualWorld(id + 1000, 3);
        manager->SetDelegation(id + 1000, MafiaNet::DelegationPolicy {});
        EQUALS(server.world.Exists(id + 1000), false);
    });

    IT("keeps an entity the server's when the client it is handed to is not connected", {
        TestWorld::Server server;
        ReplicationManager *manager   = server.manager;
        const EntityId id             = server.Make<Walker>();
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(55));
        int changes                   = 0;
        manager->SetOnOwnerChanged([&](EntityId, MafiaNet::PeerGuid, MafiaNet::PeerGuid) {
            ++changes;
        });

        EQUALS(manager->SetOwner(id, guid), false);
        EQUALS(manager->GetOwner(id) == MafiaNet::UNASSIGNED_PEER_GUID, true);
        EQUALS(IsLocallyOwned(server.Entity(id)), true);
        // Back to the server, which it already is: done, and nothing changed.
        EQUALS(manager->SetOwner(id, MafiaNet::UNASSIGNED_PEER_GUID), true);
        EQUALS(manager->SetOwner(id + 1000, MafiaNet::UNASSIGNED_PEER_GUID), false);
        EQUALS(changes, 0);
        // Nothing to correct on an unowned entity.
        manager->ForceState(id);
        EQUALS(server.Entity(id).has<MafiaNet::ecs::CorrectOwner>(), false);
        EQUALS(manager->StreamingPeers(id).empty(), true);
        EQUALS(manager->HasConnection(guid), false);
    });

    IT("refuses to create entities on a client", {
        Framework::Networking::NetworkClient peer("127.0.0.1");
        ReplicationManager *client = peer.GetReplicationManager();
        client->Init(peer.GetPeer(), false);
        EntityRegistry::Get().Register<Walker>();
        EQUALS(static_cast<bool>(client->GetWorld().Create<Walker>()), false);
        EQUALS(client->GetWorld().Destroy(1), false);
        EQUALS(client->IsServer(), false);
    });

    IT("spawns an entity on a client with its id, its type and its components, and despawns it", {
        Loopback net;
        EQUALS(net.Connect(), true);
        World &world      = net.replication->GetWorld();
        EntityId walkerId = 0;
        {
            auto walker = world.Create<Walker>();
            walker.Modify<Transform>([](Transform &transform) {
                transform.position = glm::vec3(3.0f, 4.0f, 5.0f);
            });
            walker.Set(Health {42});
            walkerId = walker.Id();
        }
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(walkerId));
        }),
            true);
        const flecs::entity copy = net.OnClient(walkerId);
        EQUALS(copy.try_get<ServerId>()->value, walkerId);
        EQUALS(IsEntityOfType<Walker>(copy), true);
        EQUALS(static_cast<bool>(ClientEntities(*net.Client()).Get<Walker>(walkerId)), true);
        EQUALS(copy.try_get<Health>()->value, 42u);
        EQUALS(copy.try_get<Transform>()->position == glm::vec3(3.0f, 4.0f, 5.0f), true);
        EQUALS(IsLocallyOwned(copy), false);

        // A server write reaches it.
        world.Write<Walker>(walkerId).Set(Health {7});
        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity again = net.OnClient(walkerId);
            return again && again.try_get<Health>()->value == 7u;
        }),
            true);

        // A broadcast key of its bag too, and an owner key does not.
        {
            auto walker = world.Write<Walker>(walkerId);
            StateValue value;
            value.type = StateValue::Type::String;
            value.text = "blacksmith";
            StateBag::Set(walker.Entity(), "job", value);
            StateBag::Set(walker.Entity(), "secret", value, StateScope::Owner);
        }
        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity again = net.OnClient(walkerId);
            const StateBag *bag       = again ? again.try_get<StateBag>() : nullptr;
            return bag != nullptr && bag->Has("job");
        }),
            true);
        EQUALS(net.OnClient(walkerId).try_get<StateBag>()->Has("secret"), false);

        EQUALS(world.Destroy(walkerId), true);
        EQUALS(net.rig.PumpUntil([&] {
            return !net.OnClient(walkerId);
        }),
            true);
    });

    IT("hands control to a client, which then writes its owner components back", {
        Loopback net;
        EQUALS(net.Connect(), true);
        World &world      = net.replication->GetWorld();
        EntityId walkerId = 0;
        {
            auto walker = world.Create<Walker>();
            walkerId    = walker.Id();
        }
        EQUALS(net.replication->SetOwner(walkerId, net.ClientGuid()), true);
        EQUALS(net.replication->GetOwner(walkerId) == net.ClientGuid(), true);
        EQUALS(IsLocallyOwned(net.rig.server->GetReplicationManager()->GetWorld().Find(walkerId)), false);
        net.replication->SetViewer(net.ClientGuid(), walkerId);

        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity copy = net.OnClient(walkerId);
            return copy && copy.has<MafiaNet::ecs::Controlled>();
        }),
            true);
        const flecs::entity copy = net.OnClient(walkerId);
        EQUALS(IsLocallyOwned(copy), true);
        EQUALS(copy.try_get<Ownership>()->owner == net.ClientGuid(), true);
        EQUALS(copy.try_get<Avatar>() != nullptr && copy.try_get<Avatar>()->player == net.ClientGuid(), true);

        copy.set<Input>({3});
        copy.ensure<Transform>().position = glm::vec3(1.0f, 2.0f, 3.0f);
        copy.modified<Transform>();
        EQUALS(net.rig.PumpUntil([&] {
            const auto walker = world.Read<Walker>(walkerId);
            return walker && walker.Get<Input>()->presses == 3u && walker.Get<Transform>()->position == glm::vec3(1.0f, 2.0f, 3.0f);
        }),
            true);

        // Back to the server: the client loses control.
        EQUALS(net.replication->SetOwner(walkerId, MafiaNet::UNASSIGNED_PEER_GUID), true);
        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity again = net.OnClient(walkerId);
            return again && !again.has<MafiaNet::ecs::Controlled>();
        }),
            true);
    });

    IT("hides an entity from a client its viewer filter does not admit, and shows it again", {
        Loopback net;
        EQUALS(net.Connect(), true);
        World &world  = net.replication->GetWorld();
        EntityId prop = 0;
        {
            prop = world.Create<Walker>().Id();
        }
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(prop));
        }),
            true);

        ViewerFilter filter;
        filter.except.push_back(net.ClientGuid());
        net.replication->SetViewerFilter(prop, filter);
        EQUALS(net.rig.PumpUntil([&] {
            return !net.OnClient(prop);
        }),
            true);
        EQUALS(net.replication->StreamingPeers(prop).empty(), true);

        net.replication->SetViewerFilter(prop, ViewerFilter {});
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(prop));
        }),
            true);
    });
});
