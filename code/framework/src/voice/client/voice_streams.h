/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "speaker_stream.h"
#include "voice/voice_config.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Framework::Voice {
    // Every speaker a client is being sent, each with their own SpeakerStream: as many as the
    // server relays, with no slots to compete for. A speaker appears with their first packet and
    // goes kSpeakerSilenceTimeoutMs after their last.
    //
    // Three threads meet here, under one lock held for no longer than a packet's copy or a
    // block's decode (a stream is made and destroyed with it released): the network thread pushes packets, whoever plays the audio renders it (the
    // device thread, or the game thread for an engine sink), and the game thread asks who is
    // talking.
    class VoiceStreams final {
      public:
        // Network thread. A packet for `speaker`, as SpeakerStream::Push takes it.
        void Push(uint64_t speaker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs);

        // The player. The next `samples` of every speaker: `each(speaker, pcm, count, offset)` for
        // every stretch of audio, `count` samples that belong `offset` samples into the block.
        // Silence is not reported. Any block size: a device asks for what it likes, and a
        // speaker's 20ms frames are carried across calls.
        //
        // `each` runs with the streams locked, for as long as every speaker's decode and its own
        // work take: it must not call back into this object, nor into code that might.
        template <typename Each>
        void Render(uint32_t samples, int64_t nowMs, Each &&each) {
            const std::lock_guard lock(_mutex);
            for (auto &[speaker, entry] : _speakers) {
                uint32_t offset = 0;
                while (offset < samples) {
                    if (entry->left == 0) {
                        entry->audio = entry->stream.Pull(entry->frame.data(), nowMs);
                        entry->left  = kFrameSamples;
                        entry->level = entry->audio ? FrameLevel(entry->frame.data()) : 0.0f;
                    }

                    const uint32_t count = (std::min)(samples - offset, entry->left);
                    if (entry->audio) {
                        each(speaker, entry->frame.data() + (kFrameSamples - entry->left), count, offset);
                    }
                    entry->left -= count;
                    offset += count;
                }
            }
        }

        // Whether audio from `speaker` arrived within `holdMs`, or is still waiting to be played.
        bool HasSpoken(uint64_t speaker, int64_t nowMs, int64_t holdMs) const;

        // Full-scale RMS of the frame `speaker` is playing, 0 in silence.
        float Level(uint64_t speaker) const;

        // Everyone being heard, for whoever draws or places them.
        struct Heard {
            uint64_t speaker = 0;
            // Full-scale RMS of the frame being played, 0 in silence.
            float level = 0.0f;
        };
        void Snapshot(std::vector<Heard> &heard) const;

        // Forgets the speakers nothing has come from for kSpeakerSilenceTimeoutMs, into `released`.
        void ReleaseSilent(int64_t nowMs, std::vector<uint64_t> &released);

        void Remove(uint64_t speaker);
        void Clear();

        // Clears, and refuses what is pushed from here on, until Start: a packet the network
        // thread was already carrying when its session closed makes no speaker in the next.
        void Stop();
        void Start();

        // Drops, from each speaker, the audio waiting beyond `keepFrames`: the oldest first, so
        // what is left is the newest. For a player that stopped for a while and must not play
        // what came due meanwhile late. A speaker with less than that waiting loses nothing.
        void DropBacklog(uint32_t keepFrames, int64_t nowMs);

        // Whether `speaker` has a stream.
        bool Has(uint64_t speaker) const;

        // Drops what is left of the frame each speaker was part-way through, so that the next
        // Render of kFrameSamples hands out whole frames. For when the player changes from a
        // device, which takes blocks of its own size, to one that takes frames.
        void Realign();
        size_t Count() const;

        // What the streams did since they were made, summed, for diagnostics and tests.
        SpeakerStream::Counters Totals() const;

      private:
        struct Entry {
            SpeakerStream stream;
            // The frame being played, and how much of it is left to hand out.
            std::array<int16_t, kFrameSamples> frame {};
            uint32_t left = 0;
            bool audio    = false;
            float level   = 0.0f;
        };

        static float FrameLevel(const int16_t *mono);

        mutable std::mutex _mutex;
        bool _stopped = false;
        std::unordered_map<uint64_t, std::unique_ptr<Entry>> _speakers;
        SpeakerStream::Counters _retired;
    };
} // namespace Framework::Voice
