/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "server_commands.h"

#include "../instance.h"

#include <devtools/text.h>
#include <networking/network_server.h>
#include <networking/replication/entity_registry.h>

#include <mafianet/ecs.h>
#include <mafianet/interest_grid.h>
#include <mafianet/statistics.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

namespace Framework::Integrations::Server {
    namespace {
        // The ids a list holds at most; the count beside it is whole.
        constexpr size_t kMaxListed = 200;

        MafiaNet::PeerGuid PlayerParam(const nlohmann::json &params) {
            const auto guid = Framework::Devtools::ParseGuid(params.at("player").get<std::string>());
            if (!guid) {
                throw Framework::Devtools::CommandError("'player' is a connection's guid in decimal, as net.clients gives it");
            }
            return static_cast<MafiaNet::PeerGuid>(*guid);
        }

        flecs::entity ClientOf(Framework::Networking::Replication::ReplicationManager &manager, flecs::world &world, MafiaNet::PeerGuid guid) {
            const flecs::entity client = manager.FindClient(guid);
            if (!client || !client.has<MafiaNet::ecs::ConnectedClient>()) {
                throw Framework::Devtools::CommandError("no connection has the guid " + Framework::Devtools::GuidText(static_cast<uint64_t>(guid)));
            }
            (void)world;
            return client;
        }

        nlohmann::json Clients(Framework::Networking::NetworkServer &network, Framework::Networking::Replication::ReplicationManager &manager, flecs::world &world) {
            nlohmann::json clients = nlohmann::json::array();
            world.each([&](flecs::entity entity, const MafiaNet::ecs::ConnectedClient &client) {
                // One that closed keeps its entity until the next replication pass, which a paused server does not run.
                if (manager.FindClient(client.guid) != entity) {
                    return;
                }
                const MafiaNet::RakNetGUID guid = network.GetPeer()->GetGuidFromSystemAddress(client.address);
                const auto identity             = network.GetPeerIdentity(guid);
                const auto avatar               = manager.GetViewerId(client.guid);
                nlohmann::json row {{"guid", Framework::Devtools::GuidText(static_cast<uint64_t>(client.guid))}, {"name", identity ? nlohmann::json(identity->name) : nlohmann::json(nullptr)}, {"address", network.GetAddress(guid)}, {"pingMs", network.GetPing(guid)},
                    {"joined", network.IsPlayer(guid)}, {"replicating", entity.has<MafiaNet::ecs::Admitted>()}, {"avatar", avatar != 0 ? nlohmann::json(avatar) : nlohmann::json(nullptr)}};
                MafiaNet::RakNetStatistics transport {};
                if (network.GetPeer()->GetStatistics(client.address, &transport) != nullptr) {
                    row["bytesSentPerSecond"]     = transport.valueOverLastSecond[MafiaNet::ACTUAL_BYTES_SENT];
                    row["bytesReceivedPerSecond"] = transport.valueOverLastSecond[MafiaNet::ACTUAL_BYTES_RECEIVED];
                    row["packetLoss"]             = transport.packetlossLastSecond;
                }
                clients.push_back(std::move(row));
            });
            return {{"clients", std::move(clients)}};
        }

        nlohmann::json PointJson(const MafiaNet::SpatialPoint &point) {
            return {point.x, point.y};
        }

        nlohmann::json PlayerInterest(Framework::Networking::Replication::ReplicationManager &manager, flecs::world &world, MafiaNet::PeerGuid guid) {
            const flecs::entity client = ClientOf(manager, world, guid);
            std::vector<flecs::entity_t> visible;
            MafiaNet::ecs::VisibleEntities(world, client, visible);
            std::map<std::string, uint64_t> byType;
            nlohmann::json listed = nlohmann::json::array();
            for (const flecs::entity_t id : visible) {
                const flecs::entity entity = world.entity(id);
                const auto *type           = entity.try_get<Framework::Networking::Replication::EntityType>();
                const auto *registered     = type != nullptr ? Framework::Networking::Replication::EntityRegistry::Get().Find(type->id) : nullptr;
                ++byType[registered != nullptr ? registered->name : "(unregistered)"];
                if (listed.size() < kMaxListed) {
                    listed.push_back(Framework::Networking::Replication::IdOf(entity));
                }
            }
            nlohmann::json observer = nullptr;
            if (const auto *view = client.try_get<MafiaNet::ecs::InterestObserver>()) {
                observer = {{"position", PointJson(view->position)}, {"enterRadius", view->enterRadius}, {"leaveRadius", view->leaveRadius}, {"dimension", view->dimension}, {"visibleLimit", view->visibleLimit}};
            }
            const auto avatar = manager.GetViewerId(guid);
            return {{"avatar", avatar != 0 ? nlohmann::json(avatar) : nlohmann::json(nullptr)}, {"replicating", client.has<MafiaNet::ecs::Admitted>()}, {"observer", std::move(observer)}, {"visibleCount", visible.size()}, {"visibleByType", byType}, {"visible", std::move(listed)}};
        }

        nlohmann::json Grid(const InstanceOptions &options, flecs::world &world, size_t limit) {
            struct Cell {
                uint32_t entities  = 0;
                uint32_t observers = 0;
            };
            const double size    = options.worldConfig.streamCellSize;
            const double minimum = options.worldConfig.streamWorldMin;
            const double maximum = options.worldConfig.streamWorldMax;
            const auto *grid     = MafiaNet::ecs::GetInterestGrid(world);
            if (grid == nullptr || size <= 0.0) {
                return {{"enabled", false}, {"cellSize", size}, {"worldMin", minimum}, {"worldMax", maximum}};
            }
            // The outer edge belongs to the last cell.
            const auto last   = static_cast<int64_t>(std::ceil((maximum - minimum) / size)) - 1;
            const auto cellAt = [&](double coordinate) {
                return std::min(static_cast<int64_t>(std::floor((coordinate - minimum) / size)), last);
            };
            std::map<std::pair<int64_t, int64_t>, Cell> cells;
            uint64_t outside = 0;
            const auto count = [&](const MafiaNet::SpatialPoint &point, uint32_t Cell::*what) {
                // As the grid files them; a position off the grid (or a NaN) is seen by nobody.
                if (!(point.x >= minimum && point.x <= maximum && point.y >= minimum && point.y <= maximum)) {
                    ++outside;
                    return;
                }
                ++(cells[{cellAt(point.x), cellAt(point.y)}].*what);
            };
            world.each([&](const MafiaNet::ecs::Spatial &spatial) {
                count(spatial.position, &Cell::entities);
            });
            world.each([&](const MafiaNet::ecs::InterestObserver &observer) {
                count(observer.position, &Cell::observers);
            });

            std::vector<std::pair<std::pair<int64_t, int64_t>, Cell>> densest(cells.begin(), cells.end());
            std::ranges::stable_sort(densest, std::ranges::greater {}, [](const auto &cell) {
                return cell.second.entities + cell.second.observers;
            });
            densest.resize(std::min(densest.size(), limit));
            nlohmann::json list = nlohmann::json::array();
            for (const auto &[at, cell] : densest) {
                list.push_back({{"cell", {at.first, at.second}}, {"from", {minimum + static_cast<double>(at.first) * size, minimum + static_cast<double>(at.second) * size}}, {"entities", cell.entities}, {"observers", cell.observers}});
            }
            const auto stats = grid->GetStatistics();
            return {{"enabled", true}, {"cellSize", size}, {"worldMin", minimum}, {"worldMax", maximum}, {"occupiedCells", cells.size()}, {"offGrid", outside}, {"densest", std::move(list)},
                {"stats", {{"observersRebuilt", stats.observersRebuilt}, {"observersDeferred", stats.observersDeferred}, {"cellsVisited", stats.cellsVisited}, {"candidatesInspected", stats.candidatesInspected}, {"categoryCapped", stats.categoryCapped}}}};
        }
    } // namespace

    void RegisterNetworkCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;
        using Manager       = Framework::Networking::Replication::ReplicationManager;
        auto *network       = &sources.network;
        const auto *options = &sources.options;
        const auto source   = sources.replication;
        const nlohmann::json player {{"type", "string"}, {"minLength", 1}, {"description", "a connection's guid, as net.clients gives it"}};

        registry.Add({"host.info", "What this server runs: the mod and its version, the game's, the port, whether it accepts connections, its tick rate and whether it is in development mode.", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads,
            [network, options, tickInterval = sources.tickInterval](const nlohmann::json &) -> nlohmann::json {
                return {{"role", "server"}, {"mod", options->modName}, {"modVersion", options->modVersion}, {"game", options->gameName}, {"gameVersion", options->gameVersion}, {"listening", network->GetPeer()->IsActive()}, {"port", options->bindPort},
                    {"tickRateHz", 1.0 / tickInterval()}, {"developmentMode", options->developmentMode}};
            }});
        registry.Add({"net.status", "The server's session: address, connections (downloading ones included), players joined, limits, and what was dropped since the start: messages over a client's rate, script events over theirs, payloads cut short.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [network, options, dropped = sources.clientEventsDropped](const nlohmann::json &) -> nlohmann::json {
                return {{"host", options->bindHost}, {"port", options->bindPort}, {"passworded", !options->bindPassword.empty()}, {"connections", network->GetPlayerCount()}, {"joined", network->GetJoinedPlayerCount()}, {"maxPlayers", options->maxPlayers},
                    {"maxDownloading", options->maxDownloading}, {"rpcsRateLimited", network->RPCsRateLimited()}, {"clientEventsDropped", dropped()}, {"shortPayloadsDropped", network->ShortPayloadsDropped()}};
            }});
        registry.Add({"net.clients", "The connections: guid (a string: other commands take it as `player`), name, address, ping, traffic and packet loss over the last second, whether the player joined, whether entities replicate to it, and its `avatar`'s networkId.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [network, source](const nlohmann::json &) {
                return Framework::Devtools::WithWorld(source, [&](Manager &manager, flecs::world &world) {
                    return Clients(*network, manager, world);
                });
            }});
        registry.Add({"net.kick", "Disconnect a player; the client is shown `reason`.", Framework::Devtools::ObjectSchema({{"player", player}, {"reason", {{"type", "string"}, {"maxLength", 256}}}}, {"player"}), Affinity::Tick, Effect::Changes,
            [network, source](const nlohmann::json &params) -> nlohmann::json {
                const MafiaNet::PeerGuid guid = PlayerParam(params);
                MafiaNet::RakNetGUID connection;
                Framework::Devtools::WithWorld(source, [&](Manager &manager, flecs::world &world) -> nlohmann::json {
                    connection = network->GetPeer()->GetGuidFromSystemAddress(ClientOf(manager, world, guid).get<MafiaNet::ecs::ConnectedClient>().address);
                    return {};
                });
                network->KickPlayer(connection, Framework::Networking::DisconnectionReason::KICKED_CUSTOM, params.value("reason", std::string("Kicked")));
                return {{"kicked", params.at("player")}};
            }});
        registry.Add({"net.interest.player",
            "What one player is sent: where interest looks from (`observer`: its position on the ground plane, radii, dimension), how many entities the client has now, by type, and the networkIds of the first 200. For why it lacks one, compare with net.replication.entity and the entity's Streaming.",
            Framework::Devtools::ObjectSchema({{"player", player}}, {"player"}), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                return Framework::Devtools::WithWorld(source, [&](Manager &manager, flecs::world &world) {
                    return PlayerInterest(manager, world, PlayerParam(params));
                });
            }});
        registry.Add({"net.interest.grid",
            "The interest grid, when it is `enabled`: its cells' size and bounds, the `limit` (default 20) cells with the most entities and observers, how many are `offGrid` (outside the bounds: nobody is sent those), and what rebuilding it has cost.",
            Framework::Devtools::ObjectSchema({{"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}), Affinity::Tick, Effect::Reads, [options, source](const nlohmann::json &params) {
                return Framework::Devtools::WithWorld(source, [&](Manager &, flecs::world &world) {
                    return Grid(*options, world, params.value("limit", size_t {20}));
                });
            }});
    }
} // namespace Framework::Integrations::Server
