/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "event_log.h"
#include "registry.h"
#include "sample_window.h"

#include <networking/replication/replication_manager.h>

#include <flecs.h>

#include <functional>
#include <memory>
#include <unordered_map>

namespace Framework::Devtools {
    // Where this process's replication manager is now; null while there is none.
    using ReplicationSource = std::function<Networking::Replication::ReplicationManager *()>;

    // Runs fn(manager, world) with the world held for writing. Throws CommandError when there is no world.
    template <typename Fn>
    nlohmann::json WithWorld(const ReplicationSource &source, Fn &&fn) {
        Networking::Replication::ReplicationManager *manager = source();
        if (manager == nullptr || !manager->HasWorld()) {
            throw CommandError("this process has no replicated world now");
        }
        return manager->GetWorld().WithFlecs([&](flecs::world &world) -> nlohmann::json {
            return fn(*manager, world);
        });
    }

    // Members of the Framework's own components, so that flecs can write and read them as JSON. Only for the
    // devtools: what replicates them is their codecs, and the protocol hash is the same with and without.
    void RegisterReflection(flecs::world &world);

    // What the devtools put in a flecs world: the reflection above, observers that record what happens to
    // entities, and the time each system takes.
    class WorldProbe final {
      public:
        explicit WorldProbe(std::shared_ptr<EventLog> events): _events(std::move(events)) {}

        // Prepares the manager's world the first time it sees it, then takes one sample of each system that ran
        // since the last call. Once per tick, on the thread that ticks; it holds the world itself.
        void Sample(Networking::Replication::ReplicationManager &manager);

        struct System {
            SampleWindow window;
            float spentBefore = 0.0f; // flecs's running total at the last sample, seconds
        };
        // By system entity. For the thread that samples.
        const std::unordered_map<flecs::entity_t, System> &Systems() const {
            return _systems;
        }

      private:
        void Attach(flecs::world &world, bool isServer);

        std::shared_ptr<EventLog> _events;
        std::unordered_map<flecs::entity_t, System> _systems;
    };
} // namespace Framework::Devtools
