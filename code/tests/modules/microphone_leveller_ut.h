/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <core_modules.h>

#include <voice/client/microphone_leveller.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace MicrophoneLevellerTest {
    // `seconds` of a 200 Hz tone at an RMS of `level`, said to hold speech as likely as `speech`.
    // Returns the RMS of its last frame, and keeps the largest step between two samples in `jump`.
    inline float Run(Framework::Voice::MicrophoneLeveller &leveller, float level, double seconds, float speech = 1.0f, int *jump = nullptr) {
        std::array<int16_t, Framework::Voice::kFrameSamples> frame {};
        double sum = 0.0;
        int last   = 0;
        for (int at = 0; at < static_cast<int>(seconds * 50.0); at++) {
            for (size_t i = 0; i < frame.size(); i++) {
                frame[i] = static_cast<int16_t>(std::clamp(level * 1.41421356 * 32767.0 * std::sin(2.0 * 3.14159265358979 * 200.0 * static_cast<double>(i) / Framework::Voice::kSampleRate), -32768.0, 32767.0));
            }
            leveller.Process(frame.data(), level, speech);
            sum = 0.0;
            for (const int16_t sample : frame) {
                sum += (sample / 32768.0) * (sample / 32768.0);
                if (jump != nullptr) {
                    *jump = std::max(*jump, std::abs(sample - last));
                }
                last = sample;
            }
        }
        return static_cast<float>(std::sqrt(sum / static_cast<double>(frame.size())));
    }
} // namespace MicrophoneLevellerTest

MODULE(microphone_leveller, {
    using Leveller = Framework::Voice::MicrophoneLeveller;

    IT("brings a quiet and a loud microphone to about the same level", {
        Leveller quiet;
        Leveller loud;
        const float fromQuiet = MicrophoneLevellerTest::Run(quiet, 0.03f, 20.0);
        const float fromLoud  = MicrophoneLevellerTest::Run(loud, 0.18f, 20.0);
        GREATER(fromQuiet, Leveller::kTargetLevel * 0.9f);
        LESSER(fromQuiet, Leveller::kTargetLevel * 1.1f);
        GREATER(fromLoud, Leveller::kTargetLevel * 0.9f);
        LESSER(fromLoud, Leveller::kTargetLevel * 1.1f);
    });

    IT("turns nothing further than its limits, and never past what a sample holds", {
        Leveller faint;
        const float fromFaint = MicrophoneLevellerTest::Run(faint, 0.002f, 60.0);
        LESSEREQ(faint.GetGain(), Leveller::kMaxGain);
        LESSER(fromFaint, 0.002f * Leveller::kMaxGain * 1.05f);
        // At its loudest, somebody shouts: bent under the ceiling, not wrapped round it.
        int jump = 0;
        MicrophoneLevellerTest::Run(faint, 0.7f, 0.1, 1.0f, &jump);
        LESSER(jump, 8000);

        Leveller shouting;
        MicrophoneLevellerTest::Run(shouting, 0.7f, 20.0);
        EQUALS(shouting.GetGain(), Leveller::kMinGain);
    });

    IT("learns nothing from what is not speech", {
        Leveller leveller;
        MicrophoneLevellerTest::Run(leveller, 0.005f, 60.0, 0.2f);
        EQUALS(leveller.GetGain(), 1.0f);
        MicrophoneLevellerTest::Run(leveller, 0.03f, 20.0);
        const float learnt = leveller.GetGain();
        MicrophoneLevellerTest::Run(leveller, 0.005f, 60.0, 0.2f);
        EQUALS(leveller.GetGain(), learnt);
        leveller.Reset();
        EQUALS(leveller.GetGain(), 1.0f);
    });

    IT("leaves a shout louder than the talk around it", {
        Leveller leveller;
        const float talk  = MicrophoneLevellerTest::Run(leveller, 0.05f, 20.0);
        const float shout = MicrophoneLevellerTest::Run(leveller, 0.15f, 0.3);
        GREATER(shout, talk * 1.8f);
    });
});
