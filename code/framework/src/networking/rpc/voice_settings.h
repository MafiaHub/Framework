/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "rpc.h"

#include <voice/voice_backend.h>
#include <voice/voice_config.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Framework::Networking::RPC {
    // Server->client: the radius the router culls on, so the client mixer fades a talker out
    // where the frames stop arriving rather than at its own compile-time default.
    struct VoiceSettings {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceSettings");

        float proximityRange = 0.0f;
        // Each voice tier's radius, 0 where it carries proximityRange.
        Framework::Voice::VoiceTierRanges tierRanges = Framework::Voice::kDefaultTierRanges;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, proximityRange);
            for (float &range : tierRanges) {
                bs->Serialize(write, range);
            }
        }
    };

    // Server->client: one talker's override of the radii above (0 for none) and the
    // Voice::VoiceTier they are on, keyed by peer GUID. The talker is told too, which is how
    // a tier set by the server reaches the player's own indicator.
    struct VoiceSpeakerRange {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceSpeakerRange");

        uint64_t player = 0;
        float range     = 0.0f;
        uint8_t tier    = std::to_underlying(Framework::Voice::VoiceTier::Normal);

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, player);
            bs->Serialize(write, range);
            bs->Serialize(write, tier);
        }
    };

    // Client->server: the Voice::VoiceTier the player switched to. A request: the server paces
    // it and answers a change with a VoiceSpeakerRange to everyone, the sender included.
    struct VoiceTierRequest {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceTierRequest");

        uint8_t tier = std::to_underlying(Framework::Voice::VoiceTier::Normal);

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, tier);
        }
    };

    // Client->server: the player's own voice setting, so the router can stop paying the
    // fan-out for a client that discards every frame. A preference, deliberately separate
    // from the router's mute and deaf flags, which are the server's to set.
    struct VoicePreference {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoicePreference");

        bool enabled = true;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, enabled);
        }
    };

    // Server->client, only from a server whose voice runs over Mumble (server.json "voice"): where
    // to connect and how to authenticate. Sent ahead of VoiceSettings. A RakVoice server never sends
    // it, and a client that predates it ignores it and stays on RakVoice, which the server keeps
    // relaying.
    struct VoiceBackendSettings {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceBackendSettings");

        uint8_t backend = std::to_underlying(Framework::Voice::VoiceBackend::Mumble);
        uint8_t mode    = std::to_underlying(Framework::Voice::MumbleMode::Embedded);
        // Empty: the address the client reached the game server on.
        std::string host;
        uint16_t port = Framework::Voice::kDefaultMumblePort;
        // Embedded: this player's own token, good until they leave the game server. External: the
        // Mumble server's password.
        std::string password;
        // Lower-case hex SHA-256 of the certificate the client must see; empty accepts any.
        std::string certificateSha256;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, backend);
            bs->Serialize(write, mode);
            bs->Serialize(write, host);
            bs->Serialize(write, port);
            bs->Serialize(write, password);
            bs->Serialize(write, certificateSha256);
        }
    };

    // Server->client, external Mumble only: the players the client's voice reaches, as a change to
    // the list it was last sent (all of it after `reset`). The client whispers to exactly them, since
    // murmurd cannot tell who is in range. Only sent when the list changes.
    struct VoiceWhisperTargets {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceWhisperTargets");

        // Guids per list a message carries at most; a longer change is split across messages.
        static constexpr uint16_t kMaxPerMessage = 2048;

        bool reset = false;
        std::vector<uint64_t> added;
        std::vector<uint64_t> removed;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, reset);
            SerializeList(bs, write, added);
            SerializeList(bs, write, removed);
        }

      private:
        static void SerializeList(MafiaNet::BitStream *bs, bool write, std::vector<uint64_t> &list) {
            uint16_t count = static_cast<uint16_t>(std::min<size_t>(list.size(), kMaxPerMessage));
            bs->Serialize(write, count);
            if (!write) {
                list.clear();
                list.resize(std::min<uint16_t>(count, kMaxPerMessage));
            }
            for (uint16_t i = 0; i < count && i < list.size(); ++i) {
                bs->Serialize(write, list[i]);
            }
        }
    };

    // Client->server, external Mumble only: the player started or stopped sending voice, which a
    // server whose voice goes through murmurd cannot see. Keeps Voice.isPlayerTalking and the
    // talking events working there.
    struct VoiceTalkingState {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Framework::VoiceTalkingState");

        bool talking = false;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, talking);
        }
    };
} // namespace Framework::Networking::RPC
