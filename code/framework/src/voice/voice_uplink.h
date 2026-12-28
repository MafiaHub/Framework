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
#include <span>

struct OpusEncoder;

namespace Framework::Voice {
    // What the microphone sends: one Opus packet per 20ms frame, numbered by when it was captured.
    //
    // The number is the frame's place in time, not a count of packets: it advances for every frame
    // the microphone produced, sent or not. A listener plays frame n exactly n frames after frame
    // 0, so a pause between two words is the same pause on their side, and a gap in the numbers
    // that follows no pause marker is a packet the network lost.
    //
    // Silence is not sent. Its first frame is, as a pause marker (kPauseMarkerBytes or fewer of
    // payload): it tells the listener that nothing follows, so they neither conceal a loss that
    // is not one nor wait for a timeout to know the talker stopped.
    //
    // Single threaded: the thread that drains the microphone owns it.
    class VoiceUplink final {
      public:
        VoiceUplink();
        ~VoiceUplink();
        VoiceUplink(const VoiceUplink &)            = delete;
        VoiceUplink &operator=(const VoiceUplink &) = delete;

        // False when the encoder could not be created; nothing is ever sent then.
        bool IsReady() const {
            return _encoder != nullptr;
        }

        void SetBitrate(uint32_t bitsPerSecond);

        // For a mix of voices whose own encoders already left out their silence: Opus works as hard as
        // `complexity` says, 0 to 10, and codes every frame it is given. Below 7 it can not tell a held
        // note from noise, and would take people singing for silence.
        void SetForMix(int complexity);

        // A captured frame the gate let through. Returns the packet to send for it, empty
        // when there is none: silence past its first frame. The span is valid until the next call.
        std::span<const uint8_t> Encode(const int16_t *frame);

        // The gate closed on a frame. Returns the pause marker to send in its place if the last
        // frame sent was audio, empty otherwise.
        std::span<const uint8_t> Close();

        // A new session: the next frame is the first the listeners hear of us.
        void Reset();

      private:
        OpusEncoder *_encoder = nullptr;
        // Whether the last packet handed out carried audio, so that a pause is marked once.
        bool _audioSent = false;
        std::array<uint8_t, kMaxFramePayloadBytes> _packet {};
    };
} // namespace Framework::Voice
