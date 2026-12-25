/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "commands.h"

#include "text.h"

#include <networking/replication/components.h>
#include <networking/replication/entity_registry.h>

#include <mafianet/ecs.h>

#include <optional>
#include <utility>
#include <vector>

namespace Framework::Devtools {
    namespace {
        nlohmann::json GuidJson(MafiaNet::PeerGuid guid) {
            return guid != MafiaNet::UNASSIGNED_PEER_GUID ? nlohmann::json(GuidText(static_cast<uint64_t>(guid))) : nlohmann::json(nullptr);
        }

        void Add(nlohmann::json &sum, const MafiaNet::ecs::ReplicationStats &stats) {
            const auto add = [&sum](const char *name, uint64_t value) {
                sum[name] = sum.value(name, uint64_t {0}) + value;
            };
            add("updateMessages", stats.updateMessages);
            add("updateBytes", stats.updateBytes);
            add("mutationMessages", stats.mutationMessages);
            add("mutationBytes", stats.mutationBytes);
            add("spawns", stats.spawns);
            add("despawns", stats.despawns);
            add("insertions", stats.insertions);
            add("removals", stats.removals);
            add("mutations", stats.mutations);
            add("acks", stats.acks);
            add("rejected", stats.rejected);
            add("deferredSpawns", stats.deferredSpawns);
            add("deferredMutations", stats.deferredMutations);
            add("ownerWrites", stats.ownerWrites);
            add("ownerWritesRefused", stats.ownerWritesRefused);
            add("originAdjusted", stats.originAdjusted);
            add("messagesRateLimited", stats.messagesRateLimited);
            add("messageFloods", stats.messageFloods);
            add("presentedExtrapolated", stats.presentedExtrapolated);
            add("presentedSnaps", stats.presentedSnaps);
        }

        nlohmann::json Stats(Networking::Replication::ReplicationManager &manager, flecs::world &world, const nlohmann::json &params) {
            std::optional<uint64_t> asked;
            if (params.contains("player")) {
                asked = ParseGuid(params.at("player").get<std::string>());
                if (!asked || !manager.IsServer()) {
                    throw CommandError(manager.IsServer() ? "'player' is a connection's guid in decimal, as net.clients gives it" : "a client only has its own statistics; leave 'player' out");
                }
            }
            nlohmann::json sum  = nlohmann::json::object();
            uint32_t clients    = 0;
            const auto *tick    = world.try_get<MafiaNet::ecs::ReplicationTick>();
            nlohmann::json more = {{"tick", tick != nullptr ? tick->value : 0}, {"protocolHash", GuidText(MafiaNet::ecs::ProtocolHash(world))}};
            if (manager.IsServer()) {
                world.each([&](const MafiaNet::ecs::ConnectedClient &client, const MafiaNet::ecs::ReplicationStats &stats) {
                    if (!asked || static_cast<uint64_t>(client.guid) == *asked) {
                        Add(sum, stats);
                        ++clients;
                    }
                });
                if (asked && clients == 0) {
                    throw CommandError("no connection has the guid " + GuidText(*asked));
                }
                more["clients"] = clients;
            }
            else {
                if (const auto *stats = world.try_get<MafiaNet::ecs::ReplicationStats>()) {
                    Add(sum, *stats);
                }
                if (const auto *timeline = world.try_get<MafiaNet::ecs::Timeline>()) {
                    more["latestServerTick"]  = timeline->latestServerTick;
                    more["interpolationTick"] = timeline->interpolationTick;
                    more["serverTickMs"]      = timeline->tickMs;
                }
            }
            more["stats"] = std::move(sum);
            return more;
        }

        nlohmann::json Entity(Networking::Replication::ReplicationManager &manager, flecs::world &world, const nlohmann::json &params) {
            const flecs::entity entity = ResolveEntity(world, params);
            const uint64_t id          = Networking::Replication::IdOf(entity);
            const auto *type           = entity.try_get<Networking::Replication::EntityType>();
            const auto *registered     = type != nullptr ? Networking::Replication::EntityRegistry::Get().Find(type->id) : nullptr;
            const auto *ownership      = entity.try_get<Networking::Replication::Ownership>();
            const auto *avatar         = entity.try_get<Networking::Replication::Avatar>();
            nlohmann::json components  = nlohmann::json::array();
            entity.each([&components](flecs::id component) {
                if (component.is_entity() && component.entity().has<MafiaNet::ecs::Replicate>()) {
                    components.push_back(component.entity().path(".", "").c_str());
                }
            });
            nlohmann::json result {{"entity", entity.id()}, {"networkId", id != 0 ? nlohmann::json(id) : nlohmann::json(nullptr)}, {"type", registered != nullptr ? nlohmann::json(registered->name) : nlohmann::json(nullptr)},
                {"owner", GuidJson(ownership != nullptr ? ownership->owner : MafiaNet::UNASSIGNED_PEER_GUID)}, {"avatarOf", GuidJson(avatar != nullptr ? avatar->player : MafiaNet::UNASSIGNED_PEER_GUID)}, {"replicatedComponents", std::move(components)}};
            if (!manager.IsServer()) {
                result["controlledHere"] = entity.has<MafiaNet::ecs::Controlled>();
                return result;
            }

            std::vector<flecs::entity_t> seers;
            MafiaNet::ecs::VisibleClients(world, entity, seers);
            nlohmann::json visibleTo = nlohmann::json::array();
            for (const flecs::entity_t seer : seers) {
                if (const auto *client = world.entity(seer).try_get<MafiaNet::ecs::ConnectedClient>()) {
                    visibleTo.push_back(GuidJson(client->guid));
                }
            }
            result["visibleTo"] = std::move(visibleTo);
            // The game's rule of who may see it, beside distance and dimension (Streaming).
            if (const auto *filter = entity.try_get<Networking::Replication::ViewerFilter>(); filter != nullptr && !filter->Open()) {
                const auto list = [](const std::vector<MafiaNet::PeerGuid> &guids) {
                    nlohmann::json texts = nlohmann::json::array();
                    for (const MafiaNet::PeerGuid guid : guids) {
                        texts.push_back(GuidJson(guid));
                    }
                    return texts;
                };
                result["viewerFilter"] = {{"only", filter->only ? list(*filter->only) : nlohmann::json(nullptr)}, {"except", list(filter->except)}, {"exceptFollowed", GuidJson(filter->exceptFollowed)}};
            }
            return result;
        }
    } // namespace

    void RegisterReplicationCommands(Registry &registry, ReplicationSource source) {
        registry.Add({"net.replication.stats",
            "What replication sent and received since each connection began: messages, bytes, spawns, despawns, component changes, what budgets deferred, owners' writes applied and refused. On a server of the connection `player` (its guid), or summed over the `clients`. Read twice and subtract for a rate. "
            "`protocolHash` must be the same on both peers.",
            ObjectSchema({{"player", {{"type", "string"}}}}), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                return WithWorld(source, [&](Networking::Replication::ReplicationManager &manager, flecs::world &world) {
                    return Stats(manager, world, params);
                });
            }});
        registry.Add({"net.replication.entity",
            "One entity as replication sees it: type, owner, whose avatar it is, and its replicated components. On a server also `visibleTo`, the connections that have it now, and its `viewerFilter` when one is set. On a client, `controlledHere`: this client owns it.",
            ObjectSchema(EntityProperties()), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                return WithWorld(source, [&](Networking::Replication::ReplicationManager &manager, flecs::world &world) {
                    return Entity(manager, world, params);
                });
            }});
    }
} // namespace Framework::Devtools
