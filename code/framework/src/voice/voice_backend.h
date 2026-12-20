/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstdint>
#include <string>

namespace Framework::Voice {
    // What carries voice between players. The routing rule (VoiceRouter) is the same for both; only the
    // transport changes.
    enum class VoiceBackend : uint8_t {
        // MafiaNet's RakVoice, inside the game connection. The default.
        RakVoice,
        // A separate Mumble connection, TLS for control and UDP for voice (tunnelled over TLS where
        // UDP is blocked), so voice no longer shares the game connection's send queue.
        Mumble,
    };

    enum class MumbleMode : uint8_t {
        // A Mumble-protocol server inside the game server process. It routes each talker's packets
        // through VoiceRouter, so ranges, tiers, mute, deaf, local mute and virtual worlds apply as
        // they do over RakVoice.
        Embedded,
        // A standard Mumble server (murmurd) the operator runs. It cannot see the game, so the game
        // server sends each client the players its voice reaches, and the client whispers to exactly
        // those (a Mumble VoiceTarget). See docs/voice_mumble.md.
        External,
    };

    // The port a Mumble server listens on unless told otherwise, TCP and UDP both.
    constexpr uint16_t kDefaultMumblePort = 64738;

    // server.json "voice". Everything but `backend` is ignored under RakVoice.
    struct VoiceBackendConfig {
        VoiceBackend backend = VoiceBackend::RakVoice;
        MumbleMode mode      = MumbleMode::Embedded;

        // Where clients connect. Empty: the address they reached the game server on, which is right
        // unless voice goes through a proxy of its own.
        std::string host;
        uint16_t port = kDefaultMumblePort;

        // Embedded: the address the server binds, TCP and UDP. Empty binds the game server's host. 0 as
        // the port picks a free one, which clients are told.
        std::string bindHost;
        // Embedded: a PEM certificate and key to serve. Empty generates a self-signed one at start-up;
        // clients pin it by the fingerprint the game server sends them, so no CA is involved.
        std::string certificateFile;
        std::string keyFile;
        // Embedded: speakers relayed to one listener at most (VoiceServer::SetMaxTalkersPerListener).
        // 0, the default, relays everyone in range: a Mumble client decodes every stream it is sent.
        uint32_t maxTalkersPerListener = 0;

        // External: the server password, sent by every client.
        std::string password;
        // External: the lower-case hex SHA-256 of the server certificate, which clients then require.
        // Empty accepts any certificate, as most Mumble clients do on first contact.
        std::string certificateSha256;

        bool IsMumble() const {
            return backend == VoiceBackend::Mumble;
        }

        // Empty when usable, else why not, naming the server.json key ("voice.mumble.port must be ...").
        std::string Validate() const;
    };

    inline std::string VoiceBackendConfig::Validate() const {
        if (backend != VoiceBackend::Mumble) {
            return {};
        }
        // 0 lets the embedded server pick a free port, which clients are then told; murmurd's has to
        // be known.
        if (port == 0 && mode == MumbleMode::External) {
            return "voice.mumble.port must be in the range 1-65535 in external mode";
        }
        if (mode == MumbleMode::Embedded && certificateFile.empty() != keyFile.empty()) {
            return "voice.mumble.certificate-file and voice.mumble.key-file must be given together";
        }
        if (!certificateSha256.empty()) {
            if (certificateSha256.size() != 64) {
                return "voice.mumble.certificate-sha256 must be 64 hexadecimal digits";
            }
            for (const char c : certificateSha256) {
                const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
                if (!hex) {
                    return "voice.mumble.certificate-sha256 must be 64 hexadecimal digits";
                }
            }
        }
        return {};
    }
} // namespace Framework::Voice
