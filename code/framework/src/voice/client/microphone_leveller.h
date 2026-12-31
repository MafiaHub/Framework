/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/voice_config.h"

#include <cstdint>

namespace Framework::Voice {
    // Brings what a microphone sends to one level, so that nobody has to turn a quiet one up for
    // themselves. Before the encoder, so it holds in a crowd's mix too.
    //
    // It learns how loud the player speaks over seconds of speech, never from the pauses, so a
    // shout stays a shout and a silent room is not turned up until it hisses. It adds no delay and
    // holds no audio back: speexdsp's own gain control overlaps its frames, which would send the
    // end of one push-to-talk press at the start of the next.
    //
    // One thread at a time: VoiceClient's capture thread owns it.
    class MicrophoneLeveller final {
      public:
        // The RMS speech is brought to (-20 dBFS), and how far a frame may be turned to get there:
        // past 12 dB up, a microphone's own noise is what is heard.
        static constexpr float kTargetLevel = 0.1f;
        static constexpr float kMinGain     = 0.5f;
        static constexpr float kMaxGain     = 4.0f;

        // Turns one kFrameSamples frame in place. `level` is its RMS, 0 to 1, and `speech` is how likely it is to hold any, 0 to 1
        // (NoiseSuppressor): a frame that is not speech is turned like the others, and not learnt from.
        void Process(int16_t *frame, float level, float speech);

        // For a new microphone.
        void Reset();

        float GetGain() const {
            return _gain;
        }

      private:
        float _power = kTargetLevel * kTargetLevel;
        float _gain  = 1.0f;
    };
} // namespace Framework::Voice
