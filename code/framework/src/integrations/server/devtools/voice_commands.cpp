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

#include <utility>
#include <vector>

namespace Framework::Integrations::Server {
    namespace {
        // By VoiceTier.
        constexpr const char *kTiers[] = {"whisper", "normal", "shout"};
    } // namespace

    void RegisterVoiceCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;
        auto *voice = &sources.voice;

        registry.Add({"voice.status", "The voice relay's settings: the default range, each tier's (0: the default), the most talkers relayed to one listener, how old a frame may get, and batching with how many frames went in batches.", Framework::Devtools::ObjectSchema(),
            Affinity::Tick, Effect::Reads, [voice](const nlohmann::json &) -> nlohmann::json {
                return {{"proximityRange", voice->GetProximityRange()},
                    {"tierRanges", {{"whisper", voice->GetTierRange(Framework::Voice::VoiceTier::Whisper)}, {"normal", voice->GetTierRange(Framework::Voice::VoiceTier::Normal)}, {"shout", voice->GetTierRange(Framework::Voice::VoiceTier::Shout)}}},
                    {"maxTalkersPerListener", voice->GetMaxTalkersPerListener()}, {"frameLifetimeMs", voice->GetFrameLifetimeMs()}, {"relayBatchingMs", voice->GetRelayBatching()}, {"batchedFrames", voice->GetRelayBatchedFrames()}};
            }});
        registry.Add({"voice.players", "Each connection as voice routes it: talking now, tier, range, muted by the server, deaf, voice turned off by the player, and `heardBy`: who the relay sends it to, or would if it spoke.", Framework::Devtools::ObjectSchema(), Affinity::Tick,
            Effect::Reads, [voice, source = sources.replication](const nlohmann::json &) {
                return Framework::Devtools::WithWorld(source, [voice](auto &, flecs::world &world) -> nlohmann::json {
                    std::vector<uint64_t> guids;
                    world.each([&guids](const MafiaNet::ecs::ConnectedClient &client) {
                        guids.push_back(static_cast<uint64_t>(client.guid));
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
                            return {{"guid", Framework::Devtools::GuidText(guid)}, {"tier", kTiers[static_cast<size_t>(router.GetPlayerTier(guid))]}, {"range", router.GetEffectivePlayerRange(guid)}, {"muted", router.IsPlayerMuted(guid)}, {"deaf", router.IsPlayerDeaf(guid)},
                                {"voiceDisabled", router.IsPlayerVoiceDisabled(guid)}, {"heardBy", std::move(heardBy)}};
                        });
                        player["talking"]     = voice->IsPlayerTalking(guid);
                        players.push_back(std::move(player));
                    }
                    return {{"players", std::move(players)}};
                });
            }});
    }
} // namespace Framework::Integrations::Server
