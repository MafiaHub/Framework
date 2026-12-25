/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "client_commands.h"

#include "simulated_speech.h"

#include <devtools/devtools.h>
#include <devtools/text.h>
#include <networking/network_client.h>
#include <networking/replication/components.h>
#include <networking/replication/entity_registry.h>
#include <voice/client/voice_client.h>

#include <mafianet/ecs.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace Framework::Integrations::Client {
    namespace {
        const char *Name(Framework::Networking::PeerState state) {
            switch (state) {
            case Framework::Networking::PeerState::CONNECTING: return "connecting";
            case Framework::Networking::PeerState::CONNECTED: return "connected";
            case Framework::Networking::PeerState::DISCONNECTED: return "disconnected";
            }
            return "unknown";
        }

        nlohmann::json Download(const AssetDownloadStatus &status) {
            return {{"downloading", status.downloading}, {"filesDone", status.filesDownloaded}, {"filesTotal", status.filesTotal}, {"bytesDone", status.bytesDownloaded}, {"bytesTotal", status.bytesTotal}, {"bytesPerSecond", status.bytesPerSecond},
                {"currentFile", status.currentFile}, {"waitingForSlot", status.waitingForSlot}, {"queuePosition", status.queuePosition >= 0 ? nlohmann::json(status.queuePosition) : nlohmann::json(nullptr)}, {"cuts", status.cuts}, {"failure", status.failure}};
        }

        nlohmann::json Replicated(flecs::world &world, size_t offset, size_t limit) {
            std::vector<flecs::entity> copies;
            world.each([&copies](flecs::entity entity, const MafiaNet::ecs::Remote &) {
                copies.push_back(entity);
            });
            std::ranges::sort(copies, {}, [](flecs::entity entity) {
                return Framework::Networking::Replication::IdOf(entity);
            });
            nlohmann::json entities = nlohmann::json::array();
            for (size_t i = offset; i < copies.size() && entities.size() < limit; ++i) {
                const auto *type       = copies[i].try_get<Framework::Networking::Replication::EntityType>();
                const auto *registered = type != nullptr ? Framework::Networking::Replication::EntityRegistry::Get().Find(type->id) : nullptr;
                entities.push_back(
                    {{"networkId", Framework::Networking::Replication::IdOf(copies[i])}, {"entity", copies[i].id()}, {"type", registered != nullptr ? nlohmann::json(registered->name) : nlohmann::json(nullptr)}, {"controlled", copies[i].has<MafiaNet::ecs::Controlled>()}});
            }
            return {{"entities", std::move(entities)}, {"total", copies.size()}, {"offset", offset}};
        }

        const char *Name(Framework::Voice::TransmitMode mode) {
            return mode == Framework::Voice::TransmitMode::PushToTalk ? "pushToTalk" : "voiceActivation";
        }

        nlohmann::json Audio(const Framework::Voice::VoiceClient &voice, const SimulatedSpeech &speech) {
            return {{"enabled", voice.IsEnabled()}, {"microphone", voice.HasMicrophone()}, {"playbackDevice", voice.HasPlaybackDevice()}, {"input", voice.GetCaptureDevice()}, {"inputs", voice.ListCaptureDevices()}, {"mode", Name(voice.GetTransmitMode())},
                {"threshold", voice.GetVoiceActivationThreshold()}, {"holdMs", voice.GetVoiceActivationHold()}, {"pushToTalkReleaseMs", voice.GetPushToTalkReleaseDelay()}, {"noiseSuppression", voice.IsNoiseSuppressionEnabled()}, {"volume", voice.GetMasterVolume()},
                {"hearingRange", voice.GetHearingRange()}, {"inputLevel", voice.GetInputLevel()}, {"transmitting", voice.IsTransmitting()}, {"simulatedFramesLeft", speech.RemainingFrames()}};
        }
    } // namespace

    void RegisterClientCommands(Framework::Devtools::Devtools &devtools, const ClientCommandSources &sources) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;
        Framework::Devtools::Registry &registry = devtools.Commands();
        auto *network                           = &sources.network;
        auto *voice                             = &sources.voice;

        registry.Add({"host.info", "What this client runs: the mod and its version, the game's, and the server it last connected to.", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [state = sources.state](const nlohmann::json &) -> nlohmann::json {
                          const ClientState now = state();
                          return {{"role", "client"}, {"mod", now.mod}, {"modVersion", now.modVersion}, {"game", now.game}, {"gameVersion", now.gameVersion}, {"server", now.server}};
                      }});
        registry.Add({"net.status",
            "This client's connection: its `state`, the `phase` of joining (disconnected, connecting, authenticating, downloading, starting, inGame), the server's last line while it waits to be let in, why the last connection ended, ping, and whether the first snapshot of the world has been applied.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [network, state = sources.state](const nlohmann::json &) -> nlohmann::json {
                const ClientState now = state();
                return {{"state", Name(network->GetConnectionState())}, {"phase", PhaseName(now.phase)}, {"admissionStatus", now.admissionStatus}, {"lastDisconnection", now.lastDisconnection}, {"pingMs", network->GetPing()},
                    {"initialSnapshotApplied", network->IsInitialReplicationDownloadComplete()}};
            }});
        registry.Add({"net.replication.entities", "The entities the server replicates to this client, by networkId: type and whether this client controls it. Paged: `offset`, `limit` (default 100); `total` counts them all.",
            Framework::Devtools::ObjectSchema({{"offset", {{"type", "integer"}, {"minimum", 0}}}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}}}), Affinity::Tick, Effect::Reads, [replication = sources.replication](const nlohmann::json &params) {
                return Framework::Devtools::WithWorld(replication, [&params](auto &, flecs::world &world) {
                    return Replicated(world, params.value("offset", size_t {0}), params.value("limit", size_t {100}));
                });
            }});
        registry.Add({"delivery.status",
            "The download of the server's resources: `join`, what joining waits for, and `deferred`, what it does not: files, bytes, speed, its place in the server's queue, and why it failed. `consentBytes`: a download of that size waits for the player to agree.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [state = sources.state](const nlohmann::json &) -> nlohmann::json {
                const ClientState now = state();
                return {{"phase", PhaseName(now.phase)}, {"join", Download(now.download)}, {"deferred", Download(now.deferred)}, {"consentBytes", now.consentBytes}};
            }});

        registry.Add({"chat.log", "The last chat lines this client received, oldest first: author (empty: a notice), text, color (0xRRGGBBAA, 0: the default) and who said it (`entity`, a networkId).",
            Framework::Devtools::ObjectSchema({{"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}}}), Affinity::Any, Effect::Reads, [events = &devtools.Events()](const nlohmann::json &params) -> nlohmann::json {
                Framework::Devtools::EventLog::Filter filter;
                filter.kinds         = {"chat.received"};
                filter.limit         = params.value("limit", filter.limit);
                const auto page      = events->Query(filter);
                nlohmann::json lines = nlohmann::json::array();
                for (const Framework::Devtools::Event &event : page.events) {
                    nlohmann::json line = event.data;
                    line["entity"]      = event.entity != 0 ? nlohmann::json(event.entity) : nlohmann::json(nullptr);
                    line["time"]        = Framework::Devtools::UtcText(event.time);
                    lines.push_back(std::move(line));
                }
                return {{"lines", std::move(lines)}, {"truncated", page.truncated}};
            }});
        registry.Add({"chat.say", "Send a chat line as this player; one that begins with '/' is a command.", Framework::Devtools::ObjectSchema({{"text", {{"type", "string"}, {"minLength", 1}, {"maxLength", 255}}}}, {"text"}), Affinity::Tick, Effect::Changes,
            [network, send = sources.sendChat](const nlohmann::json &params) -> nlohmann::json {
                if (network->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
                    throw Framework::Devtools::CommandError("not connected");
                }
                send(params.at("text").get<std::string>());
                return {{"text", params.at("text")}};
            }});

        registry.Add(
            {"voice.status", "This client's voice chat: whether it is on, the microphone and whether it is sent now, tier, ranges and levels (0 to 1).", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [voice](const nlohmann::json &) -> nlohmann::json {
                 return {{"enabled", voice->IsEnabled()}, {"microphone", voice->HasMicrophone()}, {"captureDevice", voice->GetCaptureDevice()}, {"pushToTalkHeld", voice->IsPushToTalkHeld()}, {"transmitting", voice->IsTransmitting()}, {"talking", voice->IsLocalTalking()},
                     {"tier", Framework::Voice::TierName(voice->GetTier())}, {"hearingRange", voice->GetHearingRange()}, {"inputLevel", voice->GetInputLevel()}, {"sentLevel", voice->GetLocalLevel()}, {"masterVolume", voice->GetMasterVolume()},
                     {"noiseSuppression", voice->IsNoiseSuppressionEnabled()}};
             }});

        const auto speech = std::make_shared<SimulatedSpeech>(*voice);
        devtools.EveryTick([speech] {
            speech->Step();
        });
        registry.Add({"voice.audio.status",
            "This client's audio: whether a microphone and the built-in sound card are open (an engine that plays voice itself leaves `playbackDevice` false), the input chosen and those there are, how the microphone is opened (`mode`), volume, and `simulatedFramesLeft` of voice.audio.speak.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [voice, speech](const nlohmann::json &) {
                return Audio(*voice, *speech);
            }});
        registry.Add({"voice.audio.set",
            "Change this client's audio settings; what is left out stays. `enabled`: voice chat at all. `mode`: pushToTalk or voiceActivation, which opens at `threshold` (0 to 1, as `inputLevel` reports). `input`: a name of voice.audio.status's `inputs`, empty for the default. `volume`: 0 to 4. "
            "`tier`: whisper, normal or shout. `hearingRange`: world units, 0 for no limit of its own. Answers like voice.audio.status.",
            Framework::Devtools::ObjectSchema({{"enabled", {{"type", "boolean"}}}, {"mode", {{"enum", {"pushToTalk", "voiceActivation"}}}}, {"threshold", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}, {"input", {{"type", "string"}, {"maxLength", 256}}},
                {"volume", {{"type", "number"}, {"minimum", 0}, {"maximum", 4}}}, {"noiseSuppression", {{"type", "boolean"}}}, {"tier", {{"enum", Framework::Voice::kVoiceTierNames}}}, {"hearingRange", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000000}}}}),
            Affinity::Tick, Effect::Changes, [voice, speech](const nlohmann::json &params) {
                if (speech->IsInstalled() && (params.contains("mode") || params.contains("threshold") || params.contains("input"))) {
                    throw Framework::Devtools::CommandError("voice.audio.speak is using the microphone's settings; ask again when it is done");
                }
                if (params.contains("mode")) {
                    voice->SetTransmitMode(params.at("mode") == "pushToTalk" ? Framework::Voice::TransmitMode::PushToTalk : Framework::Voice::TransmitMode::VoiceActivity);
                }
                if (params.contains("threshold")) {
                    voice->SetVoiceActivationThreshold(params.at("threshold").get<float>());
                }
                if (params.contains("input")) {
                    voice->SetCaptureDevice(params.at("input").get<std::string>());
                }
                if (params.contains("volume")) {
                    voice->SetMasterVolume(params.at("volume").get<float>());
                }
                if (params.contains("noiseSuppression")) {
                    voice->SetNoiseSuppression(params.at("noiseSuppression").get<bool>());
                }
                if (params.contains("tier")) {
                    const auto tier = std::ranges::find(Framework::Voice::kVoiceTierNames, params.at("tier").get<std::string>());
                    voice->SetTier(static_cast<Framework::Voice::VoiceTier>(std::distance(Framework::Voice::kVoiceTierNames.begin(), tier)));
                }
                if (params.contains("hearingRange")) {
                    voice->SetHearingRange(params.at("hearingRange").get<float>());
                }
                if (params.contains("enabled")) {
                    voice->SetEnabled(params.at("enabled").get<bool>());
                }
                return Audio(*voice, *speech);
            }});
        registry.Add({"voice.audio.speak", "Make this client talk for `seconds` (0.1 to 10) with a signal like speech in place of its microphone, sent by voice activation whatever the mode; both are put back after. Answers at once. voice.players on the server shows it talking.",
            Framework::Devtools::ObjectSchema({{"seconds", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 10}}}}, {"seconds"}), Affinity::Tick, Effect::Changes, [speech](const nlohmann::json &params) -> nlohmann::json {
                const auto frames = static_cast<uint32_t>(std::lround(params.at("seconds").get<double>() * 50.0));
                if (!speech->Speak(frames)) {
                    throw Framework::Devtools::CommandError("no voice session: the client is not connected, or its voice chat is off");
                }
                return {{"frames", frames}};
            }});
    }
} // namespace Framework::Integrations::Client
