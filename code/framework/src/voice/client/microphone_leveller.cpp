/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "microphone_leveller.h"

#include "mixer.h"

#include <algorithm>
#include <cmath>

namespace Framework::Voice {
    namespace {
        constexpr float kSpeechLikely = 0.6f;
        // Two seconds of speech.
        constexpr float kLearnRate = 0.01f;
    } // namespace

    void MicrophoneLeveller::Reset() {
        *this = {};
    }

    void MicrophoneLeveller::Process(int16_t *frame, float level, float speech) {
        const float from = _gain;
        if (speech >= kSpeechLikely) {
            _power += (level * level - _power) * kLearnRate;
            _gain = std::clamp(kTargetLevel / std::sqrt(std::max(_power, 1e-9f)), kMinGain, kMaxGain);
        }
        if (from == 1.0f && _gain == 1.0f) {
            return;
        }

        // Across the frame, so that a change of gain is not a click.
        const float step = (_gain - from) / static_cast<float>(kFrameSamples);
        for (uint32_t i = 0; i < kFrameSamples; i++) {
            const float sample = static_cast<float>(frame[i]) / 32768.0f * (from + step * static_cast<float>(i + 1));
            frame[i]           = static_cast<int16_t>(std::lrintf(SoftLimit(sample) * 32767.0f));
        }
    }
} // namespace Framework::Voice
