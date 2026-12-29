/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "server_commands.h"

#include <devtools/text.h>
#include <networking/network_server.h>
#include <voice/server/voice_router.h>
#include <voice/server/voice_server.h>

#include <mafianet/ecs.h>

#include <algorithm>
#include <iterator>
#include <utility>
#include <vector>

namespace Framework::Integrations::Server {
    void RegisterVoiceCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;
        auto *voice = &sources.voice;

        registry.Add({"voice.status",
            "The voice relay's settings: the default range, each tier's (0: the default), the most talkers relayed to one listener, how old a frame may get, batching with how many frames went in batches, and crowds: from when a gathering is mixed, the groups being mixed, the talkers decoded for them, the mixed frames sent, and how long 20ms of all of it takes.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [voice](const nlohmann::json &) -> nlohmann::json {
                const auto crowd = voice->GetCrowdSettings();
                const auto mixer = voice->GetCrowdStats();
                return {{"proximityRange", voice->GetProximityRange()},
                    {"tierRanges", {{"whisper", voice->GetTierRange(Framework::Voice::VoiceTier::Whisper)}, {"normal", voice->GetTierRange(Framework::Voice::VoiceTier::Normal)}, {"shout", voice->GetTierRange(Framework::Voice::VoiceTier::Shout)}}},
                    {"maxTalkersPerListener", voice->GetMaxTalkersPerListener()}, {"frameLifetimeMs", voice->GetFrameLifetimeMs()}, {"relayBatchingMs", voice->GetRelayBatching()}, {"batchedFrames", voice->GetRelayBatchedFrames()},
                    {"crowds", {{"enabled", crowd.enabled}, {"talkers", crowd.talkers}, {"streams", crowd.streams}, {"nearVoices", crowd.nearVoices}, {"groups", mixer.groups}, {"decoded", mixer.talkers}, {"framesSent", mixer.frames}, {"mixMs", mixer.tickUs / 1000.0}}}};
            }});
        registry.Add({"voice.players", "Each connection as voice routes it: talking now, tier, range, muted by the server, deaf, voice turned off by the player, and `heardBy`: who the relay sends it to, or would if it spoke.", Framework::Devtools::ObjectSchema(), Affinity::Tick,
            Effect::Reads, [voice, source = sources.replication](const nlohmann::json &) {
                return Framework::Devtools::WithWorld(source, [voice](auto &manager, flecs::world &world) -> nlohmann::json {
                    std::vector<uint64_t> guids;
                    world.each([&](flecs::entity entity, const MafiaNet::ecs::ConnectedClient &client) {
                        // As net.clients: one that closed keeps its entity until the next replication pass.
                        if (manager.FindClient(client.guid) == entity) {
                            guids.push_back(static_cast<uint64_t>(client.guid));
                        }
                    });
                    nlohmann::json players = nlohmann::json::array();
                    for (const uint64_t guid : guids) {
                        nlohmann::json player = voice->WithRouter([guid](const Framework::Voice::VoiceRouter &router) -> nlohmann::json {
                            std::vector<uint64_t> recipients;
                            router.ComputeRecipients(guid, recipients);
                            nlohmann::json heardBy = nlohmann::json::array();
                            for (const uint64_t recipient : recipients) {
                                heardBy.push_back(Framework::Devtools::GuidText(recipient));
                            }
                            return {{"guid", Framework::Devtools::GuidText(guid)}, {"tier", Framework::Voice::TierName(router.GetPlayerTier(guid))}, {"range", router.GetEffectivePlayerRange(guid)}, {"muted", router.IsPlayerMuted(guid)}, {"deaf", router.IsPlayerDeaf(guid)},
                                {"voiceDisabled", router.IsPlayerVoiceDisabled(guid)}, {"heardBy", std::move(heardBy)}};
                        });
                        player["talking"]     = voice->IsPlayerTalking(guid);
                        players.push_back(std::move(player));
                    }
                    return {{"players", std::move(players)}};
                });
            }});
        registry.Add({"voice.crowds", "The groups of a crowd that are mixed right now: `voice`, the player each goes out as, its `members`, those of them `talking`, and how many `listeners` get it instead of the members one by one. Empty while no gathering is large enough.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [voice](const nlohmann::json &) -> nlohmann::json {
                nlohmann::json groups = nlohmann::json::array();
                for (const auto &group : voice->GetCrowdGroups()) {
                    nlohmann::json members = nlohmann::json::array();
                    nlohmann::json talking = nlohmann::json::array();
                    for (const uint64_t member : group.members) {
                        members.push_back(Framework::Devtools::GuidText(member));
                        if (voice->IsPlayerTalking(member)) {
                            talking.push_back(Framework::Devtools::GuidText(member));
                        }
                    }
                    groups.push_back({{"voice", Framework::Devtools::GuidText(group.voice)}, {"members", std::move(members)}, {"talking", std::move(talking)}, {"listeners", group.listeners.size()}});
                }
                return {{"groups", std::move(groups)}};
            }});
        registry.Add({"voice.set",
            "Change how the relay treats a player (`player`, a guid as net.clients gives it): `tier`, `range` in world units (0: back to the tier's), `muted` (nobody hears them), `deaf` (they hear nobody). What is left out stays; voice.players shows the result.",
            Framework::Devtools::ObjectSchema(
                {{"player", {{"type", "string"}, {"minLength", 1}}}, {"tier", {{"enum", Framework::Voice::kVoiceTierNames}}}, {"range", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000000}}}, {"muted", {{"type", "boolean"}}}, {"deaf", {{"type", "boolean"}}}}, {"player"}),
            Affinity::Tick, Effect::Changes, [voice, network = &sources.network](const nlohmann::json &params) -> nlohmann::json {
                const uint64_t guid = Framework::Devtools::PlayerParam(params);
                if (!network->IsPlayer(MafiaNet::RakNetGUID(guid))) {
                    throw Framework::Devtools::CommandError("no player has that guid; net.clients lists them");
                }
                if (params.size() < 2) {
                    throw Framework::Devtools::CommandError("nothing to change: give tier, range, muted or deaf");
                }
                if (params.contains("tier")) {
                    const auto tier = std::ranges::find(Framework::Voice::kVoiceTierNames, params.at("tier").get<std::string>());
                    voice->SetPlayerTier(guid, static_cast<Framework::Voice::VoiceTier>(std::distance(Framework::Voice::kVoiceTierNames.begin(), tier)));
                }
                if (params.contains("range")) {
                    voice->SetPlayerRange(guid, params.at("range").get<float>());
                }
                if (params.contains("muted")) {
                    voice->SetPlayerMuted(guid, params.at("muted").get<bool>());
                }
                if (params.contains("deaf")) {
                    voice->SetPlayerDeaf(guid, params.at("deaf").get<bool>());
                }
                // A paused tick would not.
                voice->ApplyChanges();
                return {{"player", params.at("player")}};
            }});
    }
} // namespace Framework::Integrations::Server
