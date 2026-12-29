/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/speaker_stream.h"
#include "voice/voice_config.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Framework::Voice {
    // Every speaker a client is hearing, from RakPeer's network thread to whatever plays them.
    //
    // A speaker is added on their first packet and dropped once they have been silent for
    // kSpeakerSilenceTimeoutMs. Nothing caps how many there are. The threads meet here: the
    // network thread pushes packets, one thread renders it (the device thread, or the game thread
    // for an engine sink), and the game thread asks who is talking.
    //
    // Lock order: `_mutex` guards the speaker map and retired counters, and each `Entry::mutex`
    // guards that speaker's decoder and jitter buffer. `_mutex` is never acquired while holding
    // an `Entry::mutex`, and two `Entry::mutex` locks are never held at once.
    class VoiceStreams final {
      public:
        // Network thread. A packet for `speaker`, as SpeakerStream::Push takes it.
        void Push(uint64_t speaker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs);

        // The player. The next `samples` of every speaker: `each(speaker, pcm, count, offset)` for
        // every stretch of audio, `count` samples that belong `offset` samples into the block.
        // Silence is not reported. Any block size: a device asks for what it likes, and a
        // speaker's 20ms frames are carried across calls.
        //
        // `_mutex` is held only to snapshot active speakers and released before decoding or
        // mixing; only the individual speaker's lock is held across its decode and `each`, so
        // `each` must not call back into this object nor into code that might.
        template <typename Each>
        void Render(uint32_t samples, int64_t nowMs, Each &&each) {
            // Render has two callers, the device thread and the main-thread pull when no device
            // runs, and a device switch can overlap them: the scratch list is theirs alone.
            const std::lock_guard renderLock(_renderMutex);
            struct ScratchClear {
                VoiceStreams &self;
                ~ScratchClear() {
                    self.ReleaseRenderScratch();
                }
            } clearGuard {*this};

            {
                const std::lock_guard lock(_mutex);
                _renderScratch.clear();
                _renderScratch.reserve(_speakers.size());
                for (const auto &[speaker, entry] : _speakers) {
                    _renderScratch.emplace_back(speaker, entry);
                }
            }

            for (auto &[speaker, entry] : _renderScratch) {
                const std::lock_guard entryLock(entry->mutex);
                if (entry->removed) {
                    continue;
                }

                uint32_t offset = 0;
                while (offset < samples) {
                    if (entry->left == 0) {
                        entry->audio = entry->stream.Pull(entry->frame.data(), nowMs);
                        entry->left  = kFrameSamples;
                        entry->level.store(entry->audio ? FrameLevel(entry->frame.data()) : 0.0f, std::memory_order_relaxed);
                        entry->bufferedFrames.store(entry->stream.BufferedFrames(), std::memory_order_release);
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
        // When audio of theirs last arrived, 0 if none did.
        int64_t LastAudioMs(uint64_t speaker) const;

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
            // Guards stream, frame, left, audio and removed. Never acquire _mutex while holding
            // this lock, and never hold two entry mutexes at once.
            mutable std::mutex mutex;
            SpeakerStream stream;
            // The frame being played, and how much of it is left to hand out.
            std::array<int16_t, kFrameSamples> frame {};
            uint32_t left = 0;
            bool audio    = false;
            bool removed  = false;
            // Lock-free mirrors updated under `mutex` so main-thread queries never wait on Opus.
            std::atomic<float> level {0.0f};
            std::atomic<int64_t> lastPacketMs {0};
            std::atomic<int64_t> lastAudioMs {0};
            std::atomic<uint32_t> bufferedFrames {0};
        };

        static float FrameLevel(const int16_t *mono);
        static void SyncAtomics(Entry &entry);
        // Retires `candidates` (speaker and entry): each one `keep` does not spare is marked
        // removed, taken out of the map if it is still there, and its counters folded into
        // `_retired` in the same step, so Totals sees every count exactly once. Returns the
        // speakers retired. Called with no lock held.
        template <typename Keep>
        std::vector<uint64_t> Retire(std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> &candidates, Keep &&keep);
        // Takes everything out of the map for Clear and Stop: their counters are dropped.
        void DropAll(bool stop);
        // Clears the render list; an entry no longer in the map goes to the graveyard, so no Opus
        // decoder is freed on the device thread. Called with _renderMutex held.
        void ReleaseRenderScratch();
        // Takes the graveyard, under _mutex, to be freed by the caller with no lock held.
        void TakeGraveyard(std::vector<std::shared_ptr<Entry>> &into);

        mutable std::mutex _mutex;
        bool _stopped        = false;
        uint64_t _generation = 0;
        std::unordered_map<uint64_t, std::shared_ptr<Entry>> _speakers;
        SpeakerStream::Counters _retired;
        // Entries Render held last, freed off the device thread by the next retirement.
        std::vector<std::shared_ptr<Entry>> _graveyard;
        // Held across Render, and taken by nothing else: lock order _renderMutex, _mutex, entry.
        std::mutex _renderMutex;
        // Render's scratch list, guarded by _renderMutex, so Render does not allocate in steady state.
        std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> _renderScratch;
    };
} // namespace Framework::Voice
