/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// What a server tick's replication costs as players gather: one ReplicationManager::Update, the pass in
// which MafiaNet receives, works out interest, and spawns, despawns and sends changes for every
// connection. Clients are real NetworkClients on loopback in this process; only the server's pass is
// timed, the clients' updates and the packet drain are not.
//
// Players and NPCs crowd a hub a few hundred metres across and move every tick, with the streaming
// setup of a game in centimetres (100 m cells, 500 m view, NPCs budgeted). Build it in RelWithDebInfo
// or Release; a Debug number says little.
//
//   FrameworkReplicationBench [players...]     default: 50 100 164 250

#include "logging/logger.h"
#include "networking/network_client.h"
#include "networking/network_peer.h"
#include "networking/network_server.h"
#include "networking/replication/components.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {
    using Clock = std::chrono::steady_clock;

    struct Human final {
        static constexpr const char *kTypeName = "Bench::Human";
    };
    struct Npc final {
        static constexpr const char *kTypeName = "Bench::Npc";
    };

    constexpr int kWarmupTicks   = 60;
    constexpr int kMeasuredTicks = 300;
    constexpr int kNpcs          = 600;
    constexpr float kHubRadius   = 30000.0f; // 300 m

    struct Result {
        bool ok = false;
        double meanMs, p50Ms, p99Ms, maxMs;
    };

    double Percentile(std::vector<double> samples, double p) {
        std::sort(samples.begin(), samples.end());
        return samples[std::min(samples.size() - 1, static_cast<size_t>(p * samples.size()))];
    }

    void Place(Framework::Networking::Replication::World &world, Framework::Networking::Replication::EntityId id, const glm::vec3 &position) {
        auto entity = world.Write(id);
        entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
            transform.position = position;
        });
        entity.Modify<Framework::Networking::Replication::Streaming>([](Framework::Networking::Replication::Streaming &streaming) {
            streaming.range = 50000.0f;
        });
    }

    Result Run(int players) {
        auto server        = std::make_unique<Framework::Networking::NetworkServer>();
        int32_t port       = 0;
        std::mt19937 rng(1234);
        Framework::Networking::AdmissionSettings admission;
        admission.pendingConnections           = static_cast<uint16_t>(std::min(players, 1000));
        admission.pendingConnectionsPerAddress = admission.pendingConnections;
        for (int attempt = 0; attempt < 8 && port == 0; ++attempt) {
            const int32_t candidate = 42000 + static_cast<int32_t>(rng() % 20000);
            if (server->Init("127.0.0.1", candidate, players, "", admission)) {
                port = candidate;
            }
            else {
                server = std::make_unique<Framework::Networking::NetworkServer>();
            }
        }
        if (port == 0) {
            return {};
        }
        server->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        Framework::Networking::Replication::ReplicationManager *manager = server->GetReplicationManager();
        manager->ConfigureGrid(10000.0f, -2000000.0f, 2000000.0f);
        manager->SetInterestStreamOutMargin(0.1f);
        manager->SetInterestBudget(Framework::Networking::Replication::EntityTypeId<Npc>(), 64);
        manager->Start();
        Framework::Networking::Replication::World &world = manager->GetWorld();

        std::uniform_real_distribution<float> spread(-kHubRadius, kHubRadius);
        std::uniform_real_distribution<float> step(-150.0f, 150.0f);
        std::vector<Framework::Networking::Replication::EntityId> movers;
        for (int i = 0; i < kNpcs; ++i) {
            const Framework::Networking::Replication::EntityId id = world.Create<Npc>().Id();
            Place(world, id, glm::vec3(spread(rng), 0.0f, spread(rng)));
            movers.push_back(id);
        }

        std::vector<std::unique_ptr<Framework::Networking::NetworkClient>> clients;
        for (int i = 0; i < players; ++i) {
            clients.push_back(std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1"));
            clients.back()->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
            if (!clients.back()->Connect("127.0.0.1", port, "", "")) {
                return {};
            }
        }
        const auto pump = [&] {
            server->DrainPackets();
            for (auto &client : clients) {
                client->Update();
            }
        };
        // Every client's replication is running before anyone is given an avatar.
        const auto deadline = Clock::now() + std::chrono::seconds(60);
        size_t joined       = 0;
        while (joined < clients.size() && Clock::now() < deadline) {
            server->Update();
            pump();
            joined = 0;
            for (auto &client : clients) {
                joined += manager->HasConnection(MafiaNet::ToPeerGuid(client->GetPeer()->GetMyGUID())) ? 1 : 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (joined < clients.size()) {
            return {};
        }
        for (auto &client : clients) {
            const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(client->GetPeer()->GetMyGUID());
            const Framework::Networking::Replication::EntityId id             = world.Create<Human>().Id();
            Place(world, id, glm::vec3(spread(rng), 0.0f, spread(rng)));
            manager->SetOwner(id, guid);
            manager->SetViewer(guid, id);
            movers.push_back(id);
        }

        std::vector<double> ticks;
        for (int tick = 0; tick < kWarmupTicks + kMeasuredTicks; ++tick) {
            world.ForEach<Framework::Networking::Replication::AnyEntity>([&](Framework::Networking::Replication::Ref<Framework::Networking::Replication::AnyEntity> &entity) {
                entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
                    transform.position.x = std::clamp(transform.position.x + step(rng), -kHubRadius, kHubRadius);
                    transform.position.z = std::clamp(transform.position.z + step(rng), -kHubRadius, kHubRadius);
                });
            });
            const auto start = Clock::now();
            server->Update();
            const auto end = Clock::now();
            pump();
            if (tick >= kWarmupTicks) {
                ticks.push_back(std::chrono::duration<double, std::milli>(end - start).count());
            }
        }

        clients.clear();
        server->Shutdown();

        double sum = 0;
        for (double x : ticks) {
            sum += x;
        }
        return {true, sum / ticks.size(), Percentile(ticks, 0.5), Percentile(ticks, 0.99), Percentile(ticks, 1.0)};
    }
} // namespace

int main(int argc, char **argv) {
    Framework::Logging::GetInstance()->PauseLogging(true);
    Framework::Networking::Replication::EntityRegistry::Get().Register<Human>();
    Framework::Networking::Replication::EntityRegistry::Get().Register<Npc>();
    std::vector<int> counts;
    for (int i = 1; i < argc; ++i) {
        counts.push_back(std::atoi(argv[i]));
    }
    if (counts.empty()) {
        counts = {50, 100, 164, 250};
    }
    std::printf("%d NPCs in a %.0f m hub, %d measured ticks\n", kNpcs, kHubRadius * 2 / 100, kMeasuredTicks);
    std::printf("%8s | %9s %9s %9s %9s\n", "players", "mean ms", "p50 ms", "p99 ms", "max ms");
    for (const int players : counts) {
        const Result r = Run(players);
        if (!r.ok) {
            std::fprintf(stderr, "%d players: the clients did not all get in\n", players);
            return 1;
        }
        std::printf("%8d | %9.2f %9.2f %9.2f %9.2f\n", players, r.meanMs, r.p50Ms, r.p99Ms, r.maxMs);
    }
    return 0;
}
