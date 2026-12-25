/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "client_commands.h"

#include <devtools/commands.h>
#include <networking/network_client.h>
#include <voice/client/voice_client.h>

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
        // By VoiceTier.
        constexpr const char *kTiers[] = {"whisper", "normal", "shout"};
    } // namespace

    void RegisterClientCommands(Framework::Devtools::Registry &registry, Framework::Networking::NetworkClient &network, Framework::Voice::VoiceClient &voice) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;

        registry.Add({"net.status", "This client's connection: its state, ping, and whether the server's first snapshot of the world has been applied.", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [&network](const nlohmann::json &) -> nlohmann::json {
                          return {{"state", Name(network.GetConnectionState())}, {"pingMs", network.GetPing()}, {"initialSnapshotApplied", network.IsInitialReplicationDownloadComplete()}};
                      }});
        registry.Add(
            {"voice.status", "This client's voice chat: whether it is on, the microphone and whether it is sent now, tier, ranges and levels (0 to 1).", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [&voice](const nlohmann::json &) -> nlohmann::json {
                 return {{"enabled", voice.IsEnabled()}, {"microphone", voice.HasMicrophone()}, {"captureDevice", voice.GetCaptureDevice()}, {"pushToTalkHeld", voice.IsPushToTalkHeld()}, {"transmitting", voice.IsTransmitting()}, {"talking", voice.IsLocalTalking()},
                     {"tier", kTiers[static_cast<size_t>(voice.GetTier())]}, {"hearingRange", voice.GetHearingRange()}, {"inputLevel", voice.GetInputLevel()}, {"sentLevel", voice.GetLocalLevel()}, {"masterVolume", voice.GetMasterVolume()},
                     {"noiseSuppression", voice.IsNoiseSuppressionEnabled()}};
             }});
    }
} // namespace Framework::Integrations::Client
