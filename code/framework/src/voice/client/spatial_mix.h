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

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace Framework::Voice {
    // Every speaker's audio, placed around the listener and summed into one stereo block: what the
    // built-in output plays. Publish is the game thread's, Render the device thread's; they meet
    // only through the published world, under a lock held for a swap or a copy, and the atomics.
    class SpatialMix final {
      public:
        // Where the listener is and where each speaker stands, replaced as one flip: published
        // separately, a new orientation could be panned against a stale position.
        void Publish(const ListenerTransform &listener, const SpeakerPlacement *speakers, size_t count);

        // Adds `frameCount` stereo frames of everyone in `streams` to `stereoOut`. A speaker with
        // no published position, or out of their range, is played out but not heard: their audio
        // must not pile up and burst out the moment they come back into earshot.
        void Render(VoiceStreams &streams, float *stereoOut, uint32_t frameCount, int64_t nowMs);

        // Forgets where everyone stood and what they were last heard through. Only while nothing
        // renders: what is played after a stop is then never placed or faded in from before it.
        void Reset();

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
        // Lines _filters up with the speakers of _rendering, each keeping their own.
        void CarryFilters();

        struct World {
            ListenerTransform listener;
            // Sorted by speaker.
            std::vector<SpeakerPlacement> speakers;
        };

        // Each thread works on a world of its own and they trade through _published: the game
        // thread builds _next and swaps it in, the device thread copies it out into _rendering
        // and mixes a whole block against that. Neither ever reads what the other is writing,
        // however long a block takes.
        World _next;
        World _rendering;
        // The device thread's too: the filter of everyone in _rendering, in the same order, and
        // the list the next block's is put together in.
        struct SpeakerFilter {
            uint64_t speaker = 0;
            OcclusionFilter filter;
            // Where on _played's clock the audio last put through it ended.
            uint64_t end = UINT64_MAX;
        };
        std::vector<SpeakerFilter> _filters;
        std::vector<SpeakerFilter> _nextFilters;
        uint64_t _played = 0; // samples rendered before this block
        std::mutex _publishedMutex;
        World _published;

        std::atomic<float> _masterVolume {1.0f};
        std::atomic<float> _fullVolumeFraction {kDefaultFullVolumeFraction};
    };
} // namespace Framework::Voice
