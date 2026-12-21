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
#include "logging/logger.h"
#include "networking/replication/client_entities.h"
#include "networking/replication/components.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/state_bag.h"
#include "networking/replication/world.h"

#include <glm/glm.hpp>
#include <mafianet/delegation.h>
#include <mafianet/ecs.h>

#include <spdlog/sinks/ringbuffer_sink.h>

#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <optional>
#include <vector>

// The Framework's components and ReplicationManager's model on top of MafiaNet's replication: first on a
// server with no network, then end to end over loopback, a server and a client in this process.
namespace ReplicationTest {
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
        Framework::Networking::Replication::ReplicationManager *replication              = nullptr;

        Loopback() {
            Framework::Networking::Replication::EntityRegistry::Get().Register<Walker>();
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
        Framework::Networking::Replication::ReplicationManager *Client() const {
            return rig.client->GetReplicationManager();
        }
        flecs::entity OnClient(Framework::Networking::Replication::EntityId id) const {
            return Framework::Networking::Replication::ClientEntities(*Client()).Find(id);
        }
    };
} // namespace ReplicationTest

#ifndef FW_REPLICATION_RIGS_ONLY

MODULE(replication, {
    IT("admits a viewer by its filter: only, except and the followed player", {
        const MafiaNet::PeerGuid a = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(1));
        const MafiaNet::PeerGuid b = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(2));
        const MafiaNet::PeerGuid c = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(3));

        Framework::Networking::Replication::ViewerFilter open;
        EQUALS(open.Open(), true);
        EQUALS(open.Admits(a), true);

        Framework::Networking::Replication::ViewerFilter except;
        except.except.push_back(b);
        EQUALS(except.Open(), false);
        EQUALS(except.Admits(a), true);
        EQUALS(except.Admits(b), false);

        Framework::Networking::Replication::ViewerFilter only;
        only.only = std::vector<MafiaNet::PeerGuid> {a, b};
        EQUALS(only.Admits(a) && only.Admits(b), true);
        EQUALS(only.Admits(c), false);
        // Set and empty is nobody, which is not open.
        Framework::Networking::Replication::ViewerFilter nobody;
        nobody.only.emplace();
        EQUALS(nobody.Open(), false);
        EQUALS(nobody.Admits(a), false);

        // Except wins over only, and the followed player is kept out apart from except.
        only.except.push_back(b);
        EQUALS(only.Admits(b), false);
        Framework::Networking::Replication::ViewerFilter followed;
        followed.exceptFollowed = c;
        EQUALS(followed.Open(), false);
        EQUALS(followed.Admits(c), false);
        EQUALS(followed.Admits(a), true);
        EQUALS(followed == followed, true);
        EQUALS(followed == open, false);
    });

    IT("names a server system put in MafiaNet's send phase, which a server does not run", {
        const auto logger = Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING, false);
        const auto logs   = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8);
        logs->set_pattern("%v");
        struct RestoreLogger {
            std::shared_ptr<spdlog::logger> logger;
            spdlog::level::level_enum level;
            ~RestoreLogger() {
                logger->sinks().pop_back();
                logger->set_level(level);
            }
        } restoreLogger {logger, logger->level()};
        logger->sinks().push_back(logs);
        logger->set_level(spdlog::level::trace);
        const auto named = [&](const char *what) {
            for (const std::string &line : logs->last_formatted()) {
                if (line.find(what) != std::string::npos) {
                    return true;
                }
            }
            return false;
        };

        // MafiaNet's own system of the phase is the one Update() stands in for: nothing to say.
        {
            TestWorld::Server server;
            EQUALS(named("SendPhase"), false);
        }
        int ran = 0;
        TestWorld::Server server(false);
        server.manager->RegisterProtocol([&ran](flecs::world &world) {
            world.system("Test::AfterTheSend").kind<MafiaNet::ecs::SendPhase>().run([&ran](flecs::iter &) {
                ++ran;
            });
            world.system("Test::BeforeTheSend").kind(flecs::OnStore).run([&ran](flecs::iter &) {
                ran += 100;
            });
        });
        server.manager->Start();
        EQUALS(named("Test::AfterTheSend"), true);
        EQUALS(named("Test::BeforeTheSend"), false);
        server.manager->Update();
        EQUALS(ran, 100);
    });

    IT("runs what a pass put off again after a pass that threw", {
        TestWorld::Server server;
        bool fail = true;
        int taken = 0;
        server.manager->SetAroundSend(
            [&] {
                if (fail) {
                    throw std::runtime_error("before the send");
                }
            },
            [&] {
                ++taken;
            });
        bool threw = false;
        try {
            server.manager->Update();
        } catch (const std::runtime_error &) {
            threw = true;
        }
        EQUALS(threw, true);
        // Nothing was given up, so nothing is taken back; and this thread is not left holding back what it puts off.
        EQUALS(taken, 0);
        bool ran = false;
        Framework::Networking::Replication::World::WhenNoneHeld([&ran] {
            ran = true;
        });
        EQUALS(ran, true);
        EQUALS(server.world.HeldByThisThread(), false);

        fail = false;
        server.manager->Update();
        EQUALS(taken, 1);
    });

    IT("interpolates a transform along the short arc, and keeps going past the ends", {
        Framework::Networking::Replication::Transform from;
        Framework::Networking::Replication::Transform to;
        to.position = glm::vec3(10.0f, 0.0f, -4.0f);
        to.velocity = glm::vec3(2.0f, 0.0f, 0.0f);
        to.rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));

        const Framework::Networking::Replication::Transform half = LerpTransform(from, to, 0.5f);
        EQUALS(half.position == glm::vec3(5.0f, 0.0f, -2.0f), true);
        EQUALS(half.velocity == glm::vec3(1.0f, 0.0f, 0.0f), true);
        EQUALS(std::abs(glm::length(half.rotation) - 1.0f) < 1e-5f, true);
        EQUALS(std::abs(glm::angle(half.rotation) - glm::radians(45.0f)) < 1e-3f, true);

        EQUALS(LerpTransform(from, to, 0.0f).position == from.position, true);
        EQUALS(LerpTransform(from, to, 1.0f).position == to.position, true);
        EQUALS(LerpTransform(from, to, 1.5f).position == glm::vec3(15.0f, 0.0f, -6.0f), true);

        // The same rotation written with the other sign is no rotation at all.
        Framework::Networking::Replication::Transform flipped;
        flipped.rotation = -from.rotation;
        EQUALS(std::abs(glm::angle(LerpTransform(from, flipped, 0.5f).rotation)) < 1e-3f, true);
    });

    IT("moves an entity between virtual worlds, and turns delegation on and off, through the manager", {
        TestWorld::Server server;
        Framework::Networking::Replication::ReplicationManager *manager = server.manager;
        const Framework::Networking::Replication::EntityId id           = server.Make<ReplicationTest::Walker>();

        manager->SetVirtualWorld(id, 7);
        EQUALS(server.Entity(id).try_get<Framework::Networking::Replication::Streaming>()->dimension, MafiaNet::VirtualWorldId {7});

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
        Framework::Networking::Replication::ReplicationManager *manager   = server.manager;
        const Framework::Networking::Replication::EntityId id             = server.Make<ReplicationTest::Walker>();
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(55));
        int changes                   = 0;
        manager->SetOnOwnerChanged([&](Framework::Networking::Replication::EntityId, MafiaNet::PeerGuid, MafiaNet::PeerGuid) {
            ++changes;
        });

        EQUALS(manager->SetOwner(id, guid), false);
        EQUALS(manager->GetOwner(id) == MafiaNet::UNASSIGNED_PEER_GUID, true);
        EQUALS(Framework::Networking::Replication::IsLocallyOwned(server.Entity(id)), true);
        // Back to the server, which it already is: done, and nothing changed.
        EQUALS(manager->SetOwner(id, MafiaNet::UNASSIGNED_PEER_GUID), true);
        EQUALS(manager->SetOwner(id + 1000, MafiaNet::UNASSIGNED_PEER_GUID), false);
        EQUALS(changes, 0);
        // Nothing to correct on an unowned entity.
        manager->ForceState(id);
        EQUALS(server.Entity(id).has<MafiaNet::ecs::CorrectOwner>(), false);
        EQUALS(manager->HasConnection(guid), false);
    });

    IT("refuses to create entities on a client", {
        Framework::Networking::NetworkClient peer("127.0.0.1");
        Framework::Networking::Replication::ReplicationManager *client = peer.GetReplicationManager();
        client->Init(peer.GetPeer(), false);
        Framework::Networking::Replication::EntityRegistry::Get().Register<ReplicationTest::Walker>();
        EQUALS(static_cast<bool>(client->GetWorld().Create<ReplicationTest::Walker>()), false);
        EQUALS(client->GetWorld().Destroy(1), false);
        EQUALS(client->IsServer(), false);
    });

    IT("spawns an entity on a client with its id, its type and its components, and despawns it", {
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Networking::Replication::World &world      = net.replication->GetWorld();
        Framework::Networking::Replication::EntityId walkerId = 0;
        {
            auto walker = world.Create<ReplicationTest::Walker>();
            walker.Modify<Framework::Networking::Replication::Transform>([](Framework::Networking::Replication::Transform &transform) {
                transform.position = glm::vec3(3.0f, 4.0f, 5.0f);
            });
            walker.Set(ReplicationTest::Health {42});
            walkerId = walker.Id();
        }
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(walkerId));
        }),
            true);
        const flecs::entity copy = net.OnClient(walkerId);
        EQUALS(Framework::Networking::Replication::IdOf(copy), walkerId);
        EQUALS(Framework::Networking::Replication::IsEntityOfType<ReplicationTest::Walker>(copy), true);
        EQUALS(static_cast<bool>(Framework::Networking::Replication::ClientEntities(*net.Client()).Get<ReplicationTest::Walker>(walkerId)), true);
        EQUALS(copy.try_get<ReplicationTest::Health>()->value, 42u);
        EQUALS(copy.try_get<Framework::Networking::Replication::Transform>()->position == glm::vec3(3.0f, 4.0f, 5.0f), true);
        EQUALS(Framework::Networking::Replication::IsLocallyOwned(copy), false);

        // A server write reaches it.
        world.Write<ReplicationTest::Walker>(walkerId).Set(ReplicationTest::Health {7});
        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity again = net.OnClient(walkerId);
            return again && again.try_get<ReplicationTest::Health>()->value == 7u;
        }),
            true);

        // A broadcast key of its bag too, and an owner key does not.
        {
            auto walker = world.Write<ReplicationTest::Walker>(walkerId);
            Framework::Networking::Replication::StateValue value;
            value.type = Framework::Networking::Replication::StateValue::Type::String;
            value.text = "blacksmith";
            Framework::Networking::Replication::StateBag::Set(walker.Entity(), "job", value);
            Framework::Networking::Replication::StateBag::Set(walker.Entity(), "secret", value, Framework::Networking::Replication::StateScope::Owner);
        }
        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity again = net.OnClient(walkerId);
            const Framework::Networking::Replication::StateBag *bag       = again ? again.try_get<Framework::Networking::Replication::StateBag>() : nullptr;
            return bag != nullptr && bag->Has("job");
        }),
            true);
        EQUALS(net.OnClient(walkerId).try_get<Framework::Networking::Replication::StateBag>()->Has("secret"), false);

        EQUALS(world.Destroy(walkerId), true);
        EQUALS(net.rig.PumpUntil([&] {
            return !net.OnClient(walkerId);
        }),
            true);
    });

    IT("hands control to a client, which then writes its owner components back", {
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Networking::Replication::World &world      = net.replication->GetWorld();
        Framework::Networking::Replication::EntityId walkerId = 0;
        {
            auto walker = world.Create<ReplicationTest::Walker>();
            walkerId    = walker.Id();
        }
        EQUALS(net.replication->SetOwner(walkerId, net.ClientGuid()), true);
        EQUALS(net.replication->GetOwner(walkerId) == net.ClientGuid(), true);
        EQUALS(Framework::Networking::Replication::IsLocallyOwned(net.rig.server->GetReplicationManager()->GetWorld().Find(walkerId)), false);
        net.replication->SetViewer(net.ClientGuid(), walkerId);

        EQUALS(net.rig.PumpUntil([&] {
            const flecs::entity copy = net.OnClient(walkerId);
            return copy && copy.has<MafiaNet::ecs::Controlled>();
        }),
            true);
        const flecs::entity copy = net.OnClient(walkerId);
        EQUALS(Framework::Networking::Replication::IsLocallyOwned(copy), true);
        EQUALS(copy.try_get<Framework::Networking::Replication::Ownership>()->owner == net.ClientGuid(), true);
        EQUALS(copy.try_get<Framework::Networking::Replication::Avatar>() != nullptr && copy.try_get<Framework::Networking::Replication::Avatar>()->player == net.ClientGuid(), true);

        copy.set<ReplicationTest::Input>({3});
        copy.ensure<Framework::Networking::Replication::Transform>().position = glm::vec3(1.0f, 2.0f, 3.0f);
        copy.modified<Framework::Networking::Replication::Transform>();
        EQUALS(net.rig.PumpUntil([&] {
            const auto walker = world.Read<ReplicationTest::Walker>(walkerId);
            return walker && walker.Get<ReplicationTest::Input>()->presses == 3u && walker.Get<Framework::Networking::Replication::Transform>()->position == glm::vec3(1.0f, 2.0f, 3.0f);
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
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Networking::Replication::World &world  = net.replication->GetWorld();
        Framework::Networking::Replication::EntityId prop = 0;
        {
            prop = world.Create<ReplicationTest::Walker>().Id();
        }
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(prop));
        }),
            true);

        Framework::Networking::Replication::ViewerFilter filter;
        filter.except.push_back(net.ClientGuid());
        net.replication->SetViewerFilter(prop, filter);
        EQUALS(net.rig.PumpUntil([&] {
            return !net.OnClient(prop);
        }),
            true);
        const bool hidden = world.WithFlecs([&](flecs::world &flecsWorld) {
            return world.Find(prop).has<MafiaNet::ecs::ViewerFilter>() && !MafiaNet::ecs::IsVisibleTo(flecsWorld, world.Find(prop).id(), net.replication->FindClient(net.ClientGuid()).id());
        });
        EQUALS(hidden, true);

        net.replication->SetViewerFilter(prop, Framework::Networking::Replication::ViewerFilter {});
        EQUALS(net.rig.PumpUntil([&] {
            return static_cast<bool>(net.OnClient(prop));
        }),
            true);
    });

    // Handlers the game sets are called once the world is let go of, never from inside a flecs
    // observer, where the tables are locked and creating or destroying entities is not allowed.
    IT("tells the game an entity was destroyed once the world is let go of", {
        TestWorld::Server server;
        const Framework::Networking::Replication::EntityId id = server.Make();
        bool held                                             = true;
        Framework::Networking::Replication::EntityId made     = 0;
        server.manager->SetOnEntityDestroyed([&](Framework::Networking::Replication::EntityId gone) {
            held = server.world.HeldByThisThread();
            if (gone == id) {
                made = server.Make();
            }
        });
        EQUALS(server.world.Destroy(id), true);
        EQUALS(held, false);
        EQUALS(made != 0, true);
        EQUALS(server.world.Exists(made), true);
    });

    IT("tells the game an owner changed once the world is let go of, so its handler may destroy the entity", {
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Networking::Replication::World &world  = net.replication->GetWorld();
        const Framework::Networking::Replication::EntityId walkerId = world.Create<ReplicationTest::Walker>().Id();
        bool held                                         = false;
        int changes                                       = 0;
        net.replication->SetOnOwnerChanged([&](Framework::Networking::Replication::EntityId id, MafiaNet::PeerGuid, MafiaNet::PeerGuid current) {
            held = held || world.HeldByThisThread();
            if (id == walkerId && current == net.ClientGuid()) {
                ++changes;
                world.Destroy(id);
            }
        });
        net.replication->SetOwner(walkerId, net.ClientGuid());
        EQUALS(changes, 1);
        EQUALS(held, false);
        EQUALS(world.Exists(walkerId), false);
        net.replication->SetOnOwnerChanged({});
    });

    IT("drops a client's owner keys when it loses the entity, telling its handlers outside the observer", {
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Networking::Replication::World &world      = net.replication->GetWorld();
        const Framework::Networking::Replication::EntityId walkerId = world.Create<ReplicationTest::Walker>().Id();
        EQUALS(net.replication->SetOwner(walkerId, net.ClientGuid()), true);
        {
            auto walker = world.Write<ReplicationTest::Walker>(walkerId);
            Framework::Networking::Replication::StateValue value;
            value.type = Framework::Networking::Replication::StateValue::Type::String;
            value.text = "x";
            Framework::Networking::Replication::StateBag::Set(walker.Entity(), "job", value);
            Framework::Networking::Replication::StateBag::Set(walker.Entity(), "secret", value, Framework::Networking::Replication::StateScope::Owner);
        }
        const auto bagOnClient = [&]() -> const Framework::Networking::Replication::StateBag * {
            const flecs::entity copy = net.OnClient(walkerId);
            return copy ? copy.try_get<Framework::Networking::Replication::StateBag>() : nullptr;
        };
        EQUALS(net.rig.PumpUntil([&] {
            const Framework::Networking::Replication::StateBag *bag = bagOnClient();
            return bag != nullptr && bag->Has("job") && bag->Has("secret");
        }),
            true);

        bool removed = false;
        bool held    = true;
        const auto handle = net.Client()->AddStateChangeHandler({walkerId, "secret"}, [&](const Framework::Networking::Replication::StateChange &change) {
            held    = net.Client()->GetWorld().HeldByThisThread();
            removed = removed || change.removed;
        });
        EQUALS(net.replication->SetOwner(walkerId, MafiaNet::UNASSIGNED_PEER_GUID), true);
        EQUALS(net.rig.PumpUntil([&] {
            const Framework::Networking::Replication::StateBag *bag = bagOnClient();
            return bag != nullptr && !bag->Has("secret");
        }),
            true);
        EQUALS(bagOnClient()->Has("job"), true);
        EQUALS(removed, true);
        EQUALS(held, false);
        net.Client()->RemoveStateChangeHandler(handle);
    });

    IT("tells the game a player left with its avatar still there, then destroys the avatar", {
        ReplicationTest::Loopback net;
        EQUALS(net.Connect(), true);
        Framework::Networking::Replication::World &world  = net.replication->GetWorld();
        const Framework::Networking::Replication::EntityId avatar = world.Create<ReplicationTest::Walker>().Id();
        net.replication->SetViewer(net.ClientGuid(), avatar);
        const MafiaNet::PeerGuid guid = net.ClientGuid();
        bool told                     = false;
        bool held                     = true;
        bool alive                    = false;
        net.replication->SetOnClientDisconnect([&](MafiaNet::PeerGuid left) {
            told  = left == guid;
            held  = world.HeldByThisThread();
            alive = world.Exists(avatar);
        });
        EQUALS(static_cast<bool>(net.rig.client->Disconnect()), true);
        EQUALS(net.rig.PumpUntil([&] {
            return told && !world.Exists(avatar);
        }),
            true);
        EQUALS(held, false);
        EQUALS(alive, true);
        net.replication->SetOnClientDisconnect({});
    });

    IT("has no world before Init, and one after", {
        Framework::Networking::Replication::ReplicationManager unused;
        EQUALS(unused.HasWorld(), false);

        Framework::Networking::NetworkClient peer("127.0.0.1");
        Framework::Networking::Replication::ReplicationManager *client = peer.GetReplicationManager();
        EQUALS(client->HasWorld(), false);
        client->Init(peer.GetPeer(), false);
        EQUALS(client->HasWorld(), true);
    });

    // A viewer at the origin with the default range of 100, an entity 500 up the Y axis and one 500
    // up the Z axis: the one off the ground plane is in range, the other is not.
    IT("measures interest on X/Z by default, and on X/Y when the ground plane is set to it", {
        for (const bool groundXY : {false, true}) {
            ConnectionAdmissionRig rig;
            Framework::Networking::Replication::EntityRegistry::Get().Register<ReplicationTest::Walker>();
            EQUALS(rig.StartServer(false), true);
            Framework::Networking::Replication::ReplicationManager *replication = rig.server->GetReplicationManager();
            replication->ConfigureGrid(100.0f, -10000.0f, 10000.0f);
            replication->SetInterestGroundPlaneXY(groundXY);
            replication->Start();
            EQUALS(rig.Connect(""), true);
            const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(rig.client->GetPeer()->GetMyGUID());
            EQUALS(rig.PumpUntil([&] {
                return replication->HasConnection(guid);
            }),
                true);

            Framework::Networking::Replication::World &world = replication->GetWorld();
            const auto place                                 = [&](const glm::vec3 &position) {
                auto walker = world.Create<ReplicationTest::Walker>();
                walker.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
                    transform.position = position;
                });
                return walker.Id();
            };
            const Framework::Networking::Replication::EntityId avatar = place(glm::vec3(0.0f));
            replication->SetViewer(guid, avatar);
            const Framework::Networking::Replication::EntityId upY        = place(glm::vec3(10.0f, 500.0f, 10.0f));
            const Framework::Networking::Replication::EntityId upZ        = place(glm::vec3(10.0f, 10.0f, 500.0f));
            const Framework::Networking::Replication::EntityId inRange    = groundXY ? upZ : upY;
            const Framework::Networking::Replication::EntityId outOfRange = groundXY ? upY : upZ;

            const auto onClient = [&](Framework::Networking::Replication::EntityId id) {
                return static_cast<bool>(Framework::Networking::Replication::ClientEntities(*rig.client->GetReplicationManager()).Find(id));
            };
            EQUALS(rig.PumpUntil([&] {
                return onClient(inRange);
            }),
                true);
            rig.PumpFor(300);
            EQUALS(onClient(inRange), true);
            EQUALS(onClient(outOfRange), false);
        }
    });

    // A join is handled on the packet thread as soon as it arrives, which can be before the pass whose
    // receive phase brings the connection into the world: the admission waits for it, and is not lost.
    IT("admits a connection admitted before replication saw it", {
        ConnectionAdmissionRig rig;
        EQUALS(rig.StartServer(false), true);
        Framework::Networking::Replication::ReplicationManager *replication = rig.server->GetReplicationManager();
        replication->ConfigureServer([](MafiaNet::ecs::ServerConfig &config) {
            config.requireAdmission = true;
        });
        replication->Start();
        EQUALS(rig.Connect(""), true);
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(rig.client->GetPeer()->GetMyGUID());

        // Packets only, no pass: connected as far as the network goes, not yet in the world.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!rig.seen.clientConnected && std::chrono::steady_clock::now() < deadline) {
            rig.server->DrainPackets();
            rig.client->Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EQUALS(rig.seen.clientConnected, true);
        const bool inWorld = replication->GetWorld().WithFlecs([&](flecs::world &) {
            return static_cast<bool>(replication->FindClient(guid));
        });
        EQUALS(inWorld, false);
        EQUALS(replication->SetAdmitted(guid, true), true);

        EQUALS(rig.PumpUntil([&] {
            return rig.client->IsInitialReplicationDownloadComplete();
        }),
            true);
        const bool admitted = replication->GetWorld().WithFlecs([&](flecs::world &) {
            const flecs::entity client = replication->FindClient(guid);
            return client && client.has<MafiaNet::ecs::Admitted>();
        });
        EQUALS(admitted, true);
    });
});

#endif // FW_REPLICATION_RIGS_ONLY
