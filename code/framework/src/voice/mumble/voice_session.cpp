/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_session.h"

#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>

namespace Framework::Voice::Mumble {
    namespace {
        // The target a whispering client registers and talks to.
        constexpr uint32_t kWhisperTarget = 1;

        // Decoded audio waiting for the client to drain it, per speaker: about 340ms. More only builds
        // latency the playout buffer would trim anyway; past it the oldest is overwritten.
        constexpr size_t kQueueSamples = 16384;

        // Mumble's sequence numbers count 10ms frames.
        constexpr uint32_t kSamplesPerSequence = kSampleRate / 100;

        // A gap of at most this many sequence steps inside a talk spurt is concealed (Opus PLC);
        // longer ones are the talker pausing, or a burst nothing could hide.
        constexpr uint64_t kMaxConcealedSteps = 6;

        // Largest decode: 120ms, the longest Opus packet.
        constexpr size_t kMaxDecodeSamples = kSampleRate * 120 / 1000;

        int64_t NowMs() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    } // namespace

    std::string GuidUserName(uint64_t guid, uint32_t attempt) {
        return attempt == 0 ? std::to_string(guid) : std::to_string(guid) + "-" + std::to_string(attempt);
    }

    std::optional<uint64_t> ParseGuidUserName(std::string_view name) {
        const size_t dash          = name.find('-');
        const std::string_view num = name.substr(0, dash);
        uint64_t guid              = 0;
        const auto [end, ec]       = std::from_chars(num.data(), num.data() + num.size(), guid);
        if (ec != std::errc() || end != num.data() + num.size() || num.empty() || guid == 0) {
            return std::nullopt;
        }
        return guid;
    }

    struct VoiceSession::Codec {
        struct Decoder {
            OpusDecoder *decoder  = nullptr;
            uint64_t guid         = 0;
            uint64_t nextSequence = 0;
            bool primed           = false;
            int64_t lastMs        = 0;
        };

        OpusEncoder *encoder = nullptr;
        std::unordered_map<uint32_t, Decoder> decoders;
        std::unordered_map<uint32_t, uint64_t> sessionGuids;
        std::unordered_map<uint64_t, uint32_t> guidSessions;
        std::vector<uint64_t> targetGuids;
        std::vector<uint32_t> registeredTargets;
        uint32_t registeredOnSession = 0;
        int64_t lastPruneMs          = 0;
        std::array<int16_t, kMaxDecodeSamples> pcm {};
        std::array<uint8_t, kMaxOpusPacketSize> packet {};

        ~Codec() {
            if (encoder != nullptr) {
                opus_encoder_destroy(encoder);
            }
            for (auto &[session, entry] : decoders) {
                opus_decoder_destroy(entry.decoder);
            }
        }

        void DropDecoder(uint32_t session) {
            const auto it = decoders.find(session);
            if (it != decoders.end()) {
                opus_decoder_destroy(it->second.decoder);
                decoders.erase(it);
            }
        }
    };

    VoiceSession::~VoiceSession() {
        Stop();
    }

    VoiceSession::VoiceSession() = default;

    bool VoiceSession::Start(const Settings &settings) {
        Stop();
        _settings = settings;

        auto codec     = std::make_unique<Codec>();
        int error      = OPUS_OK;
        codec->encoder = opus_encoder_create(static_cast<opus_int32>(kSampleRate), static_cast<int>(kChannels), OPUS_APPLICATION_VOIP, &error);
        if (error != OPUS_OK || codec->encoder == nullptr) {
            return false;
        }
        opus_encoder_ctl(codec->encoder, OPUS_SET_BITRATE(static_cast<opus_int32>(settings.bitrate)));
        opus_encoder_ctl(codec->encoder, OPUS_SET_VBR(1));
        opus_encoder_ctl(codec->encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        _codec = std::move(codec);

        _connection.SetAudioHandler([this](const InboundAudio &audio) {
            OnAudio(audio);
        });
        _connection.SetUserHandler([this](const RemoteUser &user, bool removed) {
            OnUser(user, removed);
        });
        _connection.SetConnectedHandler([this](uint32_t) {
            ResolveTargets();
        });
        if (!_connection.Start(settings.connection)) {
            _codec.reset();
            return false;
        }
        return true;
    }

    void VoiceSession::Stop() {
        // Joins the connection's thread first: nothing below races a callback.
        _connection.Stop();
        _codec.reset();
        const std::lock_guard lock(_mutex);
        _speakers.clear();
        _knownSpeakers     = 0;
        _registeredTargets = 0;
    }

    VoiceSession::Stats VoiceSession::GetStats() const {
        Stats out;
        {
            const std::lock_guard lock(_mutex);
            out = _stats;
        }
        out.connection = _connection.GetStats();
        return out;
    }

    size_t VoiceSession::GetKnownSpeakerCount() const {
        const std::lock_guard lock(_mutex);
        return _knownSpeakers;
    }

    size_t VoiceSession::GetRegisteredTargetCount() const {
        const std::lock_guard lock(_mutex);
        return _registeredTargets;
    }

    void VoiceSession::SendFrame(const int16_t *pcm) {
        if (pcm == nullptr || _connection.GetState() != ConnectionState::Connected) {
            return;
        }
        _connection.Post([this, frame = std::vector<int16_t>(pcm, pcm + kFrameSamples)] {
            Encode(frame);
        });
    }

    void VoiceSession::Encode(const std::vector<int16_t> &pcm) {
        if (_codec == nullptr) {
            return;
        }
        // Whispering to nobody: nothing to send.
        if (_settings.useTargets && _codec->registeredTargets.empty()) {
            return;
        }
        const opus_int32 length = opus_encode(_codec->encoder, pcm.data(), static_cast<int>(kFrameSamples), _codec->packet.data(), static_cast<opus_int32>(_codec->packet.size()));
        if (length <= 0) {
            return;
        }
        _connection.SendAudio(_settings.useTargets ? static_cast<uint8_t>(kWhisperTarget) : kTargetNormal, _codec->packet.data(), static_cast<size_t>(length), false, (kFrameSamples * 1000) / kSampleRate);
        const std::lock_guard lock(_mutex);
        _stats.framesEncoded++;
    }

    void VoiceSession::SetTargets(std::vector<uint64_t> guids) {
        if (!_settings.useTargets) {
            return;
        }
        _connection.Post([this, guids = std::move(guids)]() mutable {
            if (_codec == nullptr) {
                return;
            }
            _codec->targetGuids = std::move(guids);
            ResolveTargets();
        });
    }

    void VoiceSession::ResolveTargets() {
        if (_codec == nullptr || !_settings.useTargets) {
            return;
        }
        const uint32_t session = _connection.GetSession();
        if (session == 0) {
            return;
        }
        std::vector<uint32_t> sessions;
        sessions.reserve(_codec->targetGuids.size());
        for (const uint64_t guid : _codec->targetGuids) {
            const auto it = _codec->guidSessions.find(guid);
            if (it != _codec->guidSessions.end() && it->second != session) {
                sessions.push_back(it->second);
            }
        }
        std::sort(sessions.begin(), sessions.end());
        if (sessions == _codec->registeredTargets && _codec->registeredOnSession == session) {
            return;
        }
        _codec->registeredTargets   = sessions;
        _codec->registeredOnSession = session;
        {
            const std::lock_guard lock(_mutex);
            _registeredTargets = sessions.size();
        }
        _connection.SetVoiceTarget(kWhisperTarget, sessions);
    }

    void VoiceSession::OnUser(const RemoteUser &user, bool removed) {
        if (_codec == nullptr) {
            return;
        }
        const auto previous = _codec->sessionGuids.find(user.session);
        if (previous != _codec->sessionGuids.end()) {
            const auto mapped = _codec->guidSessions.find(previous->second);
            if (mapped != _codec->guidSessions.end() && mapped->second == user.session) {
                _codec->guidSessions.erase(mapped);
            }
            _codec->sessionGuids.erase(previous);
        }
        if (removed) {
            _codec->DropDecoder(user.session);
        }
        else if (const std::optional<uint64_t> guid = ParseGuidUserName(user.name)) {
            _codec->sessionGuids[user.session] = *guid;
            _codec->guidSessions[*guid]        = user.session;
        }
        {
            const std::lock_guard lock(_mutex);
            _knownSpeakers = _codec->sessionGuids.size();
        }
        ResolveTargets();
    }

    void VoiceSession::OnAudio(const InboundAudio &audio) {
        if (_codec == nullptr) {
            return;
        }
        const int64_t nowMs = NowMs();

        // Decoders nobody has spoken through for a while are given back.
        if (nowMs - _codec->lastPruneMs > 1000) {
            _codec->lastPruneMs = nowMs;
            for (auto it = _codec->decoders.begin(); it != _codec->decoders.end();) {
                if (nowMs - it->second.lastMs > static_cast<int64_t>(kSpeakerSilenceTimeoutMs)) {
                    opus_decoder_destroy(it->second.decoder);
                    it = _codec->decoders.erase(it);
                    continue;
                }
                ++it;
            }
        }

        const auto known = _codec->sessionGuids.find(audio.session);
        if (known == _codec->sessionGuids.end()) {
            return;
        }
        const uint64_t guid = known->second;

        auto [it, inserted]     = _codec->decoders.try_emplace(audio.session);
        Codec::Decoder &decoder = it->second;
        if (inserted || decoder.guid != guid) {
            if (decoder.decoder != nullptr) {
                opus_decoder_destroy(decoder.decoder);
            }
            int error       = OPUS_OK;
            decoder         = {};
            decoder.decoder = opus_decoder_create(static_cast<opus_int32>(kSampleRate), static_cast<int>(kChannels), &error);
            decoder.guid    = guid;
            if (error != OPUS_OK || decoder.decoder == nullptr) {
                _codec->decoders.erase(it);
                return;
            }
        }

        if (decoder.primed) {
            // Late or repeated: the audio after it has already been played.
            if (audio.sequence < decoder.nextSequence && decoder.nextSequence - audio.sequence < 1000) {
                return;
            }
            // A short gap inside a talk spurt is loss, which Opus conceals better than silence.
            const uint64_t gap = audio.sequence - decoder.nextSequence;
            if (audio.sequence > decoder.nextSequence && gap <= kMaxConcealedSteps && nowMs - decoder.lastMs < 200) {
                const int concealed = opus_decode(decoder.decoder, nullptr, 0, _codec->pcm.data(), static_cast<int>(gap * kSamplesPerSequence), 0);
                if (concealed > 0) {
                    PushSamples(guid, _codec->pcm.data(), static_cast<size_t>(concealed), nowMs);
                    const std::lock_guard lock(_mutex);
                    _stats.framesConcealed++;
                }
            }
        }

        if (audio.length == 0 || audio.opus == nullptr) {
            if (audio.terminator) {
                decoder.primed = false;
                decoder.lastMs = nowMs;
            }
            return;
        }

        const int samples = opus_decode(decoder.decoder, audio.opus, static_cast<opus_int32>(audio.length), _codec->pcm.data(), static_cast<int>(_codec->pcm.size()), 0);
        if (samples <= 0) {
            return;
        }
        decoder.nextSequence = audio.sequence + std::max<uint64_t>(static_cast<uint64_t>(samples) / kSamplesPerSequence, 1);
        decoder.primed       = !audio.terminator;
        decoder.lastMs       = nowMs;
        PushSamples(guid, _codec->pcm.data(), static_cast<size_t>(samples), nowMs);
        const std::lock_guard lock(_mutex);
        _stats.framesDecoded++;
    }

    void VoiceSession::PushSamples(uint64_t speaker, const int16_t *samples, size_t count, int64_t nowMs) {
        const std::lock_guard lock(_mutex);
        Speaker &queue = _speakers[speaker];
        if (queue.samples.empty()) {
            queue.samples.resize(kQueueSamples);
        }
        queue.lastArrivalMs = nowMs;
        for (size_t i = 0; i < count; i++) {
            const size_t tail   = (queue.head + queue.size) % kQueueSamples;
            queue.samples[tail] = samples[i];
            if (queue.size < kQueueSamples) {
                queue.size++;
            }
            else {
                queue.head = (queue.head + 1) % kQueueSamples;
            }
        }
        if (queue.size == kQueueSamples) {
            _stats.framesDropped++;
        }
    }

    void VoiceSession::GetActiveSpeakers(std::vector<uint64_t> &out) {
        out.clear();
        const int64_t nowMs = NowMs();
        const std::lock_guard lock(_mutex);
        for (auto it = _speakers.begin(); it != _speakers.end();) {
            if (it->second.size < kFrameSamples && nowMs - it->second.lastArrivalMs > static_cast<int64_t>(kSpeakerSilenceTimeoutMs)) {
                it = _speakers.erase(it);
                continue;
            }
            out.push_back(it->first);
            ++it;
        }
    }

    bool VoiceSession::ReceiveFrameFrom(uint64_t speaker, int16_t *pcm) {
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        if (it == _speakers.end() || it->second.size < kFrameSamples) {
            return false;
        }
        Speaker &queue = it->second;
        for (uint32_t i = 0; i < kFrameSamples; i++) {
            pcm[i]     = queue.samples[queue.head];
            queue.head = (queue.head + 1) % kQueueSamples;
        }
        queue.size -= kFrameSamples;
        return true;
    }
} // namespace Framework::Voice::Mumble
