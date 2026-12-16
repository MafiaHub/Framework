/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "networking/replication/components.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/state_bag.h"
#include "networking/replication/world.h"

#include <glm/glm.hpp>
#include <mafianet/delegation.h>
#include <mafianet/types.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <thread>
#include <vector>

// The replication manager with the tick on one thread and the world's users on two others, with no
// network behind it: the shape the server has once packets are handled on their own thread. Nothing
// here is timing-dependent, so it is also what a ThreadSanitizer job runs.
namespace ReplicationThreadsTest {
    struct Avatar final {
        static constexpr const char *kTypeName = "Test::Threads::Avatar";
    };
    struct Prop final {
        static constexpr const char *kTypeName = "Test::Threads::Prop";
    };
    // Server-owned and offered to whichever player is near.
    struct Mob final {
        static constexpr const char *kTypeName = "Test::Threads::Mob";
    };

    constexpr int kPlayers = 10;

    inline MafiaNet::PeerGuid PlayerGuid(int player) {
        return MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(static_cast<uint64_t>(700 + player)));
    }

    // What one thread using the world made and unmade, for the checks at the end.
    struct Ledger final {
        std::vector<uint64_t> alive;
        std::vector<uint64_t> destroyed;
        uint64_t created = 0;
    };

    inline void MoveTo(Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> &entity, const glm::vec3 &position) {
        entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
            transform.position = position;
            transform.velocity = glm::vec3(1.0f, 0.0f, 0.0f);
        });
    }

    // What a packet handler or a script does, over and over: create, write, hand over, flag, destroy.
    inline void UseTheWorld(Framework::Networking::Replication::ReplicationManager *manager, uint32_t seed, const std::atomic<bool> &stop, Ledger &ledger) {
        Framework::Networking::Replication::World &world = manager->GetWorld();
        std::mt19937 rng(seed);
        const auto pick = [&rng](size_t count) {
            return static_cast<size_t>(rng() % count);
        };
        const auto somewhere = [&rng] {
            return glm::vec3(static_cast<float>(rng() % 400), 0.0f, static_cast<float>(rng() % 400));
        };
        const auto anyPlayer = [&rng] {
            return PlayerGuid(static_cast<int>(rng() % kPlayers));
        };
        while (!stop) {
            switch (rng() % 10) {
            case 0:
            case 1: {
                Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> created = world.Create((rng() & 1) != 0 ? Framework::Networking::Replication::EntityTypeId<Mob>() : Framework::Networking::Replication::EntityTypeId<Prop>());
                MoveTo(created, somewhere());
                ledger.alive.push_back(created.Id());
                ++ledger.created;
                break;
            }
            case 2: {
                if (ledger.alive.size() > 40 || (!ledger.alive.empty() && (rng() & 3) == 0)) {
                    const size_t index  = pick(ledger.alive.size());
                    const uint64_t id   = ledger.alive[index];
                    ledger.alive[index] = ledger.alive.back();
                    ledger.alive.pop_back();
                    if (world.Destroy(id)) {
                        ledger.destroyed.push_back(id);
                    }
                }
                break;
            }
            case 3: {
                // A player walks: its avatar is what interest is centred on.
                if (Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> held = world.Write(manager->GetViewerId(anyPlayer()))) {
                    MoveTo(held, somewhere());
                }
                break;
            }
            case 4: {
                if (!ledger.alive.empty()) {
                    if (Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> held = world.Write(ledger.alive[pick(ledger.alive.size())])) {
                        MoveTo(held, somewhere());
                        Framework::Networking::Replication::StateValue value;
                        value.type   = Framework::Networking::Replication::StateValue::Type::Number;
                        value.number = static_cast<double>(rng() % 100);
                        Framework::Networking::Replication::StateBag::Set(held.Entity(), (rng() & 1) != 0 ? "fuel" : "paint", value, (rng() & 3) == 0 ? Framework::Networking::Replication::StateScope::Owner : Framework::Networking::Replication::StateScope::Broadcast);
                    }
                }
                break;
            }
            case 5: {
                // Ownership by id and by entity, to a player (no such connection here) and back.
                if (!ledger.alive.empty()) {
                    const uint64_t id              = ledger.alive[pick(ledger.alive.size())];
                    const MafiaNet::PeerGuid owner = (rng() & 1) != 0 ? anyPlayer() : MafiaNet::UNASSIGNED_PEER_GUID;
                    if ((rng() & 1) != 0) {
                        manager->SetOwner(id, owner);
                    }
                    else if (const Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> held = world.Write(id)) {
                        manager->SetOwner(held.Entity(), owner);
                        manager->ForceState(held.Entity());
                    }
                }
                break;
            }
            case 6: {
                // Who may see it, and where it is.
                if (!ledger.alive.empty()) {
                    if (const Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> held = world.Write(ledger.alive[pick(ledger.alive.size())])) {
                        if ((rng() & 1) != 0) {
                            Framework::Networking::Replication::ViewerFilter filter;
                            filter.except.push_back(anyPlayer());
                            manager->SetViewerFilter(held.Entity(), (rng() & 1) != 0 ? filter : Framework::Networking::Replication::ViewerFilter {});
                        }
                        else {
                            manager->SetStreamTarget(held.Id(), (rng() & 3) == 0 ? anyPlayer() : MafiaNet::UNASSIGNED_PEER_GUID);
                        }
                        manager->SetVirtualWorld(held.Id(), static_cast<MafiaNet::VirtualWorldId>(rng() % 2));
                    }
                }
                break;
            }
            case 7: {
                // A respawn: a new avatar becomes the player's viewer and the old one goes.
                const MafiaNet::PeerGuid player = anyPlayer();
                const uint64_t old              = manager->GetViewerId(player);
                {
                    Framework::Networking::Replication::Ref<Avatar> avatar = world.Create<Avatar>();
                    MoveTo(avatar, somewhere());
                    ++ledger.created;
                    manager->SetViewer(player, avatar.Id());
                }
                // Another thread may have replaced it in between: then that thread destroys it, and an
                // avatar that lost such a race stays, as an entity nobody views through.
                if (old != 0 && world.Destroy(old)) {
                    ledger.destroyed.push_back(old);
                }
                break;
            }
            case 8: {
                if (!ledger.alive.empty()) {
                    const uint64_t id = ledger.alive[pick(ledger.alive.size())];
                    if ((rng() & 1) != 0) {
                        manager->SetDelegation(id, MafiaNet::DelegationPolicy {});
                    }
                    else {
                        manager->SetDelegation(id, std::nullopt);
                    }
                }
                break;
            }
            default: {
                // Reads, several at once.
                if (ledger.alive.size() >= 2) {
                    auto [first, second] = world.Read<Framework::Networking::Replication::AnyEntity, Framework::Networking::Replication::AnyEntity>(ledger.alive[pick(ledger.alive.size())], ledger.alive[pick(ledger.alive.size())]);
                    if (first && second) {
                        (void)glm::distance(first.Get<Framework::Networking::Replication::Transform>()->position, second.Get<Framework::Networking::Replication::Transform>()->position);
                    }
                }
                break;
            }
            }
        }
    }
} // namespace ReplicationThreadsTest

MODULE(replication_threads, {
    IT("keeps the world whole while two threads use it and a third runs the tick", {
        Framework::Networking::Replication::EntityRegistry::Get().Register<ReplicationThreadsTest::Avatar>();
        Framework::Networking::Replication::EntityRegistry::Get().Register<ReplicationThreadsTest::Prop>();
        Framework::Networking::Replication::EntityRegistry::Get().Register<ReplicationThreadsTest::Mob>();
        TestWorld::Server server(false);
        Framework::Networking::Replication::ReplicationManager *manager = server.manager;
        manager->ConfigureGrid(100.0f, -1000.0f, 1000.0f);
        manager->Start();
        Framework::Networking::Replication::World &world = server.world;

        for (int player = 0; player < ReplicationThreadsTest::kPlayers; ++player) {
            Framework::Networking::Replication::Ref<ReplicationThreadsTest::Avatar> avatar = world.Create<ReplicationThreadsTest::Avatar>();
            ReplicationThreadsTest::MoveTo(avatar, glm::vec3(static_cast<float>(player * 30), 0.0f, 0.0f));
            manager->SetViewer(ReplicationThreadsTest::PlayerGuid(player), avatar.Id());
        }

        // Handlers as a game hangs them: told by id, they read the entity through the world.
        std::atomic<uint64_t> tornDown {0};
        std::atomic<uint64_t> stateChanges {0};
        manager->SetOnEntityDestroyed([&](uint64_t) {
            ++tornDown;
        });
        const auto stateHandler = manager->AddStateChangeHandler({}, [&](const Framework::Networking::Replication::StateChange &change) {
            ++stateChanges;
            (void)static_cast<bool>(world.Read(change.entity));
        });

        std::atomic<bool> stop {false};
        std::atomic<uint64_t> ticks {0};
        std::atomic<uint64_t> heldAfterTick {0};
        std::thread tick([&] {
            while (!stop) {
                manager->Update();
                Framework::Networking::Replication::World::Settle();
                heldAfterTick += world.HeldByThisThread() ? 1 : 0;
                ++ticks;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        ReplicationThreadsTest::Ledger ledgers[2];
        bool heldAfterUse[2] = {false, false};
        std::thread users[2];
        for (int user = 0; user < 2; ++user) {
            users[user] = std::thread([&, user] {
                UseTheWorld(manager, 1000u + static_cast<uint32_t>(user), stop, ledgers[user]);
                heldAfterUse[user] = world.HeldByThisThread();
            });
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
        stop = true;
        for (std::thread &user : users) {
            user.join();
        }
        tick.join();

        // One more tick on this thread, with nobody else about.
        manager->Update();
        Framework::Networking::Replication::World::Settle();
        manager->RemoveStateChangeHandler(stateHandler);

        uint64_t created    = ReplicationThreadsTest::kPlayers;
        uint64_t destroyed  = 0;
        uint64_t unresolved = 0;
        uint64_t stillThere = 0;
        for (const ReplicationThreadsTest::Ledger &ledger : ledgers) {
            created += ledger.created;
            destroyed += ledger.destroyed.size();
            for (const uint64_t id : ledger.alive) {
                unresolved += world.Exists(id) ? 0 : 1;
            }
            for (const uint64_t id : ledger.destroyed) {
                stillThere += world.Exists(id) ? 1 : 0;
            }
        }
        const uint64_t counted = world.IdsOf<Framework::Networking::Replication::AnyEntity>().size();
        uint64_t viewersGone   = 0;
        const auto viewers     = manager->GetViewerIds();
        for (const auto &[guid, id] : viewers) {
            viewersGone += world.Is<ReplicationThreadsTest::Avatar>(id) ? 0 : 1;
        }
        const uint64_t tornDownCount = tornDown.load();
        manager->SetOnEntityDestroyed({});

        EQUALS(ticks.load() > 0, true);
        EQUALS(created > static_cast<uint64_t>(ReplicationThreadsTest::kPlayers), true);
        EQUALS(stateChanges.load() > 0, true);
        EQUALS(unresolved, uint64_t {0});
        EQUALS(stillThere, uint64_t {0});
        EQUALS(counted, created - destroyed);
        EQUALS(tornDownCount, destroyed);
        EQUALS(viewers.size(), static_cast<size_t>(ReplicationThreadsTest::kPlayers));
        EQUALS(viewersGone, uint64_t {0});
        EQUALS(heldAfterTick.load(), uint64_t {0});
        EQUALS(heldAfterUse[0] || heldAfterUse[1], false);
        EQUALS(world.HeldByThisThread(), false);
    });
});
