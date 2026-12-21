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
#include "world/types/player.h"
#include "world/types/streaming.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace WorldTest {
    struct Steps {
        int value = 0;
    };
    struct Uses {
        int value = 0;
    };
    struct Walker final {
        static constexpr const char *kTypeName = "Test::World::Walker";
        static void Init(flecs::entity entity) {
            entity.set<Steps>({});
        }
    };
    struct Prop final {
        static constexpr const char *kTypeName = "Test::World::Prop";
        static void Init(flecs::entity entity) {
            entity.set<Uses>({});
        }
    };
    // Mod state that is not an entity.
    struct Registry final {
        int records = 0;
    };
    struct Unregistered final {};
    // Mod state built from arguments.
    struct Ledger final {
        int start;
        explicit Ledger(int from): start(from) {}
    };

    // A server-side manager with no network behind it.
    struct Fixture final {
        TestWorld::Server server;
        Framework::Networking::Replication::ReplicationManager *manager = server.manager;
        Framework::Networking::Replication::World &world                = server.world;

        Fixture() {
            Framework::Networking::Replication::EntityRegistry::Get().Register<Walker>();
            Framework::Networking::Replication::EntityRegistry::Get().Register<Prop>();
        }

        template <typename T>
        uint64_t Make() {
            return world.Create<T>().Id();
        }
    };

    template <typename Handle>
    int StepsOf(const Handle &handle) {
        return handle.template Get<Steps>()->value;
    }
    template <typename Handle>
    int UsesOf(const Handle &handle) {
        return handle.template Get<Uses>()->value;
    }
    template <typename Handle>
    void AddSteps(Handle &handle, int count) {
        handle.template Modify<Steps>([count](Steps &steps) {
            steps.value += count;
        });
    }
    template <typename Handle>
    void AddUses(Handle &handle, int count) {
        handle.template Modify<Uses>([count](Uses &uses) {
            uses.value += count;
        });
    }
} // namespace WorldTest

MODULE(world, {
    IT("gives an empty handle for an id that does not resolve, and for the wrong type", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();

        EQUALS(static_cast<bool>(world.Read<WorldTest::Walker>(walker + 1000)), false);
        EQUALS(static_cast<bool>(world.Write<WorldTest::Walker>(walker + 1000)), false);
        EQUALS(static_cast<bool>(world.Read<WorldTest::Prop>(walker)), false);
        EQUALS(static_cast<bool>(world.Write<WorldTest::Prop>(walker)), false);
        EQUALS(static_cast<bool>(world.Read<WorldTest::Walker>(walker)), true);
        EQUALS(static_cast<bool>(world.Read<WorldTest::Walker>(0)), false);
        EQUALS(world.HeldByThisThread(), false);
    });

    IT("gives a new entity the Framework's components and its type's", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();
        const auto handle     = world.Read<WorldTest::Walker>(walker);
        EQUALS(static_cast<bool>(handle), true);
        EQUALS(handle.Id(), walker);
        EQUALS(handle.Get<Framework::Networking::Replication::EntityType>()->id, Framework::Networking::Replication::EntityTypeId<WorldTest::Walker>());
        EQUALS(handle.TypeId(), Framework::Networking::Replication::EntityTypeId<WorldTest::Walker>());
        EQUALS(handle.Has<Framework::Networking::Replication::Transform>(), true);
        EQUALS(handle.Has<Framework::Networking::Replication::Ownership>(), true);
        EQUALS(handle.Has<Framework::Networking::Replication::Streaming>(), true);
        EQUALS(handle.Has<Framework::Networking::Replication::StateBag>(), true);
        EQUALS(handle.Has<WorldTest::Steps>(), true);
        EQUALS(handle.Has<WorldTest::Uses>(), false);
        EQUALS(handle.Get<Framework::Networking::Replication::Ownership>()->owner == MafiaNet::UNASSIGNED_PEER_GUID, true);
    });

    IT("reads and writes an entity through a handle", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();
        {
            Framework::Networking::Replication::Ref<WorldTest::Walker> handle = world.Write<WorldTest::Walker>(walker);
            EQUALS(static_cast<bool>(handle), true);
            EQUALS(handle.Id(), walker);
            handle.Set(WorldTest::Steps {7});
            WorldTest::AddSteps(handle, 1);
            handle.Modify<Framework::Networking::Replication::Transform>([](Framework::Networking::Replication::Transform &transform) {
                transform.position.x = 3.0f;
            });
        }
        Framework::Networking::Replication::ConstRef<WorldTest::Walker> handle = world.Read<WorldTest::Walker>(walker);
        EQUALS(static_cast<bool>(handle), true);
        EQUALS(WorldTest::StepsOf(handle), 8);
        EQUALS(handle.Get<Framework::Networking::Replication::Transform>()->position.x, 3.0f);
        EQUALS(handle->is_alive(), true);
    });

    IT("takes several entities at once whatever order they are asked in", {
        // On the heap and left there if the threads never finish: a deadlock then fails the test
        // instead of hanging it.
        auto *fixture    = new WorldTest::Fixture;
        auto *finished   = new std::atomic<int>(0);
        Framework::Networking::Replication::World &world     = fixture->world;
        const uint64_t a = fixture->Make<WorldTest::Walker>();
        const uint64_t b = fixture->Make<WorldTest::Prop>();

        constexpr int kIterations = 20000;
        std::thread forward([&world, finished, a, b] {
            for (int i = 0; i < kIterations; ++i) {
                auto [walker, prop] = world.Write<WorldTest::Walker, WorldTest::Prop>(a, b);
                WorldTest::AddSteps(walker, 1);
                WorldTest::AddUses(prop, 1);
            }
            ++*finished;
        });
        std::thread backward([&world, finished, a, b] {
            for (int i = 0; i < kIterations; ++i) {
                auto [prop, walker] = world.Write<WorldTest::Prop, WorldTest::Walker>(b, a);
                WorldTest::AddSteps(walker, 1);
                WorldTest::AddUses(prop, 1);
            }
            ++*finished;
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (*finished != 2 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const bool done = *finished == 2;
        if (done) {
            forward.join();
            backward.join();
        }
        else {
            forward.detach();
            backward.detach();
        }
        EQUALS(done, true);
        {
            auto [walker, prop] = world.Read<WorldTest::Walker, WorldTest::Prop>(a, b);
            EQUALS(WorldTest::StepsOf(walker), 2 * kIterations);
            EQUALS(WorldTest::UsesOf(prop), 2 * kIterations);
        }
        delete finished;
        delete fixture;
    });

    IT("fills both handles when one id is asked for twice: they nest on the one lock", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();
        {
            auto [first, second] = world.Write<WorldTest::Walker, WorldTest::Walker>(walker, walker);
            EQUALS(static_cast<bool>(first), true);
            EQUALS(static_cast<bool>(second), true);
            EQUALS(world.HeldByThisThread(), true);
        }
        EQUALS(world.HeldByThisThread(), false);
        auto [first, second] = world.Read<WorldTest::Walker, WorldTest::Walker>(walker, walker);
        EQUALS(static_cast<bool>(first), true);
        EQUALS(static_cast<bool>(second), true);
    });

    IT("destroys an entity at once, even from inside a handle's scope, and stops resolving its id", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();
        int tornDown          = 0;
        uint64_t named        = 0;
        fixture.manager->SetOnEntityDestroyed([&](uint64_t id) {
            ++tornDown;
            named = id;
        });
        {
            const Framework::Networking::Replication::ConstRef<WorldTest::Walker> handle = world.Read<WorldTest::Walker>(walker);
            EQUALS(WorldTest::StepsOf(handle), 0);
        }
        {
            Framework::Networking::Replication::Ref<WorldTest::Walker> handle = world.Write<WorldTest::Walker>(walker);
            EQUALS(world.Destroy(walker), true);
            // The game hears of it once the world is let go of.
            EQUALS(tornDown, 0);
            EQUALS(world.Destroy(walker), false);
            EQUALS(world.Exists(walker), false);
            EQUALS(static_cast<bool>(world.Read<WorldTest::Walker>(walker)), false);
        }
        EQUALS(tornDown, 1);
        EQUALS(named, walker);
        EQUALS(world.IdsOf<Framework::Networking::Replication::AnyEntity>().empty(), true);
    });

    IT("hands a created entity over already held, before any other thread can take it", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        {
            Framework::Networking::Replication::Ref<WorldTest::Walker> created = world.Create<WorldTest::Walker>();
            EQUALS(static_cast<bool>(created), true);
            EQUALS(world.HeldByThisThread(), true);
            created.Set(WorldTest::Steps {1});
        }
        EQUALS(world.HeldByThisThread(), false);

        // Another thread looks for a walker its creator has not finished with.
        std::atomic<bool> stop {false};
        std::atomic<int> sawUnfinished {0};
        std::thread watcher([&] {
            while (!stop) {
                world.ForEachRead<WorldTest::Walker>([&](Framework::Networking::Replication::ConstRef<WorldTest::Walker> &walker) {
                    if (WorldTest::StepsOf(walker) == 0) {
                        ++sawUnfinished;
                    }
                });
            }
        });
        for (int i = 0; i < 3000; ++i) {
            Framework::Networking::Replication::Ref<WorldTest::Walker> walker = world.Create<WorldTest::Walker>();
            walker.Set(WorldTest::Steps {1});
        }
        stop = true;
        watcher.join();
        EQUALS(sawUnfinished.load(), 0);
    });

    IT("keeps the tick off a new entity until its creator lets go, its creation callback included", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world                = fixture.world;
        Framework::Networking::Replication::ReplicationManager *manager = fixture.manager;
        std::atomic<bool> inCallback {false};
        std::atomic<bool> ticking {false};
        std::atomic<bool> ticked {false};
        bool tickedInCallback = true;
        bool tickedWhileHeld  = true;
        const auto letTheTickTry = [&] {
            while (!ticking) {
                std::this_thread::yield();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
        };
        manager->SetOnEntityCreated([&](uint64_t) {
            inCallback = true;
            letTheTickTry();
            tickedInCallback = ticked;
        });
        // What the tick does: run the flecs world with the world held for writing.
        std::thread tick([&] {
            while (!inCallback) {
                std::this_thread::yield();
            }
            ticking = true;
            world.WithFlecs([](flecs::world &) {});
            ticked = true;
        });
        {
            Framework::Networking::Replication::Ref<WorldTest::Walker> created = world.Create<WorldTest::Walker>();
            letTheTickTry();
            created.Set(WorldTest::Steps {1});
            tickedWhileHeld = ticked;
        }
        tick.join();
        manager->SetOnEntityCreated({});
        EQUALS(tickedInCallback, false);
        EQUALS(tickedWhileHeld, false);
        EQUALS(ticked.load(), true);
    });

    IT("gives an empty handle to a thread that waited for an entity destroyed meanwhile", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();
        std::atomic<bool> asking {false};
        std::atomic<bool> answered {false};
        bool resolved          = true;
        bool answeredWhileHeld = true;
        bool destroyed         = false;
        std::thread waiter;
        {
            const Framework::Networking::Replication::Ref<WorldTest::Walker> handle = world.Write<WorldTest::Walker>(walker);
            waiter                   = std::thread([&] {
                asking   = true;
                resolved = static_cast<bool>(world.Write<WorldTest::Walker>(walker));
                answered = true;
            });
            while (!asking) {
                std::this_thread::yield();
            }
            // Long enough for the waiter to be waiting on the lock; it has not been answered, so it did
            // not get past the holder.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            answeredWhileHeld = answered;
            destroyed         = world.Destroy(walker);
        }
        // Joined before anything is checked: a check that fails leaves the test, and the thread must be done.
        waiter.join();
        EQUALS(answeredWhileHeld, false);
        EQUALS(destroyed, true);
        EQUALS(resolved, false);
        EQUALS(static_cast<bool>(world.Read<WorldTest::Walker>(walker)), false);
    });

    IT("destroys an entity whose creation callback throws, and hands the exception on", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world  = fixture.world;
        int tornDown  = 0;
        uint64_t made = 0;
        fixture.manager->SetOnEntityCreated([&](uint64_t id) {
            made = id;
            throw std::runtime_error("nobody wants this one");
        });
        fixture.manager->SetOnEntityDestroyed([&](uint64_t) {
            ++tornDown;
        });
        bool threw = false;
        try {
            const Framework::Networking::Replication::Ref<WorldTest::Walker> created = world.Create<WorldTest::Walker>();
        }
        catch (const std::runtime_error &) {
            threw = true;
        }
        fixture.manager->SetOnEntityCreated({});
        fixture.manager->SetOnEntityDestroyed({});
        EQUALS(threw, true);
        NEQUALS(made, uint64_t {0});
        EQUALS(world.Exists(made), false);
        EQUALS(tornDown, 1);
        EQUALS(world.HeldByThisThread(), false);
        // Nothing is left locked or half made: the next one is created and reached as usual.
        const uint64_t next = fixture.Make<WorldTest::Walker>();
        EQUALS(static_cast<bool>(world.Write<WorldTest::Walker>(next)), true);
    });

    IT("visits every entity of a type with the world held", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        fixture.Make<WorldTest::Walker>();
        fixture.Make<WorldTest::Prop>();
        fixture.Make<WorldTest::Walker>();
        fixture.Make<WorldTest::Walker>();

        int visited     = 0;
        bool alwaysHeld = true;
        world.ForEach<WorldTest::Walker>([&](Framework::Networking::Replication::Ref<WorldTest::Walker> &walker) {
            ++visited;
            walker.Set(WorldTest::Steps {5});
            alwaysHeld = alwaysHeld && world.HeldByThisThread();
        });
        EQUALS(visited, 3);
        EQUALS(alwaysHeld, true);
        EQUALS(world.HeldByThisThread(), false);

        int stepped = 0;
        world.ForEach<WorldTest::Walker>([&](Framework::Networking::Replication::Ref<WorldTest::Walker> &walker) {
            stepped += WorldTest::StepsOf(walker);
        });
        EQUALS(stepped, 15);
    });

    IT("answers what type an id names and lists a type's ids", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world           = fixture.world;
        const uint64_t walkerA = fixture.Make<WorldTest::Walker>();
        const uint64_t prop    = fixture.Make<WorldTest::Prop>();
        const uint64_t walkerB = fixture.Make<WorldTest::Walker>();

        EQUALS(world.Is<WorldTest::Walker>(walkerA), true);
        EQUALS(world.Is<WorldTest::Prop>(walkerA), false);
        EQUALS(world.Is<Framework::Networking::Replication::AnyEntity>(walkerA), true);
        EQUALS(world.Is<WorldTest::Walker>(0), false);
        EQUALS(world.Is<WorldTest::Walker>(walkerB + 1000), false);
        EQUALS(world.Is<Framework::Networking::Replication::AnyEntity>(walkerB + 1000), false);

        const std::vector<uint64_t> walkers = world.IdsOf<WorldTest::Walker>();
        EQUALS(walkers.size(), size_t {2});
        EQUALS(walkers.size() == 2 && walkers[0] == std::min(walkerA, walkerB) && walkers[1] == std::max(walkerA, walkerB), true);
        EQUALS(world.IdsOf<WorldTest::Prop>().size(), size_t {1});
        EQUALS(world.IdsOf<Framework::Networking::Replication::AnyEntity>().size(), size_t {3});
        {
            // With a handle held: both nest on it.
            const Framework::Networking::Replication::Ref<WorldTest::Prop> held = world.Write<WorldTest::Prop>(prop);
            EQUALS(world.Is<WorldTest::Walker>(walkerA), true);
            EQUALS(world.IdsOf<WorldTest::Walker>().size(), size_t {2});
            EQUALS(world.HeldByThisThread(), true);
        }
        EQUALS(world.Count<WorldTest::Walker>(), size_t {2});
        EQUALS(world.Count<Framework::Networking::Replication::AnyEntity>(), size_t {3});
        world.Destroy(walkerA);
        EQUALS(world.Is<WorldTest::Walker>(walkerA), false);
        EQUALS(world.IdsOf<WorldTest::Walker>().size(), size_t {1});
        EQUALS(world.Count<WorldTest::Walker>(), size_t {1});
        EQUALS(world.WithFlecs([&](flecs::world &) {
            return world.TypeEntity(Framework::Networking::Replication::EntityTypeId<WorldTest::Walker>()).name() == flecs::string_view("Test::World::Walker");
        }), true);
    });

    IT("lets several readers list and count a type at the same time", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        for (int i = 0; i < 16; ++i) {
            fixture.Make<WorldTest::Walker>();
            fixture.Make<WorldTest::Prop>();
        }

        std::atomic<int> wrong {0};
        const auto read = [&world, &wrong] {
            for (int i = 0; i < 500; ++i) {
                size_t visited = 0;
                world.ForEachRead<WorldTest::Walker>([&visited](const Framework::Networking::Replication::ConstRef<WorldTest::Walker> &) {
                    ++visited;
                });
                if (visited != 16 || world.IdsOf<WorldTest::Prop>().size() != 16 || world.Count<Framework::Networking::Replication::AnyEntity>() != 32) {
                    ++wrong;
                }
            }
        };
        std::thread first(read);
        std::thread second(read);
        first.join();
        second.join();
        EQUALS(wrong.load(), 0);
    });

    IT("builds a registered state in place", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        world.EmplaceState<WorldTest::Ledger>(7);
        const Framework::Networking::Replication::ConstRef<WorldTest::Ledger> ledger = world.Read<WorldTest::Ledger>();
        EQUALS(static_cast<bool>(ledger), true);
        const int start = ledger ? ledger->start : 0;
        EQUALS(start, 7);
    });

    IT("reaches registered state alone and together with an entity", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        world.RegisterState(std::make_unique<WorldTest::Registry>());
        const uint64_t walker = fixture.Make<WorldTest::Walker>();

        EQUALS(static_cast<bool>(world.Read<WorldTest::Unregistered>()), false);
        {
            Framework::Networking::Replication::Ref<WorldTest::Registry> registry = world.Write<WorldTest::Registry>();
            EQUALS(static_cast<bool>(registry), true);
            registry->records = 4;
        }
        {
            Framework::Networking::Replication::ConstRef<WorldTest::Registry> registry = world.Read<WorldTest::Registry>();
            EQUALS(static_cast<bool>(registry), true);
            EQUALS(registry->records, 4);
        }
        {
            auto [handle, registry] = world.Write<WorldTest::Walker, WorldTest::Registry>(walker);
            EQUALS(static_cast<bool>(handle), true);
            EQUALS(static_cast<bool>(registry), true);
            handle.Set(WorldTest::Steps {++registry->records});
        }
        auto [registry, handle] = world.Read<WorldTest::Registry, WorldTest::Walker>(walker);
        EQUALS(registry->records, 5);
        EQUALS(WorldTest::StepsOf(handle), 5);
    });

    IT("lets a destruction callback take a handle on another entity", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world     = fixture.world;
        const uint64_t a = fixture.Make<WorldTest::Walker>();
        const uint64_t b = fixture.Make<WorldTest::Walker>();
        const uint64_t c = fixture.Make<WorldTest::Prop>();
        int tornDown     = 0;
        fixture.manager->SetOnEntityDestroyed([&](uint64_t) {
            ++tornDown;
            Framework::Networking::Replication::Ref<WorldTest::Prop> other = world.Write<WorldTest::Prop>(c);
            if (other) {
                WorldTest::AddUses(other, 1);
            }
        });
        {
            auto [first, second] = world.Write<WorldTest::Walker, WorldTest::Walker>(a, b);
            EQUALS(world.Destroy(a), true);
            EQUALS(world.Destroy(b), true);
        }
        fixture.manager->SetOnEntityDestroyed({});
        EQUALS(tornDown, 2);
        EQUALS(WorldTest::UsesOf(world.Read<WorldTest::Prop>(c)), 2);
    });

    IT("reaches an entity of any type, and creates one by type id", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world          = fixture.world;
        const uint64_t walker = fixture.Make<WorldTest::Walker>();
        const uint64_t prop   = fixture.Make<WorldTest::Prop>();
        {
            const Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> any = world.Write<Framework::Networking::Replication::AnyEntity>(prop);
            EQUALS(static_cast<bool>(any), true);
            EQUALS(any.Id(), prop);
            EQUALS(any.TypeId(), Framework::Networking::Replication::EntityTypeId<WorldTest::Prop>());
        }
        EQUALS(static_cast<bool>(world.Read<Framework::Networking::Replication::AnyEntity>(walker + prop + 1)), false);
        {
            auto [base, typed] = world.Read<Framework::Networking::Replication::AnyEntity, WorldTest::Prop>(walker, prop);
            EQUALS(static_cast<bool>(base), true);
            EQUALS(static_cast<bool>(typed), true);
        }
        int visited = 0;
        world.ForEach<Framework::Networking::Replication::AnyEntity>([&](Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> &) {
            ++visited;
        });
        EQUALS(visited, 2);

        uint64_t made = 0;
        {
            const Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> created = world.Create(Framework::Networking::Replication::EntityTypeId<WorldTest::Prop>());
            EQUALS(static_cast<bool>(created), true);
            made = created.Id();
        }
        EQUALS(static_cast<bool>(world.Read<WorldTest::Prop>(made)), true);
        EQUALS(static_cast<bool>(world.Create(0x12345678u)), false);
    });

    IT("tells a state-change handler of a write at once, with the writer still holding the entity", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world            = fixture.world;
        const uint64_t walker   = fixture.Make<WorldTest::Walker>();
        int calls               = 0;
        bool heldInHandler      = false;
        uint64_t namedEntity    = 0;
        bool reachedTheEntity   = false;
        const auto subscription = fixture.manager->AddStateChangeHandler({}, [&](const Framework::Networking::Replication::StateChange &change) {
            ++calls;
            heldInHandler = world.HeldByThisThread();
            namedEntity   = change.entity;
            // What a script's handler does: read the entity it was told about, which nests.
            reachedTheEntity = static_cast<bool>(world.Read<WorldTest::Walker>(change.entity));
        });
        {
            const Framework::Networking::Replication::Ref<WorldTest::Walker> held = world.Write<WorldTest::Walker>(walker);
            Framework::Networking::Replication::StateValue value;
            value.type   = Framework::Networking::Replication::StateValue::Type::Number;
            value.number = 4.0;
            EQUALS(Framework::Networking::Replication::StateBag::Set(held.Entity(), "fuel", value) == Framework::Networking::Replication::StateBag::WriteResult::Applied, true);
            EQUALS(calls, 1);
        }
        fixture.manager->RemoveStateChangeHandler(subscription);
        EQUALS(calls, 1);
        EQUALS(heldInHandler, true);
        EQUALS(namedEntity, walker);
        EQUALS(reachedTheEntity, true);
    });

    IT("keeps the viewer map by id, and moves the Avatar component with it", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world                  = fixture.world;
        Framework::Networking::Replication::ReplicationManager *manager   = fixture.manager;
        const uint64_t first          = fixture.Make<WorldTest::Walker>();
        const uint64_t second         = fixture.Make<WorldTest::Walker>();
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(81));
        EQUALS(manager->GetViewerId(guid), uint64_t {0});

        manager->SetViewer(guid, first);
        EQUALS(manager->GetViewerId(guid), first);
        EQUALS(world.Read<WorldTest::Walker>(first).Has<Framework::Networking::Replication::Avatar>(), true);
        EQUALS(world.Read<WorldTest::Walker>(first).Get<Framework::Networking::Replication::Avatar>()->player == guid, true);

        // A replaced avatar loses the component at once.
        manager->SetViewer(guid, second);
        EQUALS(manager->GetViewerId(guid), second);
        EQUALS(world.Read<WorldTest::Walker>(first).Has<Framework::Networking::Replication::Avatar>(), false);
        EQUALS(world.Read<WorldTest::Walker>(second).Has<Framework::Networking::Replication::Avatar>(), true);
        EQUALS(manager->GetViewerIds().size(), size_t {1});

        // From inside a handle's scope too: the calls nest on it.
        {
            const Framework::Networking::Replication::Ref<WorldTest::Walker> held = world.Write<WorldTest::Walker>(first);
            manager->SetViewer(guid, held.Id());
            EQUALS(held.Has<Framework::Networking::Replication::Avatar>(), true);
        }
        EQUALS(world.Read<WorldTest::Walker>(second).Has<Framework::Networking::Replication::Avatar>(), false);

        manager->ClearViewer(guid);
        EQUALS(manager->GetViewerId(guid), uint64_t {0});
        EQUALS(manager->GetViewerIds().empty(), true);
        EQUALS(world.Read<WorldTest::Walker>(first).Has<Framework::Networking::Replication::Avatar>(), false);

        // An avatar handed to another player leaves the first without one.
        const MafiaNet::PeerGuid other = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(82));
        manager->SetViewer(guid, first);
        manager->SetViewer(other, first);
        EQUALS(manager->GetViewerId(guid), uint64_t {0});
        EQUALS(manager->GetViewerId(other), first);

        // A destroyed avatar is nobody's viewer, and leaves the others alone.
        manager->SetViewer(guid, second);
        EQUALS(world.Destroy(first), true);
        EQUALS(manager->GetViewerId(other), uint64_t {0});
        EQUALS(manager->GetViewerId(guid), second);
    });

    IT("sets a player's avatar up through its handle, and leaves an empty handle alone", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world                  = fixture.world;
        Framework::Networking::Replication::ReplicationManager &manager   = *fixture.manager;
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(91));
        uint64_t avatar               = 0;
        uint64_t prop                 = 0;
        {
            const Framework::Networking::Replication::Ref<WorldTest::Walker> created = world.Create<WorldTest::Walker>();
            Framework::World::Archetypes::PlayerArchetype().SetupServer<WorldTest::Walker>(manager, created, guid);
            avatar = created.Id();
        }
        {
            // No such connection: the server keeps the entity.
            const Framework::Networking::Replication::Ref<WorldTest::Prop> created = world.Create<WorldTest::Prop>();
            Framework::World::Archetypes::StreamingArchetype().SetupServer<WorldTest::Prop>(manager, created, guid);
            prop = created.Id();
        }
        Framework::World::Archetypes::PlayerArchetype().SetupServer<WorldTest::Walker>(manager, world.Write<WorldTest::Walker>(avatar + prop + 1), guid);

        EQUALS(manager.GetViewerId(guid), avatar);
        EQUALS(manager.GetViewerIds().size(), size_t {1});
        EQUALS(world.Read<WorldTest::Walker>(avatar).Has<Framework::Networking::Replication::Avatar>(), true);
        EQUALS(world.Read<WorldTest::Prop>(prop).Has<Framework::Networking::Replication::Avatar>(), false);
        EQUALS(manager.GetOwner(prop) == MafiaNet::UNASSIGNED_PEER_GUID, true);
    });

    IT("says whether an id names an entity, from inside a handle's scope too", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world     = fixture.world;
        const uint64_t a = fixture.Make<WorldTest::Walker>();
        const uint64_t b = fixture.Make<WorldTest::Prop>();

        EQUALS(world.Exists(a), true);
        EQUALS(world.Exists(b), true);
        EQUALS(world.Exists(0), false);
        EQUALS(world.Exists(b + 1000), false);
        {
            const auto walker = world.Write<WorldTest::Walker>(a);
            EQUALS(world.Exists(a), true);
            EQUALS(world.Exists(b), true);
            EQUALS(world.Destroy(a), true);
            EQUALS(world.Exists(a), false);
        }
        EQUALS(world.Exists(a), false);
        EQUALS(world.Destroy(b), true);
        EQUALS(world.Exists(b), false);
    });

    IT("says what type an id names", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world     = fixture.world;
        const uint64_t a = fixture.Make<WorldTest::Walker>();
        const uint64_t b = fixture.Make<WorldTest::Prop>();

        EQUALS(world.TypeIdOf(a), Framework::Networking::Replication::EntityTypeId<WorldTest::Walker>());
        EQUALS(world.TypeIdOf(b), Framework::Networking::Replication::EntityTypeId<WorldTest::Prop>());
        EQUALS(world.TypeIdOf(b + 1000), 0u);
        uint32_t whileHeld = 0;
        {
            auto [walker, prop] = world.Write<WorldTest::Walker, WorldTest::Prop>(a, b);
            whileHeld           = world.TypeIdOf(a);
        }
        EQUALS(whileHeld, Framework::Networking::Replication::EntityTypeId<WorldTest::Walker>());
        EQUALS(world.Destroy(a), true);
        EQUALS(world.TypeIdOf(a), 0u);
    });

    IT("gives an entity's id through either kind of handle, and 0 through an empty one", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world     = fixture.world;
        const uint64_t a = fixture.Make<WorldTest::Walker>();

        EQUALS(world.Read<WorldTest::Walker>(a).Id(), a);
        EQUALS(world.Write<WorldTest::Walker>(a).Id(), a);
        EQUALS(world.Read<WorldTest::Walker>(a + 1000).Id(), uint64_t {0});
        const Framework::Networking::Replication::Ref<WorldTest::Walker> empty;
        EQUALS(empty.Id(), uint64_t {0});
        EQUALS(empty.TypeId(), 0u);
        EQUALS(world.Read<Framework::Networking::Replication::AnyEntity>(a).Id(), a);
    });

    IT("lets a handle go before the end of its scope", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world     = fixture.world;
        const uint64_t a = fixture.Make<WorldTest::Walker>();
        const uint64_t b = fixture.Make<WorldTest::Prop>();

        auto prop = world.Read<WorldTest::Prop>(b);
        EQUALS(world.HeldByThisThread(), true);
        prop.Reset();
        EQUALS(static_cast<bool>(prop), false);
        EQUALS(prop.Id(), uint64_t {0});
        EQUALS(world.HeldByThisThread(), false);
        // Which is what makes asking to write legal after a read.
        auto walker = world.Write<WorldTest::Walker>(a);
        EQUALS(static_cast<bool>(walker), true);
        walker.Reset();
        EQUALS(world.HeldByThisThread(), false);
        // Again does nothing.
        prop.Reset();
        walker.Reset();
        EQUALS(world.HeldByThisThread(), false);
        EQUALS(static_cast<bool>(world.Write<WorldTest::Walker>(a)), true);
    });

    IT("visits entities for reading, and stops a walk when its callback says so", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        std::vector<uint64_t> walkers;
        for (int i = 0; i < 5; ++i) {
            walkers.push_back(fixture.Make<WorldTest::Walker>());
        }
        fixture.Make<WorldTest::Prop>();

        // Reading: every walker, by ascending id, shared with another reader.
        std::vector<uint64_t> read;
        std::atomic<int> shared {0};
        world.ForEachRead<WorldTest::Walker>([&](Framework::Networking::Replication::ConstRef<WorldTest::Walker> &walker) {
            read.push_back(walker.Id());
            std::thread other([&] {
                if (world.Read<WorldTest::Walker>(read.back())) {
                    ++shared;
                }
            });
            other.join();
        });
        EQUALS(read == walkers, true);
        EQUALS(shared.load(), 5);

        int visited = 0;
        world.ForEachRead<WorldTest::Walker>([&](Framework::Networking::Replication::ConstRef<WorldTest::Walker> &) {
            return ++visited == 3 ? Framework::Networking::Replication::Walk::Stop : Framework::Networking::Replication::Walk::Continue;
        });
        EQUALS(visited, 3);
        int written = 0;
        world.ForEach<WorldTest::Walker>([&](Framework::Networking::Replication::Ref<WorldTest::Walker> &walker) {
            WorldTest::AddSteps(walker, 1);
            return ++written == 3 ? Framework::Networking::Replication::Walk::Stop : Framework::Networking::Replication::Walk::Continue;
        });
        EQUALS(written, 3);
        int stepped = 0;
        world.ForEach<WorldTest::Walker>([&](Framework::Networking::Replication::Ref<WorldTest::Walker> &walker) {
            stepped += WorldTest::StepsOf(walker);
        });
        EQUALS(stepped, 3);
        EQUALS(world.HeldByThisThread(), false);
    });

    IT("runs work put off until the thread holds nothing", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world     = fixture.world;
        const uint64_t a = fixture.Make<WorldTest::Walker>();
        int ran          = 0;
        Framework::Networking::Replication::World::WhenNoneHeld([&] {
            ++ran;
        });
        EQUALS(ran, 1);
        {
            auto walker = world.Write<WorldTest::Walker>(a);
            Framework::Networking::Replication::World::WhenNoneHeld([&] {
                ++ran;
            });
            {
                auto again = world.Read<WorldTest::Walker>(a);
            }
            EQUALS(ran, 1);
        }
        EQUALS(ran, 2);
    });

    IT("lets a thread that waited for the world in before the thread that lets it go and asks again at once", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        const uint64_t a                                 = fixture.Make<WorldTest::Walker>();
        // The tick holds the world for writing for most of its time, and is back for it within microseconds of
        // letting it go. A packet handler that wants to write, and one that wants to read, get in between.
        for (const bool writes : {true, false}) {
            std::atomic<bool> asking {false};
            std::atomic<int> handled {0};
            int seen[5] = {};
            int done    = 0;
            auto held   = world.Write<WorldTest::Walker>(a);
            std::thread packets([&] {
                for (int i = 0; i < 5; ++i) {
                    asking = true;
                    if (writes) {
                        auto walker = world.Write<WorldTest::Walker>(a);
                        ++handled;
                    }
                    else {
                        auto walker = world.Read<WorldTest::Walker>(a);
                        ++handled;
                    }
                    // The tick has the world again before this asks again.
                    while (asking) {
                        std::this_thread::yield();
                    }
                }
            });
            for (int &count : seen) {
                while (!asking) {
                    std::this_thread::yield();
                }
                // Until that thread waits for the world, which this one holds.
                const auto queued = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (!world.AwaitedByAnotherThread() && std::chrono::steady_clock::now() < queued) {
                    std::this_thread::yield();
                }
                held.Reset();
                held  = world.Write<WorldTest::Walker>(a);
                count = handled.load();
                // Kept out, it is let in now, so the test ends either way.
                held.Reset();
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (handled.load() == done && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::yield();
                }
                ++done;
                held   = world.Write<WorldTest::Walker>(a);
                asking = false;
            }
            held.Reset();
            packets.join();
            for (int i = 0; i < 5; ++i) {
                EQUALS(seen[i], i + 1);
            }
        }
    });

    IT("tells a thread that asked how long it waited for the world, and nothing when it did not wait", {
        WorldTest::Fixture fixture;
        Framework::Networking::Replication::World &world = fixture.world;
        const uint64_t a                                 = fixture.Make<WorldTest::Walker>();
        std::atomic<int> told {0};
        std::atomic<int64_t> waitedMs {-1};
        auto held = world.Write<WorldTest::Walker>(a);
        std::thread other([&] {
            Framework::Networking::Replication::World::SetOnWaited([&](std::chrono::steady_clock::duration waited) {
                waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(waited).count();
                ++told;
            });
            {
                auto walker = world.Read<WorldTest::Walker>(a);
            }
            // The world is free by now: not a wait.
            {
                auto walker = world.Write<WorldTest::Walker>(a);
            }
            Framework::Networking::Replication::World::SetOnWaited({});
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!world.AwaitedByAnotherThread() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        held.Reset();
        other.join();
        EQUALS(told.load(), 1);
        GREATEREQ(waitedMs.load(), 30);
    });
});
