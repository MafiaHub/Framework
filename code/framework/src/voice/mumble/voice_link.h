/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/voice_backend.h"
#include "voice_session.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace Framework::Voice::Mumble {
    // What a client holds while its server runs voice over Mumble: the settings the server sent, the
    // VoiceSession made from them, reconnection with a backoff when it drops or is refused, and the
    // whisper list as the server's changes leave it (external mode). VoiceClient forwards its frames
    // here instead of to RakVoice; everything else about voice (capture, gates, mixing) stays its own.
    //
    // Main thread only, like VoiceClient.
    class VoiceLink final {
      public:
        struct Settings {
            MumbleMode mode = MumbleMode::Embedded;
            // Empty: `gameHost`.
            std::string host;
            uint16_t port = kDefaultMumblePort;
            std::string password;
            std::string certificateSha256;
            // The address the client reached the game server on.
            std::string gameHost;
            // Our own player guid: the user name we take on an external server.
            uint64_t self = 0;
            // Tests: never use UDP.
            bool tcpOnly = false;
        };

        // Backoff between attempts, doubling from the first to the last.
        static constexpr int64_t kFirstRetryMs = 1000;
        static constexpr int64_t kLastRetryMs  = 30000;

        VoiceLink() = default;
        ~VoiceLink();

        VoiceLink(const VoiceLink &)            = delete;
        VoiceLink &operator=(const VoiceLink &) = delete;

        // (Re)starts with these settings on the next Update. The whisper list is kept: it is the game
        // server's, and outlives a voice connection.
        void Configure(const Settings &settings);

        // Disconnects and forgets the settings and the whisper list.
        void Reset();

        // Disconnects, keeping both: the next Update reconnects. What closing the voice session does.
        void Disconnect();

        bool IsConfigured() const {
            return _configured;
        }

        bool IsExternal() const {
            return _configured && _settings.mode == MumbleMode::External;
        }

        // Once per tick: connects when due, and after a failure waits out the backoff, then tries again.
        void Update(int64_t nowMs);

        bool IsConnected() const {
            return _session != nullptr && _session->GetState() == ConnectionState::Connected;
        }

        // External: a change from the VoiceWhisperTargets RPC.
        void ApplyTargets(bool reset, const std::vector<uint64_t> &added, const std::vector<uint64_t> &removed);

        size_t GetTargetCount() const {
            return _targets.size();
        }

        // The session while one is running, else null.
        VoiceSession *GetSession() const {
            return _session.get();
        }

        // VoiceSession's, or nothing while there is no session.
        void SendFrame(const int16_t *pcm);
        void GetActiveSpeakers(std::vector<uint64_t> &out);
        bool ReceiveFrameFrom(uint64_t speaker, int16_t *pcm);

        // Attempts that failed since the last connection, for diagnostics and tests.
        uint32_t GetFailures() const {
            return _failures;
        }

      private:
        void StartSession();
        void PushTargets();

        Settings _settings;
        bool _configured = false;
        std::unique_ptr<VoiceSession> _session;
        bool _announced     = false;
        uint32_t _failures  = 0;
        uint32_t _nameRetry = 0;
        int64_t _retryAtMs  = 0;
        std::unordered_set<uint64_t> _targets;
        std::vector<uint64_t> _targetScratch;
    };
} // namespace Framework::Voice::Mumble
