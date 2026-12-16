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
    using namespace Framework::Networking::Replication;
    using namespace WorldTest;

    IT("gives an empty handle for an id that does not resolve, and for the wrong type", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();

        EQUALS(static_cast<bool>(world.Read<Walker>(walker + 1000)), false);
        EQUALS(static_cast<bool>(world.Write<Walker>(walker + 1000)), false);
        EQUALS(static_cast<bool>(world.Read<Prop>(walker)), false);
        EQUALS(static_cast<bool>(world.Write<Prop>(walker)), false);
        EQUALS(static_cast<bool>(world.Read<Walker>(walker)), true);
        EQUALS(static_cast<bool>(world.Read<Walker>(0)), false);
        EQUALS(world.HeldByThisThread(), false);
    });

    IT("gives a new entity the Framework's components and its type's", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();
        const auto handle     = world.Read<Walker>(walker);
        EQUALS(static_cast<bool>(handle), true);
        EQUALS(handle.Get<ServerId>()->value, walker);
        EQUALS(handle.Get<EntityType>()->id, EntityTypeId<Walker>());
        EQUALS(handle.TypeId(), EntityTypeId<Walker>());
        EQUALS(handle.Has<Transform>(), true);
        EQUALS(handle.Has<Ownership>(), true);
        EQUALS(handle.Has<Streaming>(), true);
        EQUALS(handle.Has<StateBag>(), true);
        EQUALS(handle.Has<Steps>(), true);
        EQUALS(handle.Has<Uses>(), false);
        EQUALS(handle.Get<Ownership>()->owner == MafiaNet::UNASSIGNED_PEER_GUID, true);
    });

    IT("reads and writes an entity through a handle", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();
        {
            Ref<Walker> handle = world.Write<Walker>(walker);
            EQUALS(static_cast<bool>(handle), true);
            EQUALS(handle.Id(), walker);
            handle.Set(Steps {7});
            AddSteps(handle, 1);
            handle.Modify<Transform>([](Transform &transform) {
                transform.position.x = 3.0f;
            });
        }
        ConstRef<Walker> handle = world.Read<Walker>(walker);
        EQUALS(static_cast<bool>(handle), true);
        EQUALS(StepsOf(handle), 8);
        EQUALS(handle.Get<Transform>()->position.x, 3.0f);
        EQUALS(handle->is_alive(), true);
    });

    IT("takes several entities at once whatever order they are asked in", {
        // On the heap and left there if the threads never finish: a deadlock then fails the test
        // instead of hanging it.
        auto *fixture    = new Fixture;
        auto *finished   = new std::atomic<int>(0);
        World &world     = fixture->world;
        const uint64_t a = fixture->Make<Walker>();
        const uint64_t b = fixture->Make<Prop>();

        constexpr int kIterations = 20000;
        std::thread forward([&world, finished, a, b] {
            for (int i = 0; i < kIterations; ++i) {
                auto [walker, prop] = world.Write<Walker, Prop>(a, b);
                AddSteps(walker, 1);
                AddUses(prop, 1);
            }
            ++*finished;
        });
        std::thread backward([&world, finished, a, b] {
            for (int i = 0; i < kIterations; ++i) {
                auto [prop, walker] = world.Write<Prop, Walker>(b, a);
                AddSteps(walker, 1);
                AddUses(prop, 1);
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
            auto [walker, prop] = world.Read<Walker, Prop>(a, b);
            EQUALS(StepsOf(walker), 2 * kIterations);
            EQUALS(UsesOf(prop), 2 * kIterations);
        }
        delete finished;
        delete fixture;
    });

    IT("fills both handles when one id is asked for twice: they nest on the one lock", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();
        {
            auto [first, second] = world.Write<Walker, Walker>(walker, walker);
            EQUALS(static_cast<bool>(first), true);
            EQUALS(static_cast<bool>(second), true);
            EQUALS(world.HeldByThisThread(), true);
        }
        EQUALS(world.HeldByThisThread(), false);
        auto [first, second] = world.Read<Walker, Walker>(walker, walker);
        EQUALS(static_cast<bool>(first), true);
        EQUALS(static_cast<bool>(second), true);
    });

    IT("destroys an entity at once, even from inside a handle's scope, and stops resolving its id", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();
        int tornDown          = 0;
        uint64_t named        = 0;
        fixture.manager->SetOnEntityDestroyed([&](uint64_t id) {
            ++tornDown;
            named = id;
        });
        {
            const ConstRef<Walker> handle = world.Read<Walker>(walker);
            EQUALS(StepsOf(handle), 0);
        }
        {
            Ref<Walker> handle = world.Write<Walker>(walker);
            EQUALS(world.Destroy(walker), true);
            EQUALS(tornDown, 1);
            EQUALS(named, walker);
            EQUALS(world.Destroy(walker), false);
            EQUALS(world.Exists(walker), false);
            EQUALS(static_cast<bool>(world.Read<Walker>(walker)), false);
        }
        EQUALS(tornDown, 1);
        EQUALS(world.IdsOf<AnyEntity>().empty(), true);
    });

    IT("hands a created entity over already held, before any other thread can take it", {
        Fixture fixture;
        World &world = fixture.world;
        {
            Ref<Walker> created = world.Create<Walker>();
            EQUALS(static_cast<bool>(created), true);
            EQUALS(world.HeldByThisThread(), true);
            created.Set(Steps {1});
        }
        EQUALS(world.HeldByThisThread(), false);

        // Another thread looks for a walker its creator has not finished with.
        std::atomic<bool> stop {false};
        std::atomic<int> sawUnfinished {0};
        std::thread watcher([&] {
            while (!stop) {
                world.ForEachRead<Walker>([&](ConstRef<Walker> &walker) {
                    if (StepsOf(walker) == 0) {
                        ++sawUnfinished;
                    }
                });
            }
        });
        for (int i = 0; i < 3000; ++i) {
            Ref<Walker> walker = world.Create<Walker>();
            walker.Set(Steps {1});
        }
        stop = true;
        watcher.join();
        EQUALS(sawUnfinished.load(), 0);
    });

    IT("keeps the tick off a new entity until its creator lets go, its creation callback included", {
        Fixture fixture;
        World &world                = fixture.world;
        ReplicationManager *manager = fixture.manager;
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
            Ref<Walker> created = world.Create<Walker>();
            letTheTickTry();
            created.Set(Steps {1});
            tickedWhileHeld = ticked;
        }
        tick.join();
        manager->SetOnEntityCreated({});
        EQUALS(tickedInCallback, false);
        EQUALS(tickedWhileHeld, false);
        EQUALS(ticked.load(), true);
    });

    IT("gives an empty handle to a thread that waited for an entity destroyed meanwhile", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();
        std::atomic<bool> asking {false};
        std::atomic<bool> answered {false};
        bool resolved          = true;
        bool answeredWhileHeld = true;
        bool destroyed         = false;
        std::thread waiter;
        {
            const Ref<Walker> handle = world.Write<Walker>(walker);
            waiter                   = std::thread([&] {
                asking   = true;
                resolved = static_cast<bool>(world.Write<Walker>(walker));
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
        EQUALS(static_cast<bool>(world.Read<Walker>(walker)), false);
    });

    IT("destroys an entity whose creation callback throws, and hands the exception on", {
        Fixture fixture;
        World &world  = fixture.world;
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
            const Ref<Walker> created = world.Create<Walker>();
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
        const uint64_t next = fixture.Make<Walker>();
        EQUALS(static_cast<bool>(world.Write<Walker>(next)), true);
    });

    IT("visits every entity of a type with the world held", {
        Fixture fixture;
        World &world = fixture.world;
        fixture.Make<Walker>();
        fixture.Make<Prop>();
        fixture.Make<Walker>();
        fixture.Make<Walker>();

        int visited     = 0;
        bool alwaysHeld = true;
        world.ForEach<Walker>([&](Ref<Walker> &walker) {
            ++visited;
            walker.Set(Steps {5});
            alwaysHeld = alwaysHeld && world.HeldByThisThread();
        });
        EQUALS(visited, 3);
        EQUALS(alwaysHeld, true);
        EQUALS(world.HeldByThisThread(), false);

        int stepped = 0;
        world.ForEach<Walker>([&](Ref<Walker> &walker) {
            stepped += StepsOf(walker);
        });
        EQUALS(stepped, 15);
    });

    IT("answers what type an id names and lists a type's ids", {
        Fixture fixture;
        World &world           = fixture.world;
        const uint64_t walkerA = fixture.Make<Walker>();
        const uint64_t prop    = fixture.Make<Prop>();
        const uint64_t walkerB = fixture.Make<Walker>();

        EQUALS(world.Is<Walker>(walkerA), true);
        EQUALS(world.Is<Prop>(walkerA), false);
        EQUALS(world.Is<AnyEntity>(walkerA), true);
        EQUALS(world.Is<Walker>(0), false);
        EQUALS(world.Is<Walker>(walkerB + 1000), false);
        EQUALS(world.Is<AnyEntity>(walkerB + 1000), false);

        const std::vector<uint64_t> walkers = world.IdsOf<Walker>();
        EQUALS(walkers.size(), size_t {2});
        EQUALS(walkers.size() == 2 && walkers[0] == std::min(walkerA, walkerB) && walkers[1] == std::max(walkerA, walkerB), true);
        EQUALS(world.IdsOf<Prop>().size(), size_t {1});
        EQUALS(world.IdsOf<AnyEntity>().size(), size_t {3});
        {
            // With a handle held: both nest on it.
            const Ref<Prop> held = world.Write<Prop>(prop);
            EQUALS(world.Is<Walker>(walkerA), true);
            EQUALS(world.IdsOf<Walker>().size(), size_t {2});
            EQUALS(world.HeldByThisThread(), true);
        }
        world.Destroy(walkerA);
        EQUALS(world.Is<Walker>(walkerA), false);
        EQUALS(world.IdsOf<Walker>().size(), size_t {1});
    });

    IT("builds a registered state in place", {
        Fixture fixture;
        World &world = fixture.world;
        world.EmplaceState<Ledger>(7);
        const ConstRef<Ledger> ledger = world.Read<Ledger>();
        EQUALS(static_cast<bool>(ledger), true);
        const int start = ledger ? ledger->start : 0;
        EQUALS(start, 7);
    });

    IT("reaches registered state alone and together with an entity", {
        Fixture fixture;
        World &world = fixture.world;
        world.RegisterState(std::make_unique<Registry>());
        const uint64_t walker = fixture.Make<Walker>();

        EQUALS(static_cast<bool>(world.Read<Unregistered>()), false);
        {
            Ref<Registry> registry = world.Write<Registry>();
            EQUALS(static_cast<bool>(registry), true);
            registry->records = 4;
        }
        {
            ConstRef<Registry> registry = world.Read<Registry>();
            EQUALS(static_cast<bool>(registry), true);
            EQUALS(registry->records, 4);
        }
        {
            auto [handle, registry] = world.Write<Walker, Registry>(walker);
            EQUALS(static_cast<bool>(handle), true);
            EQUALS(static_cast<bool>(registry), true);
            handle.Set(Steps {++registry->records});
        }
        auto [registry, handle] = world.Read<Registry, Walker>(walker);
        EQUALS(registry->records, 5);
        EQUALS(StepsOf(handle), 5);
    });

    IT("lets a destruction callback take a handle on another entity", {
        Fixture fixture;
        World &world     = fixture.world;
        const uint64_t a = fixture.Make<Walker>();
        const uint64_t b = fixture.Make<Walker>();
        const uint64_t c = fixture.Make<Prop>();
        int tornDown     = 0;
        fixture.manager->SetOnEntityDestroyed([&](uint64_t) {
            ++tornDown;
            Ref<Prop> other = world.Write<Prop>(c);
            if (other) {
                AddUses(other, 1);
            }
        });
        {
            auto [first, second] = world.Write<Walker, Walker>(a, b);
            EQUALS(world.Destroy(a), true);
            EQUALS(world.Destroy(b), true);
        }
        fixture.manager->SetOnEntityDestroyed({});
        EQUALS(tornDown, 2);
        EQUALS(UsesOf(world.Read<Prop>(c)), 2);
    });

    IT("reaches an entity of any type, and creates one by type id", {
        Fixture fixture;
        World &world          = fixture.world;
        const uint64_t walker = fixture.Make<Walker>();
        const uint64_t prop   = fixture.Make<Prop>();
        {
            const Ref<AnyEntity> any = world.Write<AnyEntity>(prop);
            EQUALS(static_cast<bool>(any), true);
            EQUALS(any.Id(), prop);
            EQUALS(any.TypeId(), EntityTypeId<Prop>());
        }
        EQUALS(static_cast<bool>(world.Read<AnyEntity>(walker + prop + 1)), false);
        {
            auto [base, typed] = world.Read<AnyEntity, Prop>(walker, prop);
            EQUALS(static_cast<bool>(base), true);
            EQUALS(static_cast<bool>(typed), true);
        }
        int visited = 0;
        world.ForEach<AnyEntity>([&](Ref<AnyEntity> &) {
            ++visited;
        });
        EQUALS(visited, 2);

        uint64_t made = 0;
        {
            const Ref<AnyEntity> created = world.Create(EntityTypeId<Prop>());
            EQUALS(static_cast<bool>(created), true);
            made = created.Id();
        }
        EQUALS(static_cast<bool>(world.Read<Prop>(made)), true);
        EQUALS(static_cast<bool>(world.Create(0x12345678u)), false);
    });

    IT("tells a state-change handler of a write at once, with the writer still holding the entity", {
        Fixture fixture;
        World &world            = fixture.world;
        const uint64_t walker   = fixture.Make<Walker>();
        int calls               = 0;
        bool heldInHandler      = false;
        uint64_t namedEntity    = 0;
        bool reachedTheEntity   = false;
        const auto subscription = fixture.manager->AddStateChangeHandler({}, [&](const StateChange &change) {
            ++calls;
            heldInHandler = world.HeldByThisThread();
            namedEntity   = change.entity;
            // What a script's handler does: read the entity it was told about, which nests.
            reachedTheEntity = static_cast<bool>(world.Read<Walker>(change.entity));
        });
        {
            const Ref<Walker> held = world.Write<Walker>(walker);
            StateValue value;
            value.type   = StateValue::Type::Number;
            value.number = 4.0;
            EQUALS(StateBag::Set(held.Entity(), "fuel", value) == StateBag::WriteResult::Applied, true);
            EQUALS(calls, 1);
        }
        fixture.manager->RemoveStateChangeHandler(subscription);
        EQUALS(calls, 1);
        EQUALS(heldInHandler, true);
        EQUALS(namedEntity, walker);
        EQUALS(reachedTheEntity, true);
    });

    IT("keeps the viewer map by id, and moves the Avatar component with it", {
        Fixture fixture;
        World &world                  = fixture.world;
        ReplicationManager *manager   = fixture.manager;
        const uint64_t first          = fixture.Make<Walker>();
        const uint64_t second         = fixture.Make<Walker>();
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(81));
        EQUALS(manager->GetViewerId(guid), uint64_t {0});

        manager->SetViewer(guid, first);
        EQUALS(manager->GetViewerId(guid), first);
        EQUALS(world.Read<Walker>(first).Has<Avatar>(), true);
        EQUALS(world.Read<Walker>(first).Get<Avatar>()->player == guid, true);

        // A replaced avatar loses the component at once.
        manager->SetViewer(guid, second);
        EQUALS(manager->GetViewerId(guid), second);
        EQUALS(world.Read<Walker>(first).Has<Avatar>(), false);
        EQUALS(world.Read<Walker>(second).Has<Avatar>(), true);
        EQUALS(manager->GetViewerIds().size(), size_t {1});

        // From inside a handle's scope too: the calls nest on it.
        {
            const Ref<Walker> held = world.Write<Walker>(first);
            manager->SetViewer(guid, held.Id());
            EQUALS(held.Has<Avatar>(), true);
        }
        EQUALS(world.Read<Walker>(second).Has<Avatar>(), false);

        manager->ClearViewer(guid);
        EQUALS(manager->GetViewerId(guid), uint64_t {0});
        EQUALS(manager->GetViewerIds().empty(), true);
        EQUALS(world.Read<Walker>(first).Has<Avatar>(), false);
    });

    IT("sets a player's avatar up through its handle, and leaves an empty handle alone", {
        Fixture fixture;
        World &world                  = fixture.world;
        ReplicationManager &manager   = *fixture.manager;
        const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(91));
        uint64_t avatar               = 0;
        uint64_t prop                 = 0;
        {
            const Ref<Walker> created = world.Create<Walker>();
            Framework::World::Archetypes::PlayerArchetype().SetupServer<Walker>(manager, created, guid);
            avatar = created.Id();
        }
        {
            // No such connection: the server keeps the entity.
            const Ref<Prop> created = world.Create<Prop>();
            Framework::World::Archetypes::StreamingArchetype().SetupServer<Prop>(manager, created, guid);
            prop = created.Id();
        }
        Framework::World::Archetypes::PlayerArchetype().SetupServer<Walker>(manager, world.Write<Walker>(avatar + prop + 1), guid);

        EQUALS(manager.GetViewerId(guid), avatar);
        EQUALS(manager.GetViewerIds().size(), size_t {1});
        EQUALS(world.Read<Walker>(avatar).Has<Avatar>(), true);
        EQUALS(world.Read<Prop>(prop).Has<Avatar>(), false);
        EQUALS(manager.GetOwner(prop) == MafiaNet::UNASSIGNED_PEER_GUID, true);
    });

    IT("says whether an id names an entity, from inside a handle's scope too", {
        Fixture fixture;
        World &world     = fixture.world;
        const uint64_t a = fixture.Make<Walker>();
        const uint64_t b = fixture.Make<Prop>();

        EQUALS(world.Exists(a), true);
        EQUALS(world.Exists(b), true);
        EQUALS(world.Exists(0), false);
        EQUALS(world.Exists(b + 1000), false);
        {
            const auto walker = world.Write<Walker>(a);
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
        Fixture fixture;
        World &world     = fixture.world;
        const uint64_t a = fixture.Make<Walker>();
        const uint64_t b = fixture.Make<Prop>();

        EQUALS(world.TypeIdOf(a), EntityTypeId<Walker>());
        EQUALS(world.TypeIdOf(b), EntityTypeId<Prop>());
        EQUALS(world.TypeIdOf(b + 1000), 0u);
        uint32_t whileHeld = 0;
        {
            auto [walker, prop] = world.Write<Walker, Prop>(a, b);
            whileHeld           = world.TypeIdOf(a);
        }
        EQUALS(whileHeld, EntityTypeId<Walker>());
        EQUALS(world.Destroy(a), true);
        EQUALS(world.TypeIdOf(a), 0u);
    });

    IT("gives an entity's id through either kind of handle, and 0 through an empty one", {
        Fixture fixture;
        World &world     = fixture.world;
        const uint64_t a = fixture.Make<Walker>();

        EQUALS(world.Read<Walker>(a).Id(), a);
        EQUALS(world.Write<Walker>(a).Id(), a);
        EQUALS(world.Read<Walker>(a + 1000).Id(), uint64_t {0});
        const Ref<Walker> empty;
        EQUALS(empty.Id(), uint64_t {0});
        EQUALS(empty.TypeId(), 0u);
        EQUALS(world.Read<AnyEntity>(a).Id(), a);
    });

    IT("lets a handle go before the end of its scope", {
        Fixture fixture;
        World &world     = fixture.world;
        const uint64_t a = fixture.Make<Walker>();
        const uint64_t b = fixture.Make<Prop>();

        auto prop = world.Read<Prop>(b);
        EQUALS(world.HeldByThisThread(), true);
        prop.Reset();
        EQUALS(static_cast<bool>(prop), false);
        EQUALS(prop.Id(), uint64_t {0});
        EQUALS(world.HeldByThisThread(), false);
        // Which is what makes asking to write legal after a read.
        auto walker = world.Write<Walker>(a);
        EQUALS(static_cast<bool>(walker), true);
        walker.Reset();
        EQUALS(world.HeldByThisThread(), false);
        // Again does nothing.
        prop.Reset();
        walker.Reset();
        EQUALS(world.HeldByThisThread(), false);
        EQUALS(static_cast<bool>(world.Write<Walker>(a)), true);
    });

    IT("visits entities for reading, and stops a walk when its callback says so", {
        Fixture fixture;
        World &world = fixture.world;
        std::vector<uint64_t> walkers;
        for (int i = 0; i < 5; ++i) {
            walkers.push_back(fixture.Make<Walker>());
        }
        fixture.Make<Prop>();

        // Reading: every walker, by ascending id, shared with another reader.
        std::vector<uint64_t> read;
        std::atomic<int> shared {0};
        world.ForEachRead<Walker>([&](ConstRef<Walker> &walker) {
            read.push_back(walker.Id());
            std::thread other([&] {
                if (world.Read<Walker>(read.back())) {
                    ++shared;
                }
            });
            other.join();
        });
        EQUALS(read == walkers, true);
        EQUALS(shared.load(), 5);

        int visited = 0;
        world.ForEachRead<Walker>([&](ConstRef<Walker> &) {
            return ++visited == 3 ? Walk::Stop : Walk::Continue;
        });
        EQUALS(visited, 3);
        int written = 0;
        world.ForEach<Walker>([&](Ref<Walker> &walker) {
            AddSteps(walker, 1);
            return ++written == 3 ? Walk::Stop : Walk::Continue;
        });
        EQUALS(written, 3);
        int stepped = 0;
        world.ForEach<Walker>([&](Ref<Walker> &walker) {
            stepped += StepsOf(walker);
        });
        EQUALS(stepped, 3);
        EQUALS(world.HeldByThisThread(), false);
    });

    IT("runs work put off until the thread holds nothing", {
        Fixture fixture;
        World &world     = fixture.world;
        const uint64_t a = fixture.Make<Walker>();
        int ran          = 0;
        World::WhenNoneHeld([&] {
            ++ran;
        });
        EQUALS(ran, 1);
        {
            auto walker = world.Write<Walker>(a);
            World::WhenNoneHeld([&] {
                ++ran;
            });
            {
                auto again = world.Read<Walker>(a);
            }
            EQUALS(ran, 1);
        }
        EQUALS(ran, 2);
    });
});
