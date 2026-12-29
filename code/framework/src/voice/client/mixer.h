/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice_world.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace Framework::Voice {
    // Per-ear linear gain for one speaker, in [0, 1].
    struct SpeakerGain {
        float left  = 0.0f;
        float right = 0.0f;
    };

    // Fraction of `range` within which a speaker is at full volume. A fraction rather than an
    // absolute distance so the curve is scale invariant: a centimetre-scale game passes a
    // proportionally larger range and gets the same rolloff in physical terms.
    //
    // A twenty-fifth is sized for a range of 25m and up: full volume within a metre or two. A
    // project with a short range sets its own (VoiceClient::SetFullVolumeFraction): at 7m this
    // puts full volume inside 28cm and a speaker 3m away at -25dB, where a quarter gives -10dB.
    constexpr float kDefaultFullVolumeFraction = 1.0f / 25.0f;

    // Distance attenuation and constant-power stereo pan for one speaker relative to the
    // listener. Returns silence beyond `range`. Pure: no state, safe on the audio thread.
    SpeakerGain ComputeGain(const ListenerTransform &listener, const glm::vec3 &speakerPos, float range, float fullVolumeFraction = kDefaultFullVolumeFraction);

    // Accumulates `samples` mono int16 samples into an interleaved stereo float buffer,
    // applying `gain`. Adds rather than assigns so several speakers can be layered.
    // `stereoOut` must hold at least samples * 2 floats.
    void MixFrameInto(float *stereoOut, const int16_t *monoIn, uint32_t samples, SpeakerGain gain);

    // What a fully occluded speaker sounds like, somebody talking in the next room: the consonants
    // go, the voice stays. Between nothing and this, the cutoff moves by octaves and the level by
    // decibels, so that half the occlusion sounds like half of it.
    constexpr float kOcclusionCutoffHz = 500.0f;
    constexpr float kOcclusionGain     = 0.25f; // -12dB, on top of what the cutoff takes

    // How long a voice takes from clear to fully occluded. A door that shuts is one step for
    // whoever measures it, and a step in a filter clicks.
    constexpr uint32_t kOcclusionRampSamples = kSampleRate / 10;

    // One speaker's low-pass, carried from one stretch of their audio to the next.
    struct OcclusionFilter {
        // The occlusion being played, on its way to the one asked for.
        float occlusion = 0.0f;
        // Two one-pole stages, which stay stable however fast the cutoff moves.
        float low[2] = {0.0f, 0.0f};
    };

    // MixFrameInto through `filter`, moving it towards `occlusion` (0 to 1). With neither any
    // occlusion left to play nor any asked for, it is MixFrameInto to the bit.
    void MixOccludedFrameInto(float *stereoOut, const int16_t *monoIn, uint32_t samples, SpeakerGain gain, float occlusion, OcclusionFilter &filter);

    // Applies `volume` and bends the result into [-1, 1]. The counterpart to MixFrameInto's
    // deliberate lack of clamping, which cannot know how many speakers will sum. Transparent
    // at normal levels rather than slicing peaks flat the way a hard clamp does.
    // `stereoOut` holds samples * 2 floats. Pure: no state, safe on the audio thread.
    void LimitStereoBuffer(float *stereoOut, uint32_t samples, float volume);
} // namespace Framework::Voice
