/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "crypt_state.h"
#include "protocol.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Framework::Voice::Mumble {
    enum class ConnectionState : uint8_t {
        Idle,
        // Resolving, connecting, the TLS handshake, then authentication.
        Connecting,
        // The server's ServerSync arrived: we have a session and can talk.
        Connected,
        // Refused, timed out or dropped; GetError says which. A new Start is needed.
        Failed,
    };

    struct ConnectionSettings {
        std::string host;
        uint16_t port = kDefaultPort;
        std::string username;
        std::string password;
        std::vector<std::string> tokens;
        // Lower-case hex SHA-256 of the server certificate (DER). Empty accepts any certificate:
        // Mumble servers use self-signed ones, so there is no CA to check them against.
        std::string certificateSha256;
        // Never use UDP: voice travels inside the TLS connection both ways, as Mumble does where UDP
        // is blocked. A connection that hears no UDP pong falls back to this on its own.
        bool tcpOnly        = false;
        std::string release = "MafiaHub Framework";
        // Gives up on a connection that has not reached Connected in this long.
        uint32_t connectTimeoutMs = 10000;
    };

    // One user the server announced.
    struct RemoteUser {
        uint32_t session = 0;
        std::string name;
        uint32_t channel = 0;
    };

    // One voice packet from the server. `opus` is valid only during the callback.
    struct InboundAudio {
        uint32_t session    = 0;
        uint8_t target      = 0;
        uint64_t sequence   = 0;
        const uint8_t *opus = nullptr;
        size_t length       = 0;
        bool terminator     = false;
        bool viaUdp         = false;
    };

    // A Mumble client connection: the TLS control channel, OCB2-AES128 UDP voice with the TLS tunnel
    // as fallback, and the pings that keep both alive. It runs on a thread of its own; every public
    // method is safe from any thread, and the handlers run on that thread.
    class ClientConnection final {
      public:
        using AudioHandler = std::function<void(const InboundAudio &audio)>;
        // A user appeared or changed (`removed` false), or left.
        using UserHandler = std::function<void(const RemoteUser &user, bool removed)>;

        struct Stats {
            uint64_t audioSent        = 0;
            uint64_t audioReceived    = 0;
            uint64_t audioSentUdp     = 0;
            uint64_t audioReceivedUdp = 0;
            uint64_t bytesSent        = 0; // TLS and UDP, as written to the sockets
            uint64_t bytesReceived    = 0;
            uint64_t decryptFailures  = 0;
            CryptState::Stats crypt {};
        };

        ClientConnection();
        ~ClientConnection();

        ClientConnection(const ClientConnection &)            = delete;
        ClientConnection &operator=(const ClientConnection &) = delete;

        // Our session, once the server's ServerSync arrives.
        using ConnectedHandler = std::function<void(uint32_t session)>;

        // Set before Start.
        void SetAudioHandler(AudioHandler handler);
        void SetUserHandler(UserHandler handler);
        void SetConnectedHandler(ConnectedHandler handler);

        // Starts connecting. False if already started.
        bool Start(const ConnectionSettings &settings);
        // Closes the connection and joins its thread. Idempotent.
        void Stop();

        ConnectionState GetState() const;
        // Why the connection failed, for the log.
        std::string GetError() const;
        // The server's reason when it refused us, RejectType::None otherwise.
        RejectType GetRejectType() const;
        uint32_t GetSession() const;
        // Whether voice currently goes over UDP, rather than the TLS tunnel.
        bool IsUdpActive() const;
        Stats GetStats() const;

        // Sends one Opus packet lasting `durationMs`. Target 0 talks normally, 1-30 to that
        // VoiceTarget, 31 loops back to us.
        void SendAudio(uint8_t target, const uint8_t *opus, size_t length, bool terminator, uint32_t durationMs = 20);

        // Registers (or with no sessions, clears) a whisper target.
        void SetVoiceTarget(uint32_t id, const std::vector<uint32_t> &sessions);

        // Runs `fn` on the connection's thread, in order with everything else there.
        void Post(std::function<void()> fn);

      private:
        struct Impl;
        std::unique_ptr<Impl> _impl;
        AudioHandler _audioHandler;
        UserHandler _userHandler;
        ConnectedHandler _connectedHandler;
    };
} // namespace Framework::Voice::Mumble
