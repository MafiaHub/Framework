/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/client/mixer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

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

    std::vector<int16_t> Tone(float hz, uint32_t samples) {
        std::vector<int16_t> out(samples);
        for (uint32_t i = 0; i < samples; i++) {
            out[i] = static_cast<int16_t>(16000.0f * std::sin(6.2831853f * hz * static_cast<float>(i) / static_cast<float>(Framework::Voice::kSampleRate)));
        }
        return out;
    }

    // How much of a tone's level is left in the left ear once `occlusion` has settled.
    float LeftOver(float hz, float occlusion) {
        const std::vector<int16_t> tone = Tone(hz, Framework::Voice::kSampleRate / 2);
        std::vector<float> out(tone.size() * 2, 0.0f);
        Framework::Voice::OcclusionFilter filter {.occlusion = occlusion};
        Framework::Voice::MixOccludedFrameInto(out.data(), tone.data(), static_cast<uint32_t>(tone.size()), {1.0f, 0.5f}, occlusion, filter);

        double in = 0.0, left = 0.0;
        for (size_t i = tone.size() / 2; i < tone.size(); i++) {
            const double sample = static_cast<double>(tone[i]) / 32768.0;
            in += sample * sample;
            left += static_cast<double>(out[i * 2]) * out[i * 2];
        }
        return static_cast<float>(std::sqrt(left / in));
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

    IT("keeps a conversation at arm's length loud with a short range, at a quarter of it", {
        // A 7m range is what a role-play server sets (pma-voice's). With full volume kept to
        // the default twenty-fifth of the range, a speaker 1m away plays at -12dB and one across
        // a table at -25dB: such a project sets a quarter.
        const auto loudness = [](float distance) {
            const auto gain = ComputeGain(OriginListener(), glm::vec3(0.0f, 0.0f, -distance), 7.0f, 0.25f);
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

    IT("plays a speaker nothing stands in front of exactly as it did without a filter", {
        const std::vector<int16_t> tone = Tone(1000.0f, 960);
        std::vector<float> plain(tone.size() * 2, 0.1f);
        std::vector<float> filtered = plain;
        Framework::Voice::OcclusionFilter filter;

        Framework::Voice::MixFrameInto(plain.data(), tone.data(), 960, {0.7f, 0.3f});
        Framework::Voice::MixOccludedFrameInto(filtered.data(), tone.data(), 960, {0.7f, 0.3f}, 0.0f, filter);
        EQUALS(plain == filtered, true);
    });

    IT("takes the consonants of an occluded speaker and leaves the voice", {
        // The pitch and first formant of speech against the band that makes it intelligible.
        const float voice     = LeftOver(250.0f, 1.0f);
        const float consonant = LeftOver(4000.0f, 1.0f);
        GREATER(voice, 0.15f);
        LESSER(voice, 0.3f);
        LESSER(consonant, voice / 20.0f);
    });

    IT("muffles more the more stands in the way", {
        float quieterThan = 1.01f;
        for (const float occlusion : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
            const float left = LeftOver(1000.0f, occlusion);
            LESSER(left, quieterThan);
            quieterThan = left;
        }
    });

    IT("fades a change of occlusion in, whatever the size of the blocks, without a click", {
        // A door shuts and opens again in the middle of a held note, both near the top of a wave:
        // at a zero crossing, a level that jumped would not show.
        const std::vector<int16_t> tone = Tone(200.0f, Framework::Voice::kSampleRate);
        const auto play                 = [&](uint32_t block) {
            std::vector<float> out(tone.size() * 2, 0.0f);
            Framework::Voice::OcclusionFilter filter;
            for (uint32_t at = 0; at < tone.size(); at += block) {
                const float occlusion = at >= 9660 && at < 28860 ? 1.0f : 0.0f;
                Framework::Voice::MixOccludedFrameInto(out.data() + static_cast<size_t>(at) * 2, tone.data() + at, std::min(block, static_cast<uint32_t>(tone.size()) - at), {1.0f, 1.0f}, occlusion, filter);
            }
            return out;
        };

        for (const uint32_t block : {1u, 480u, 960u}) {
            const std::vector<float> out = play(block);
            float jump = 0.0f, shut = 0.0f, reopened = 0.0f;
            for (size_t i = 1; i < tone.size(); i++) {
                jump = std::max(jump, std::fabs(out[i * 2] - out[(i - 1) * 2]));
                if (i >= 19200 && i < 28860) {
                    shut = std::max(shut, std::fabs(out[i * 2]));
                }
                if (i >= 38400) {
                    reopened = std::max(reopened, std::fabs(out[i * 2]));
                }
            }
            // The note itself moves 0.0128 a sample at its steepest.
            LESSER(jump, 0.0145f);
            LESSER(shut, 0.13f);
            GREATER(reopened, 0.48f);
        }
    });
});
