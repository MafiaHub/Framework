/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "spatial_mix.h"

#include <algorithm>
#include <cmath>

namespace Framework::Voice {
    void SpatialMix::Publish(const ListenerTransform &listener, const SpeakerPlacement *speakers, size_t count) {
        World &back   = _world[_writeSlot];
        back.listener = listener;
        back.speakers.assign(speakers, speakers + count);
        std::sort(back.speakers.begin(), back.speakers.end(), [](const SpeakerPlacement &a, const SpeakerPlacement &b) {
            return a.speaker < b.speaker;
        });

        _publishedSlot.store(_writeSlot, std::memory_order_release);

        // The three indices sum to 3, so the one no reader can hold falls out arithmetically.
        const uint32_t next = 3 - _writeSlot - _previousSlot;
        _previousSlot       = _writeSlot;
        _writeSlot          = next;
    }

    void SpatialMix::SetMasterVolume(float volume) {
        // std::clamp passes NaN through; keep the last good volume rather than silence the mix.
        if (!std::isfinite(volume)) {
            return;
        }

        _masterVolume.store(std::clamp(volume, 0.0f, 4.0f), std::memory_order_relaxed);
    }

    void SpatialMix::SetFullVolumeFraction(float fraction) {
        // Dropped rather than clamped: the last good value is a better answer for a settings UI
        // that reads it back than a curve that silences everyone.
        if (!std::isfinite(fraction)) {
            return;
        }

        _fullVolumeFraction.store(std::clamp(fraction, 0.0001f, 1.0f), std::memory_order_relaxed);
    }

    void SpatialMix::Render(VoiceStreams &streams, float *stereoOut, uint32_t frameCount, int64_t nowMs) {
        const World &world = _world[_publishedSlot.load(std::memory_order_acquire)];

        // Read once per block so every speaker in it is mixed against the same curve.
        const float fullVolumeFraction = _fullVolumeFraction.load(std::memory_order_relaxed);
        bool mixedAnything             = false;

        streams.Render(frameCount, nowMs, [&](uint64_t speaker, const int16_t *pcm, uint32_t count, uint32_t offset) {
            const auto it = std::lower_bound(world.speakers.begin(), world.speakers.end(), speaker, [](const SpeakerPlacement &placement, uint64_t id) {
                return placement.speaker < id;
            });
            if (it == world.speakers.end() || it->speaker != speaker) {
                return;
            }

            const SpeakerGain gain = ComputeGain(world.listener, it->position, it->range, fullVolumeFraction);
            if (gain.left > 0.0f || gain.right > 0.0f) {
                MixFrameInto(stereoOut + static_cast<size_t>(offset) * 2, pcm, count, gain);
                mixedAnything = true;
            }
        });

        if (mixedAnything) {
            LimitStereoBuffer(stereoOut, frameCount, _masterVolume.load(std::memory_order_relaxed));
        }
    }
} // namespace Framework::Voice
