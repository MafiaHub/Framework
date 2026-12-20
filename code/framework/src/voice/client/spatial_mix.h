/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "mixer.h"
#include "voice_streams.h"
#include "voice_world.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace Framework::Voice {
    // Every speaker's audio, placed around the listener and summed into one stereo block: what the
    // built-in output plays. Publish is the game thread's, Render the device thread's; they meet
    // only through the world snapshot and the atomics.
    class SpatialMix final {
      public:
        // Where the listener is and where each speaker stands, replaced as one flip: published
        // separately, a new orientation could be panned against a stale position.
        void Publish(const ListenerTransform &listener, const SpeakerPlacement *speakers, size_t count);

        // Adds `frameCount` stereo frames of everyone in `streams` to `stereoOut`. A speaker with
        // no published position, or out of their range, is played out but not heard: their audio
        // must not pile up and burst out the moment they come back into earshot.
        void Render(VoiceStreams &streams, float *stereoOut, uint32_t frameCount, int64_t nowMs);

        // Applied after mixing, before limiting. Clamped to [0, 4].
        void SetMasterVolume(float volume);
        float GetMasterVolume() const {
            return _masterVolume.load(std::memory_order_relaxed);
        }

        // Full-volume radius as a fraction of range. Clamped to (0, 1].
        void SetFullVolumeFraction(float fraction);
        float GetFullVolumeFraction() const {
            return _fullVolumeFraction.load(std::memory_order_relaxed);
        }

      private:
        struct World {
            ListenerTransform listener;
            // Sorted by speaker.
            std::vector<SpeakerPlacement> speakers;
        };

        // Triple buffered: with two, the writer's next target is the buffer a reader picked
        // up one callback ago. _writeSlot and _previousSlot are the game thread's only.
        std::array<World, 3> _world {};
        std::atomic<uint32_t> _publishedSlot {0};
        uint32_t _writeSlot    = 1;
        uint32_t _previousSlot = 0;

        std::atomic<float> _masterVolume {1.0f};
        std::atomic<float> _fullVolumeFraction {kDefaultFullVolumeFraction};
    };
} // namespace Framework::Voice
