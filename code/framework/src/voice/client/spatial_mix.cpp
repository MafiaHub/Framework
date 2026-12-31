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
        _next.listener = listener;
        _next.speakers.assign(speakers, speakers + count);
        std::sort(_next.speakers.begin(), _next.speakers.end(), [](const SpeakerPlacement &a, const SpeakerPlacement &b) {
            return a.speaker < b.speaker;
        });

        const std::lock_guard lock(_publishedMutex);
        std::swap(_published, _next);
    }

    void SpatialMix::SetMasterVolume(float volume) {
        // std::clamp passes NaN through; keep the last good volume rather than silence the mix.
        if (!std::isfinite(volume)) {
            return;
        }

        _masterVolume.store(std::clamp(volume, 0.0f, kMaxVolume), std::memory_order_relaxed);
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
        {
            // A copy into storage this thread keeps, which allocates only when more speakers are
            // placed than ever were.
            const std::lock_guard lock(_publishedMutex);
            _rendering.listener = _published.listener;
            _rendering.speakers.assign(_published.speakers.begin(), _published.speakers.end());
        }
        const World &world = _rendering;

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

            SpeakerGain gain = ComputeGain(world.listener, it->position, it->range, fullVolumeFraction);
            gain.left *= it->volume;
            gain.right *= it->volume;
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
