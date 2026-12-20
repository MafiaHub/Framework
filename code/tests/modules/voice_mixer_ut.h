/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/client/mixer.h"

#include <cmath>
#include <limits>

namespace {
    // glm's basis: -Z forward, +Y up, so +X is the right ear.
    Framework::Voice::ListenerTransform OriginListener() {
        Framework::Voice::ListenerTransform t;
        t.position = glm::vec3(0.0f, 0.0f, 0.0f);
        t.forward  = glm::vec3(0.0f, 0.0f, -1.0f);
        t.up       = glm::vec3(0.0f, 1.0f, 0.0f);
        return t;
    }

    // What a Z-up game (Mafia 2) publishes: facing +Y, head towards +Z, so +X is again right.
    Framework::Voice::ListenerTransform ZUpListener() {
        Framework::Voice::ListenerTransform t;
        t.position = glm::vec3(0.0f, 0.0f, 0.0f);
        t.forward  = glm::vec3(0.0f, 1.0f, 0.0f);
        t.up       = glm::vec3(0.0f, 0.0f, 1.0f);
        return t;
    }

    bool NearlyEqual(float a, float b) {
        return std::fabs(a - b) < 0.02f;
    }
} // namespace

MODULE(voice_mixer, {
    IT("plays a co-located speaker at equal, unattenuated volume in both ears", {
        // Constant-power panning puts a centred speaker at cos(45 degrees) per ear, which is
        // ~0.707 and not 1.0 — that is what keeps loudness flat as a speaker pans across.
        const auto gain = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(NearlyEqual(gain.left, 0.707f), true);
        EQUALS(NearlyEqual(gain.right, 0.707f), true);
    });

    IT("falls back to the default rolloff on a non-finite full-volume fraction", {
        // A NaN would survive the clamp and reach both gains, where the mixer's `> 0.0f` audibility
        // check reads as inaudible: the speaker's audio is consumed and never mixed.
        const auto expected = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, 5.0f), 25.0f);
        const auto gain     = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, 5.0f), 25.0f, std::numeric_limits<float>::quiet_NaN());
        EQUALS(NearlyEqual(gain.left, expected.left), true);
        EQUALS(NearlyEqual(gain.right, expected.right), true);
        EQUALS(gain.left > 0.0f, true);
    });

    IT("silences a speaker beyond the range", {
        const auto gain = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, 100.0f), 25.0f);
        EQUALS(gain.left, 0.0f);
        EQUALS(gain.right, 0.0f);
    });

    IT("attenuates with distance", {
        // Not `near`/`far`: both are legacy macros from windows.h, so those names
        // expand to nothing under MSVC and the declarations stop parsing.
        const auto nearGain = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, 5.0f), 25.0f);
        const auto farGain  = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, 20.0f), 25.0f);
        EQUALS(nearGain.left > farGain.left, true);
    });

    IT("keeps a conversation at arm's length loud with a short range, by default", {
        // A 7m range is what a role-play server sets (pma-voice's). With full volume kept to a
        // twenty-fifth of the range, a speaker 1m away played at -12dB and one across a table
        // at -25dB: quiet syllables fell under the room, and words went missing.
        const auto loudness = [](float distance) {
            const auto gain = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, -distance), 7.0f);
            return std::sqrt(gain.left * gain.left + gain.right * gain.right);
        };

        GREATEREQ(loudness(1.0f), 0.8f);  // within 2dB of full
        GREATEREQ(loudness(3.0f), 0.3f);  // about -10dB
        GREATEREQ(loudness(5.0f), 0.08f); // still there
        LESSER(loudness(6.5f), loudness(5.0f));
        EQUALS(loudness(7.1f), 0.0f);
    });

    IT("pans a speaker on the right louder in the right ear", {
        const auto gain = ComputeGain(OriginListener(), glm::vec3(5.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(gain.right > gain.left, true);
    });

    IT("pans a speaker on the left louder in the left ear", {
        const auto gain = ComputeGain(OriginListener(), glm::vec3(-5.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(gain.left > gain.right, true);
    });

    IT("keeps a speaker dead ahead centred", {
        const auto gain = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, -5.0f), 25.0f);
        EQUALS(NearlyEqual(gain.left, gain.right), true);
    });

    IT("pans a Z-up listener on the same side as the speaker", {
        // Regression: cross(up, forward) mirrored both of these.
        const auto rightSide = ComputeGain(ZUpListener(), glm::vec3(5.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(rightSide.right > rightSide.left, true);

        const auto leftSide = ComputeGain(ZUpListener(), glm::vec3(-5.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(leftSide.left > leftSide.right, true);
    });

    IT("keeps a Z-up listener's speaker dead ahead centred", {
        const auto gain = ComputeGain(ZUpListener(), glm::vec3(0.0f, 5.0f, 0.0f), 25.0f);
        EQUALS(NearlyEqual(gain.left, gain.right), true);
    });

    IT("prefers an explicitly published right axis over the derived one", {
        // How a left-handed game mirrors the pan without tilting the frame.
        auto listener  = OriginListener();
        listener.right = glm::vec3(-1.0f, 0.0f, 0.0f);

        const auto gain = ComputeGain(listener, glm::vec3(5.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(gain.left > gain.right, true);
    });

    IT("falls back to the derived axis when the published right is degenerate", {
        auto listener  = OriginListener();
        listener.right = glm::vec3(0.0f, 0.0f, 0.0f);

        const auto gain = ComputeGain(listener, glm::vec3(5.0f, 0.0f, 0.0f), 25.0f);
        EQUALS(gain.right > gain.left, true);
    });

    IT("accumulates a frame into the stereo output", {
        float out[4]         = {0.0f, 0.0f, 0.0f, 0.0f};
        const int16_t in[2]  = {16384, -16384};
        const Framework::Voice::SpeakerGain g  = {1.0f, 0.5f};

        MixFrameInto(out, in, 2, g);

        EQUALS(NearlyEqual(out[0], 0.5f), true);   // sample 0, left
        EQUALS(NearlyEqual(out[1], 0.25f), true);  // sample 0, right
        EQUALS(NearlyEqual(out[2], -0.5f), true);  // sample 1, left
        EQUALS(NearlyEqual(out[3], -0.25f), true); // sample 1, right
    });

    IT("sums two speakers rather than replacing", {
        float out[2]        = {0.0f, 0.0f};
        const int16_t in[1] = {16384};
        const Framework::Voice::SpeakerGain g = {1.0f, 1.0f};

        MixFrameInto(out, in, 1, g);
        MixFrameInto(out, in, 1, g);

        EQUALS(NearlyEqual(out[0], 1.0f), true);
    });

    IT("leaves normal levels untouched through the limiter", {
        float out[2] = {0.5f, -0.5f};

        Framework::Voice::LimitStereoBuffer(out, 1, 1.0f);

        EQUALS(NearlyEqual(out[0], 0.5f), true);
        EQUALS(NearlyEqual(out[1], -0.5f), true);
    });

    IT("keeps summed speakers inside the ceiling", {
        float out[2] = {3.5f, -3.5f};

        Framework::Voice::LimitStereoBuffer(out, 1, 1.0f);

        EQUALS(out[0] <= 1.0f, true);
        EQUALS(out[1] >= -1.0f, true);
        // Still loud, not collapsed towards the knee.
        EQUALS(out[0] > 0.75f, true);
    });

    IT("treats a non-finite master volume as unity rather than writing NaN to the device", {
        // The soft limiter cannot bend NaN towards the ceiling -- every comparison inside it is
        // false -- so an unguarded NaN volume reaches the audio device unclamped.
        float out[2] = {0.5f, -0.5f};

        Framework::Voice::LimitStereoBuffer(out, 1, std::numeric_limits<float>::quiet_NaN());

        EQUALS(std::isfinite(out[0]), true);
        EQUALS(std::isfinite(out[1]), true);
        EQUALS(NearlyEqual(out[0], 0.5f), true);
    });

    IT("never exceeds the ceiling for any input, including the absurd", {
        float out[8] = {0.9f, 1.0f, 2.0f, 25.0f, 1000.0f, -1000.0f, -7.5f, -1.2f};

        Framework::Voice::LimitStereoBuffer(out, 4, 4.0f); // maximum master volume

        for (int i = 0; i < 8; i++) {
            EQUALS(out[i] <= 1.0f, true);
            EQUALS(out[i] >= -1.0f, true);
        }
    });

    IT("stays monotonic across the knee so loudness still tracks input", {
        float quiet[2] = {0.70f, 0.0f};
        float knee[2]  = {0.80f, 0.0f};
        float loud[2]  = {1.60f, 0.0f};

        Framework::Voice::LimitStereoBuffer(quiet, 1, 1.0f);
        Framework::Voice::LimitStereoBuffer(knee, 1, 1.0f);
        Framework::Voice::LimitStereoBuffer(loud, 1, 1.0f);

        EQUALS(knee[0] > quiet[0], true);
        EQUALS(loud[0] > knee[0], true);
    });

    IT("applies master volume before limiting", {
        float half[2] = {0.5f, 0.0f};
        float muted[2] = {0.5f, 0.0f};

        Framework::Voice::LimitStereoBuffer(half, 1, 0.5f);
        Framework::Voice::LimitStereoBuffer(muted, 1, 0.0f);

        EQUALS(NearlyEqual(half[0], 0.25f), true);
        EQUALS(NearlyEqual(muted[0], 0.0f), true);
    });
});
