/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "../admission_stats.h"
#include "../instance.h"
#include "server_commands.h"

#include <devtools/text.h>
#include <networking/network_server.h>
#include <networking/rpc/chat_message.h>

#include <utility>

namespace Framework::Integrations::Server {
    void RegisterSessionCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;

        registry.Add({"admission.list", "The connection requests `playerConnecting` handlers are still deciding on: guid, name, address, how long each has waited, how long until it is refused for want of an answer, and the last status line it was sent.",
            Framework::Devtools::ObjectSchema(), Affinity::Script, Effect::Reads, [gate = &sources.gate](const nlohmann::json &) -> nlohmann::json {
                nlohmann::json requests = nlohmann::json::array();
                for (const ConnectionGate::Waiting &request : gate->List()) {
                    requests.push_back({{"guid", Framework::Devtools::GuidText(request.guid)}, {"name", request.nickname}, {"address", request.address}, {"waitedMs", request.waited.count()}, {"leftMs", request.left.count()}, {"status", request.status}});
                }
                return {{"requests", std::move(requests)}};
            }});
        registry.Add({"admission.refuse", "Refuse a waiting connection request (`guid`, as admission.list gives it); the player is shown `reason`.",
            Framework::Devtools::ObjectSchema({{"guid", {{"type", "string"}, {"minLength", 1}}}, {"reason", {{"type", "string"}, {"maxLength", 256}}}}, {"guid"}), Affinity::Script, Effect::Changes, [gate = &sources.gate](const nlohmann::json &params) -> nlohmann::json {
                const auto guid = Framework::Devtools::ParseGuid(params.at("guid").get<std::string>());
                if (!guid || !gate->IsPending(*guid)) {
                    throw Framework::Devtools::CommandError("no request with that guid is waiting; admission.list has those that are");
                }
                gate->Refuse(*guid, params.value("reason", std::string()));
                return {{"refused", params.at("guid")}};
            }});
        registry.Add({"admission.stats",
            "How connection requests ended since the server started: admitted; refused by a script; `handlerFailed` (a playerConnecting handler threw, which refuses); timedOut; full; abandoned by the client; rateLimited (its address asked too often); badIdentity (none, or an account proof that failed). "
            "A client of another build is refused before it is counted.",
            Framework::Devtools::ObjectSchema(), Affinity::Any, Effect::Reads, [stats = &sources.admissions](const nlohmann::json &) -> nlohmann::json {
                return {{"admitted", stats->admitted.load()}, {"refused", stats->refused.load()}, {"handlerFailed", stats->handlerFailed.load()}, {"timedOut", stats->timedOut.load()}, {"full", stats->full.load()}, {"abandoned", stats->abandoned.load()},
                    {"rateLimited", stats->rateLimited.load()}, {"badIdentity", stats->badIdentity.load()}};
            }});

        registry.Add({"delivery.offer", "What a client that connects now is told to download: each resource's package (hash and bytes; null when it has none, or it could never be packaged) and asset paks, and the bytes in all.", Framework::Devtools::ObjectSchema(), Affinity::Script,
            Effect::Reads, [offer = sources.offer](const nlohmann::json &) -> nlohmann::json {
                nlohmann::json resources = nlohmann::json::array();
                uint64_t total           = 0;
                for (const Framework::Networking::RPC::ResourceInfo &resource : offer()) {
                    nlohmann::json paks = nlohmann::json::array();
                    for (const Framework::Networking::RPC::AssetPakInfo &pak : resource.assetPaks) {
                        paks.push_back({{"lane", pak.lane}, {"sha256", pak.sha256}, {"bytes", pak.size}, {"deferred", pak.deferred}});
                        total += pak.size;
                    }
                    const bool packaged = !resource.packageHash.empty();
                    resources.push_back({{"name", resource.name}, {"version", resource.version}, {"package", packaged ? nlohmann::json {{"sha256", resource.packageHash}, {"bytes", resource.packageSize}} : nlohmann::json(nullptr)}, {"assetPaks", std::move(paks)}});
                    total += packaged ? resource.packageSize : 0;
                }
                return {{"resources", std::move(resources)}, {"totalBytes", total}};
            }});
        registry.Add({"delivery.peers", "Each connection's download: transfers open now, its place in the queue when it waits for a slot (0 is next), and whether it finished loading and spawned.", Framework::Devtools::ObjectSchema(), Affinity::Any, Effect::Reads,
            [files = &sources.files, spawned = sources.spawned](const nlohmann::json &) -> nlohmann::json {
                nlohmann::json peers = nlohmann::json::array();
                for (const AssetFileServer::Peer &peer : files->GetPeers()) {
                    peers.push_back({{"guid", Framework::Devtools::GuidText(peer.guid)}, {"openTransfers", peer.openTransfers}, {"queuePosition", peer.queuePosition ? nlohmann::json(*peer.queuePosition) : nlohmann::json(nullptr)}, {"spawned", spawned(peer.guid)}});
                }
                return {{"peers", std::move(peers)}};
            }});
        registry.Add({"delivery.refresh",
            "Build every client package and asset pak again from the files on disk, and have connected clients reload the running resources that changed (`changed`) and stop those that ship nothing any more (`stopped`). `failed`: what could not be packaged, and why. Scripts already running on the server are not reloaded: script.restart does that, and refreshes that resource too.",
            Framework::Devtools::ObjectSchema(), Affinity::Script, Effect::Changes, [refresh = sources.refreshOffer](const nlohmann::json &) -> nlohmann::json {
                const ClientRepublish outcome = refresh();
                nlohmann::json failed         = nlohmann::json::array();
                for (const ClientRepublish::Failure &failure : outcome.failed) {
                    failed.push_back({{"name", failure.name}, {"error", failure.error}});
                }
                return {{"changed", outcome.changed}, {"stopped", outcome.stopped}, {"failed", std::move(failed)}};
            }});

        registry.Add({"chat.status", "Chat lines players sent since the server started, commands (lines that begin with '/') apart. Relaying a line is the mod's to do; events.query with `chat.` has the lines.", Framework::Devtools::ObjectSchema(), Affinity::Any, Effect::Reads,
            [stats = &sources.chat](const nlohmann::json &) -> nlohmann::json {
                return {{"lines", stats->lines.load()}, {"commands", stats->commands.load()}};
            }});
        registry.Add({"chat.broadcast", "Show every client a chat line: `author` empty or absent makes it a notice; `color` is 0xRRGGBBAA as a number, 0 the client's own.",
            Framework::Devtools::ObjectSchema({{"text", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}}, {"author", {{"type", "string"}, {"maxLength", 64}}}, {"color", {{"type", "integer"}, {"minimum", 0}, {"maximum", 0xFFFFFFFFu}}}}, {"text"}), Affinity::Tick,
            Effect::Changes, [network = &sources.network](const nlohmann::json &params) -> nlohmann::json {
                Framework::Networking::RPC::ChatMessage line;
                line.text   = params.at("text").get<std::string>();
                line.author = params.value("author", std::string());
                line.color  = params.value("color", uint32_t {0});
                network->BroadcastRPC(line);
                return {{"connections", network->GetPlayerCount()}};
            }});
    }
} // namespace Framework::Integrations::Server
