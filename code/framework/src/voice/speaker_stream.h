/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/voice_config.h"

#include <array>
#include <cstdint>

struct OpusDecoder;
struct JitterBuffer_;

namespace Framework::Voice {
    // One speaker, from the packets the network delivers to the audio a device plays.
    //
    // The packets go into a speexdsp jitter buffer (speex_jitter.h, the one Mumble and FiveM play
    // voice through), keyed on the frame number the talker stamped them with (VoiceUplink), and
    // come out one 20ms frame at a time for whoever plays them. The buffer reorders, tells a lost
    // frame from a late one, and sizes its own delay to the connection; Opus rebuilds a lost frame
    // from the next one's FEC copy when it is there and conceals it when it is not.
    //
    // What this class adds is what a jitter buffer leaves to its caller:
    //  - a talker who stopped (a pause marker, or nothing left to play) stops the buffer's clock,
    //    so that silence is silence and not a run of losses to conceal;
    //  - a talker who starts again is held until a little audio has gathered, as much as the
    //    connection needed last time, so the first word does not play off an empty buffer.
    //
    // Not thread safe: VoiceStreams holds the lock that Push and Pull meet under.
    class SpeakerStream final {
      public:
        SpeakerStream();
        ~SpeakerStream();
        SpeakerStream(const SpeakerStream &)            = delete;
        SpeakerStream &operator=(const SpeakerStream &) = delete;

        // A packet as it arrived: the talker's frame number and its Opus payload.
        void Push(uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs);

        // The next 20ms, kFrameSamples of them, always written. True when it is audio (decoded,
        // rebuilt or concealed), false when it is silence. `nowMs` is on Push's clock.
        bool Pull(int16_t *out, int64_t nowMs);

        // When the last packet carrying audio arrived; 0 before the first.
        int64_t LastAudioMs() const {
            return _lastAudioMs;
        }

        // When anything last arrived; 0 before the first.
        int64_t LastPacketMs() const {
            return _lastPacketMs;
        }

        // Frames of audio waiting to be played.
        uint32_t BufferedFrames() const;

        // How much audio is gathered before a talker who starts again is played, in frames.
        uint32_t StartDepthFrames() const {
            return _startDepth;
        }

        struct Counters {
            uint64_t decoded   = 0; // frames played from their own packet
            uint64_t recovered = 0; // lost, rebuilt from the next packet's FEC copy
            uint64_t concealed = 0; // lost or late, extrapolated by Opus
            uint64_t late      = 0; // packets that arrived after their frame was played
        };
        const Counters &GetCounters() const {
            return _counters;
        }

      private:
        enum class State : uint8_t {
            // Nothing to play: the buffer's clock is stopped.
            Idle,
            // Audio is arriving, and is held until StartDepthFrames of it have gathered.
            Starting,
            Playing,
        };

        // The next frame's own bytes, kept beside the jitter buffer for Opus's FEC: a lost frame
        // is rebuilt from the packet after it, which the buffer would only hand over a frame later.
        struct Recent {
            uint32_t timestamp = 0;
            uint32_t length    = 0;
            bool used          = false;
            std::array<uint8_t, kMaxFramePayloadBytes> data {};
        };

        void GoIdle();
        // Before anything of this packet is decoded: the decoder starts anew when another encoder made it.
        void FollowEncoder(const uint8_t *packet, uint32_t length);
        const Recent *FindRecent(uint32_t timestamp) const;
        bool Conceal(int16_t *out, uint32_t timestamp);

        JitterBuffer_ *_jitter = nullptr;
        OpusDecoder *_decoder  = nullptr;

        // VoiceUplink::EncoderOf the last packet decoded.
        uint32_t _encoder = 0;

        State _state = State::Idle;
        // The talker's 16-bit frame number, unwrapped: the newest seen.
        bool _sequenced          = false;
        uint16_t _newestSequence = 0;
        uint32_t _newestFrame    = 0;
        // The last frame numbered far before that one, with nothing newer since.
        bool _strayed             = false;
        uint16_t _strayedSequence = 0;
        // Where the talker's last pause marker says their silence begins.
        bool _hasPause    = false;
        uint32_t _pauseAt = 0;

        int64_t _lastAudioMs  = 0;
        int64_t _lastPacketMs = 0;
        // Audio packets put since the buffer was last reset, for Starting.
        uint32_t _gathered = 0;
        // The talker said a pause follows: a missing frame is silence, not a loss.
        bool _paused = false;
        // Consecutive frames with nothing of their own to play.
        uint32_t _missed = 0;

        // What the connection needed: the deepest the buffer ran lately, decaying.
        uint32_t _startDepth = kJitterStartFrames;
        uint32_t _deepest    = 0;
        uint32_t _deepestAge = 0;

        std::array<Recent, 8> _recent {};
        uint32_t _recentNext = 0;
        std::array<uint8_t, kMaxFramePayloadBytes> _scratch {};
        Counters _counters;
    };
} // namespace Framework::Voice
