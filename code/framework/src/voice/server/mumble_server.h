/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <mafianet/types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Framework::Voice {
    // Talker -> the listeners their frames go to, as VoiceServer publishes it for the relay.
    using RelayTable    = std::unordered_map<uint64_t, std::vector<MafiaNet::RakNetGUID>>;
    using RelayTablePtr = std::shared_ptr<const RelayTable>;

    struct MumbleServerConfig {
        std::string bindHost = "0.0.0.0";
        // 0 picks a free port, which GetPort then reports (tests).
        uint16_t port = 64738;
        // PEM files; both empty generates a self-signed ECDSA P-256 certificate at start-up.
        std::string certificateFile;
        std::string keyFile;
        // Bits a second a client may send, announced in ServerSync. Mumble clients lower their
        // bitrate to fit; ours send kBitrate Opus, well under it.
        uint32_t maxBandwidth = 128000;
        uint32_t maxUsers     = 0; // 0 for no limit
        std::string welcomeText;
    };

    // What the embedded server asks of whoever runs it. Every hook runs on the server's own thread, so
    // none may block on anything that waits for that thread.
    struct MumbleServerHooks {
        // The player a client's Authenticate names, through the password or one of its access tokens;
        // 0 refuses the client.
        std::function<uint64_t(const std::string &password, const std::vector<std::string> &tokens)> authenticate;
        // The current relay table. Read once per voice packet, so it is a pointer swap, not a build.
        std::function<RelayTablePtr()> relayTable;
        // A voice packet from `talker` was accepted, whether or not anyone hears it.
        std::function<void(uint64_t talker)> onVoice;
    };

    // A Mumble-protocol server for voice only, inside the game server process: the TLS control
    // channel (authentication, crypt setup, users, pings) and OCB2-AES128 UDP voice, tunnelled over
    // TLS for a client whose UDP is blocked. It has one channel and routes nothing itself: each Opus
    // packet goes to the listeners the relay table names for its talker, which is VoiceRouter's
    // answer, so proximity, tiers, mute, deaf, local mute and virtual worlds apply as over RakVoice.
    // Packets are forwarded, never decoded.
    //
    // Mumble 1.4 and later clients, and murmurd-compatible libraries, can connect to it with a token
    // the game server issued as their password. Written from the Mumble protocol description; it shares
    // no code with murmurd or uMurmur.
    //
    // Runs on a thread of its own. Start and Stop belong to one thread; the rest is safe from any.
    class MumbleServer final {
      public:
        struct Stats {
            uint64_t clients             = 0;
            uint64_t voiceIn             = 0; // packets accepted from talkers
            uint64_t voiceOutUdp         = 0; // copies sent to listeners over UDP
            uint64_t voiceOutTunnel      = 0; // and over TLS
            uint64_t voiceDropped        = 0; // refused: malformed, unauthenticated, over the rate, queue full
            uint64_t udpBytesIn          = 0;
            uint64_t udpBytesOut         = 0;
            uint64_t tcpBytesIn          = 0;
            uint64_t tcpBytesOut         = 0;
            uint64_t decryptFailures     = 0;
            uint64_t udpConfirmedClients = 0;
        };

        MumbleServer();
        ~MumbleServer();

        MumbleServer(const MumbleServer &)            = delete;
        MumbleServer &operator=(const MumbleServer &) = delete;

        // Binds TCP and UDP and starts serving. False, with GetError set, if either port is taken or
        // the certificate cannot be loaded or made.
        bool Start(const MumbleServerConfig &config, MumbleServerHooks hooks);
        // Disconnects everyone and joins the thread. Idempotent.
        void Stop();

        bool IsRunning() const;
        std::string GetError() const;
        uint16_t GetPort() const;

        // Lower-case hex SHA-256 of the certificate served, for clients to pin.
        std::string GetCertificateSha256() const;

        // Drops whatever connection authenticated as `guid`: the player left the game server.
        void Disconnect(uint64_t guid);

        Stats GetStats() const;

      private:
        struct Impl;
        std::unique_ptr<Impl> _impl;
        std::string _error;
    };
} // namespace Framework::Voice
