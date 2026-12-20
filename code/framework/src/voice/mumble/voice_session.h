/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "client_connection.h"

#include "voice/voice_config.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Framework::Voice::Mumble {
    // How a player's guid becomes a Mumble user name and back: the decimal guid, optionally followed
    // by '-' and anything (a client retrying a name already in use on murmurd appends a counter).
    std::string GuidUserName(uint64_t guid, uint32_t attempt = 0);
    std::optional<uint64_t> ParseGuidUserName(std::string_view name);

    // Mumble voice as VoiceClient uses it, in place of RakVoice: a ClientConnection, the Opus encoder
    // for our microphone, and a decoder per remote speaker, keyed by player guid the way RakVoice keys
    // them. Encoding and decoding run on the connection's thread, as RakVoice runs its codec on the
    // network thread, so a long game frame neither delays our voice nor stops the others decoding.
    //
    // SendFrame, SetTargets and the two speaker reads are safe from any one thread at a time: the
    // client calls them from its main thread.
    class VoiceSession final {
      public:
        struct Settings {
            ConnectionSettings connection;
            uint32_t bitrate = kBitrate;
            // Whisper to the players SetTargets names instead of talking to the channel: what a client
            // does on a server that cannot route by proximity itself (murmurd).
            bool useTargets = false;
        };

        struct Stats {
            ClientConnection::Stats connection {};
            uint64_t framesEncoded   = 0;
            uint64_t framesDecoded   = 0;
            uint64_t framesConcealed = 0;
            uint64_t framesDropped   = 0; // queued for a speaker nobody drained, and overwritten
        };

        VoiceSession();
        ~VoiceSession();

        VoiceSession(const VoiceSession &)            = delete;
        VoiceSession &operator=(const VoiceSession &) = delete;

        bool Start(const Settings &settings);
        // Idempotent.
        void Stop();

        ConnectionState GetState() const {
            return _connection.GetState();
        }

        std::string GetError() const {
            return _connection.GetError();
        }

        RejectType GetRejectType() const {
            return _connection.GetRejectType();
        }

        bool IsUdpActive() const {
            return _connection.IsUdpActive();
        }

        // Our own session, 0 until connected.
        uint32_t GetSession() const {
            return _connection.GetSession();
        }

        Stats GetStats() const;

        // One captured frame of kFrameSamples mono samples at kSampleRate. Dropped until connected,
        // and under targets while nobody is targeted.
        void SendFrame(const int16_t *pcm);

        // The players our voice reaches when whispering (Settings::useTargets), by guid. Resolved to
        // sessions as the server announces users; registered with the server as VoiceTarget 1.
        void SetTargets(std::vector<uint64_t> guids);

        // Speakers with decoded audio queued or a decoder still held, as RakVoice::GetActiveSpeakers.
        void GetActiveSpeakers(std::vector<uint64_t> &out);

        // One kFrameSamples frame of `speaker`'s audio; false when less than a frame is queued.
        bool ReceiveFrameFrom(uint64_t speaker, int16_t *pcm);

        // Users the server announced whose name is a guid, which is how voice reaches a speaker.
        size_t GetKnownSpeakerCount() const;
        // Sessions currently registered on VoiceTarget 1 (external mode).
        size_t GetRegisteredTargetCount() const;

      private:
        struct Codec;
        struct Speaker {
            std::vector<int16_t> samples; // ring
            size_t head           = 0;
            size_t size           = 0;
            int64_t lastArrivalMs = 0;
        };

        // On the connection's thread.
        void OnAudio(const InboundAudio &audio);
        void OnUser(const RemoteUser &user, bool removed);
        void Encode(const std::vector<int16_t> &pcm);
        void ResolveTargets();
        void PushSamples(uint64_t speaker, const int16_t *samples, size_t count, int64_t nowMs);

        ClientConnection _connection;
        Settings _settings;
        std::unique_ptr<Codec> _codec; // owned by the connection's thread between Start and Stop

        mutable std::mutex _mutex;
        std::unordered_map<uint64_t, Speaker> _speakers;
        size_t _knownSpeakers     = 0;
        size_t _registeredTargets = 0;
        Stats _stats {};
    };
} // namespace Framework::Voice::Mumble
