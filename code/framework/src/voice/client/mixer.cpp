/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "mixer.h"

#include <algorithm>
#include <cmath>

namespace Framework::Voice {
    namespace {
        constexpr float kInt16Scale = 1.0f / 32768.0f;

        // How far the pan is allowed to swing. A full hard pan sounds wrong on headphones
        // for a speaker only slightly off-axis, so the effect is deliberately partial.
        constexpr float kMaxPan = 0.6f;

        // Where the limiter stops being transparent; above it sums are bent towards the
        // ceiling instead of sliced off.
        constexpr float kLimiterKnee = 0.75f;

        // Unity gain and C1-continuous at the knee, asymptotic to the ceiling above it, so
        // no input can exceed 1.0 and there is no audible seam where limiting begins.
        float SoftLimit(float sample) {
            const float magnitude = std::fabs(sample);
            if (magnitude <= kLimiterKnee) {
                return sample;
            }

            const float headroom = 1.0f - kLimiterKnee;
            const float excess   = (magnitude - kLimiterKnee) / headroom;
            const float limited  = kLimiterKnee + headroom * (excess / (1.0f + excess));
            return sample < 0.0f ? -limited : limited;
        }

        // How far a one-pole low-pass moves towards its input each sample. All the way at no
        // occlusion: the filter is then the input itself, and stepping in or out of it is silent.
        float OcclusionStep(float occlusion) {
            static const float occluded = 1.0f - std::exp(-2.0f * 3.14159265358979323846f * kOcclusionCutoffHz / static_cast<float>(kSampleRate));
            return std::pow(occluded, occlusion);
        }
    } // namespace

    SpeakerGain ComputeGain(const ListenerTransform &listener, const glm::vec3 &speakerPos, float range, float fullVolumeFraction) {
        SpeakerGain gain;

        const glm::vec3 attenuationFrom = glm::dot(listener.attenuationPosition, listener.attenuationPosition) > 0.0f ? listener.attenuationPosition : listener.position;
        const float distance            = glm::length(speakerPos - attenuationFrom);

        if (range <= 0.0f || distance > range) {
            return gain; // silent
        }

        // Inverse-distance rolloff, normalised so it reaches zero exactly at `range` rather
        // than trailing off asymptotically and leaving a faint always-audible tail.
        // std::clamp returns NaN unchanged — every comparison against it is false — and a NaN
        // reaches both gains, where the caller's `> 0.0f` audibility check reads as inaudible and
        // consumes the speaker's audio without mixing it.
        const float fraction    = std::isfinite(fullVolumeFraction) ? std::clamp(fullVolumeFraction, 0.0001f, 1.0f) : kDefaultFullVolumeFraction;
        const float fullVolume  = range * fraction;
        const float clamped     = std::max(distance, fullVolume);
        const float rolloff     = fullVolume / clamped;
        const float edgeFade    = 1.0f - (distance / range);
        const float attenuation = std::clamp(rolloff * edgeFade, 0.0f, 1.0f);

        // Pan on the listener's right axis, measured from the pan origin rather than the distance
        // origin: direction should follow what the player is looking from.
        const glm::vec3 panDelta = speakerPos - listener.position;
        const float panDistance  = glm::length(panDelta);

        float pan = 0.0f;
        if (panDistance > 0.0001f) {
            glm::vec3 right = listener.right;
            if (glm::dot(right, right) <= 0.0001f) {
                right = glm::cross(listener.forward, listener.up);
            }

            const float rightLen = glm::length(right);
            if (rightLen > 0.0001f) {
                pan = glm::dot(panDelta / panDistance, right / rightLen) * kMaxPan;
            }
        }

        // Constant-power pan: gains follow a quarter-circle so total energy stays flat as a
        // speaker sweeps across, instead of dipping in the middle as linear panning does.
        // A centred speaker therefore sits at cos(45 degrees) = ~0.707 per ear, not 1.0 —
        // that is the property that keeps perceived loudness constant, so it is not
        // normalised away.
        const float angle = (pan + 1.0f) * 0.25f * 3.14159265358979323846f;

        gain.left  = std::clamp(attenuation * std::cos(angle), 0.0f, 1.0f);
        gain.right = std::clamp(attenuation * std::sin(angle), 0.0f, 1.0f);
        return gain;
    }

    void MixFrameInto(float *stereoOut, const int16_t *monoIn, uint32_t samples, SpeakerGain gain) {
        for (uint32_t i = 0; i < samples; i++) {
            const float sample = static_cast<float>(monoIn[i]) * kInt16Scale;
            stereoOut[i * 2] += sample * gain.left;
            stereoOut[i * 2 + 1] += sample * gain.right;
        }
    }

    void MixOccludedFrameInto(float *stereoOut, const int16_t *monoIn, uint32_t samples, SpeakerGain gain, float occlusion, OcclusionFilter &filter) {
        if (samples == 0) {
            return;
        }

        if (occlusion == 0.0f && filter.occlusion == 0.0f) {
            MixFrameInto(stereoOut, monoIn, samples, gain);
            return;
        }

        const float reach = static_cast<float>(samples) / static_cast<float>(kOcclusionRampSamples);
        const float from  = filter.occlusion;
        const float to    = std::clamp(occlusion, from - reach, from + reach);

        // The curves are worked out at both ends of the stretch and drawn straight between them.
        float step            = OcclusionStep(from);
        float level           = std::pow(kOcclusionGain, from);
        const float stepRise  = (OcclusionStep(to) - step) / static_cast<float>(samples);
        const float levelRise = (std::pow(kOcclusionGain, to) - level) / static_cast<float>(samples);

        for (uint32_t i = 0; i < samples; i++) {
            step += stepRise;
            level += levelRise;
            filter.low[0] += step * (static_cast<float>(monoIn[i]) * kInt16Scale - filter.low[0]);
            filter.low[1] += step * (filter.low[0] - filter.low[1]);
            stereoOut[i * 2] += filter.low[1] * level * gain.left;
            stereoOut[i * 2 + 1] += filter.low[1] * level * gain.right;
        }
        filter.occlusion = to;
    }

    void LimitStereoBuffer(float *stereoOut, uint32_t samples, float volume) {
        // SoftLimit's ceiling does not hold for NaN: its comparisons are false, so a NaN volume
        // writes NaN samples out to the device instead of being bent towards the ceiling.
        const float scale   = std::isfinite(volume) ? volume : 1.0f;
        const size_t values = static_cast<size_t>(samples) * 2;
        for (size_t i = 0; i < values; i++) {
            stereoOut[i] = SoftLimit(stereoOut[i] * scale);
        }
    }
} // namespace Framework::Voice
