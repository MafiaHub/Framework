/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "speaker_stream.h"

#include "voice_uplink.h"

#include <opus.h>
#include <speex/speex_jitter.h>

#include <algorithm>
#include <cstring>

namespace Framework::Voice {
    namespace {
        // Opus's concealment extrapolates the last sound and fades; past this many frames in a row
        // there is nothing left of it worth playing.
        constexpr uint32_t kMaxConcealedFrames = 5;

        // This long with nothing to play and nothing waiting, and the talker has stopped without
        // saying so (the marker was lost, or they left): stop the clock rather than run it on.
        constexpr uint32_t kIdleAfterMissedFrames = 10;

        // The deepest-buffer measure gives up one frame of depth per this many frames played, so
        // one bad second does not keep the latency up for the rest of the conversation.
        constexpr uint32_t kDepthDecayFrames = 250;

        // A frame numbered this far before the newest is not late, no connection reorders by half a
        // second: the talker's numbers went back. They stand still while a microphone is off, and a mix
        // that goes out as that player (CrowdMixer) goes on meanwhile. While something is playing it takes
        // two such frames in a row, so that a stray packet stops nothing.
        constexpr int kRestartedFrames = 25;
    } // namespace

    SpeakerStream::SpeakerStream() {
        _jitter = jitter_buffer_init(static_cast<int>(kFrameSamples));
        // What it keeps in hand beyond what the arrivals strictly need.
        spx_int32_t margin = static_cast<spx_int32_t>(kJitterMarginFrames * kFrameSamples);
        jitter_buffer_ctl(_jitter, JITTER_BUFFER_SET_MARGIN, &margin);

        int error = 0;
        _decoder  = opus_decoder_create(static_cast<opus_int32>(kSampleRate), static_cast<int>(kChannels), &error);
        if (error != OPUS_OK) {
            _decoder = nullptr;
        }
    }

    SpeakerStream::~SpeakerStream() {
        if (_decoder != nullptr) {
            opus_decoder_destroy(_decoder);
        }
        jitter_buffer_destroy(_jitter);
    }

    uint32_t SpeakerStream::BufferedFrames() const {
        if (_state == State::Idle) {
            return 0;
        }
        if (_state == State::Starting) {
            return _gathered;
        }

        spx_int32_t count = 0;
        jitter_buffer_ctl(_jitter, JITTER_BUFFER_GET_AVALIABLE_COUNT, &count);
        return static_cast<uint32_t>(std::max<spx_int32_t>(count, 0));
    }

    void SpeakerStream::Push(uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs) {
        if (payload == nullptr || length == 0 || length > kMaxFramePayloadBytes || _decoder == nullptr) {
            return;
        }

        // The 16-bit number wraps every 22 minutes of the talker's microphone; the buffer's
        // timestamps do not have to. Measured from the newest frame seen, so a packet that
        // arrives out of order lands before it and does not pull the count back.
        uint32_t frame = sequence;
        if (_sequenced) {
            const int16_t ahead = static_cast<int16_t>(sequence - _newestSequence);
            frame               = _newestFrame + static_cast<uint32_t>(static_cast<int32_t>(ahead));
            if (ahead < -kRestartedFrames && length > kPauseMarkerBytes) {
                const auto since = static_cast<uint16_t>(sequence - _strayedSequence);
                const bool again = _strayed && since > 0 && since <= kRestartedFrames;
                _strayed         = true;
                _strayedSequence = sequence;
                if (_state != State::Idle && !again) {
                    _counters.late++;
                    return;
                }
                GoIdle();
                _sequenced = false;
            }
        }
        if (!_sequenced || static_cast<int32_t>(frame - _newestFrame) > 0) {
            _sequenced      = true;
            _strayed        = false;
            _newestSequence = sequence;
            _newestFrame    = frame;
        }

        _lastPacketMs            = nowMs;
        const uint32_t timestamp = frame * kFrameSamples;

        if (length <= kPauseMarkerBytes) {
            // Nothing follows this frame until the talker speaks again.
            _pauseAt  = timestamp;
            _hasPause = true;
            return;
        }

        _lastAudioMs = nowMs;

        if (_state == State::Idle) {
            _state    = State::Starting;
            _gathered = 0;
            _missed   = 0;
            _paused   = false;
            // The decoder is left as the last word left it, which is where the talker's encoder
            // is too: reset on this side alone, the first frame of a word decodes to a murmur.
        }
        else if (_state == State::Playing && static_cast<int32_t>(timestamp + kFrameSamples - static_cast<uint32_t>(jitter_buffer_get_pointer_timestamp(_jitter))) <= 0) {
            _counters.late++;
        }
        _gathered++;

        Recent &recent   = _recent[_recentNext];
        _recentNext      = (_recentNext + 1) % static_cast<uint32_t>(_recent.size());
        recent.timestamp = timestamp;
        recent.length    = length;
        recent.used      = true;
        std::memcpy(recent.data.data(), payload, length);

        JitterBufferPacket packet {};
        packet.data      = const_cast<char *>(reinterpret_cast<const char *>(payload));
        packet.len       = length;
        packet.timestamp = timestamp;
        packet.span      = kFrameSamples;
        jitter_buffer_put(_jitter, &packet);
    }

    void SpeakerStream::GoIdle() {
        // Reset, not left to run: the next word is timed from when it comes, and the buffer syncs
        // on its first packet instead of holding it against a clock that ran through the silence.
        jitter_buffer_reset(_jitter);
        _state    = State::Idle;
        _gathered = 0;
        _missed   = 0;
        _paused   = false;
        _hasPause = false;
        for (Recent &recent : _recent) {
            recent.used = false;
        }

        // What the connection needed this time is what the next word starts with.
        _startDepth = std::clamp(_deepest, kJitterStartFrames, kJitterMaxStartFrames);
    }

    const SpeakerStream::Recent *SpeakerStream::FindRecent(uint32_t timestamp) const {
        for (const Recent &recent : _recent) {
            if (recent.used && recent.timestamp == timestamp) {
                return &recent;
            }
        }
        return nullptr;
    }

    void SpeakerStream::FollowEncoder(const uint8_t *packet, uint32_t length) {
        const uint32_t encoder = VoiceUplink::EncoderOf(packet, length);
        if (encoder != _encoder) {
            // What the other one left behind would be taken for this one's last frame, and a mix is
            // louder than any voice in it: a burst several times too loud.
            opus_decoder_ctl(_decoder, OPUS_RESET_STATE);
            _encoder = encoder;
        }
    }

    bool SpeakerStream::Conceal(int16_t *out, uint32_t timestamp) {
        // The packet after the lost one carries a coarse copy of it.
        if (const Recent *next = FindRecent(timestamp + kFrameSamples)) {
            FollowEncoder(next->data.data(), next->length);
            if (opus_decode(_decoder, next->data.data(), static_cast<opus_int32>(next->length), out, static_cast<int>(kFrameSamples), 1) == static_cast<int>(kFrameSamples)) {
                _counters.recovered++;
                return true;
            }
        }

        if (_missed > kMaxConcealedFrames || opus_decode(_decoder, nullptr, 0, out, static_cast<int>(kFrameSamples), 0) != static_cast<int>(kFrameSamples)) {
            std::fill_n(out, kFrameSamples, int16_t {0});
            return false;
        }

        _counters.concealed++;
        return true;
    }

    bool SpeakerStream::Pull(int16_t *out, int64_t nowMs) {
        if (_state == State::Idle || _decoder == nullptr) {
            std::fill_n(out, kFrameSamples, int16_t {0});
            return false;
        }

        if (_state == State::Starting) {
            // Enough gathered, or all there is: a word shorter than the depth is played once
            // nothing more has come for as long as the depth is deep.
            const bool ended = (nowMs - _lastPacketMs) >= static_cast<int64_t>(_startDepth) * kFrameMs;
            if (_gathered < _startDepth && !ended) {
                std::fill_n(out, kFrameSamples, int16_t {0});
                return false;
            }
            _state      = State::Playing;
            _deepest    = 0;
            _deepestAge = 0;
        }

        // The depth the connection is using, for the next start.
        const uint32_t depth = BufferedFrames();
        if (depth >= _deepest) {
            _deepest    = depth;
            _deepestAge = 0;
        }
        else if (++_deepestAge >= kDepthDecayFrames) {
            _deepest--;
            _deepestAge = 0;
        }

        JitterBufferPacket packet {};
        packet.data        = reinterpret_cast<char *>(_scratch.data());
        packet.len         = static_cast<spx_uint32_t>(_scratch.size());
        spx_int32_t offset = 0;
        const int result   = jitter_buffer_get(_jitter, &packet, static_cast<spx_int32_t>(kFrameSamples), &offset);

        bool audio = false;
        if (result == JITTER_BUFFER_OK) {
            _missed = 0;
            _paused = false;
            // Audio at or past the marker: the talker is speaking again.
            if (_hasPause && static_cast<int32_t>(packet.timestamp - _pauseAt) >= 0) {
                _hasPause = false;
            }
            FollowEncoder(_scratch.data(), static_cast<uint32_t>(packet.len));
            audio = opus_decode(_decoder, _scratch.data(), static_cast<opus_int32>(packet.len), out, static_cast<int>(kFrameSamples), 0) == static_cast<int>(kFrameSamples);
            if (audio) {
                _counters.decoded++;
            }
            else {
                std::fill_n(out, kFrameSamples, int16_t {0});
            }
        }
        else {
            _missed++;
            // The talker said so: from their marker on, a missing frame is the pause itself.
            if (_hasPause && static_cast<int32_t>(packet.timestamp - _pauseAt) >= 0) {
                _paused = true;
            }

            if (_paused) {
                std::fill_n(out, kFrameSamples, int16_t {0});
            }
            else {
                audio = Conceal(out, packet.timestamp);
            }
        }
        jitter_buffer_tick(_jitter);

        // Nothing played and nothing waiting: a pause, or a talker gone without a word.
        if (result != JITTER_BUFFER_OK && BufferedFrames() == 0 && (_paused || _missed >= kIdleAfterMissedFrames)) {
            GoIdle();
        }

        return audio;
    }
} // namespace Framework::Voice
