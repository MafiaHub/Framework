/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_streams.h"

#include <array>
#include <cmath>

namespace Framework::Voice {
    namespace {
        void Add(SpeakerStream::Counters &to, const SpeakerStream::Counters &from) {
            to.decoded += from.decoded;
            to.recovered += from.recovered;
            to.concealed += from.concealed;
            to.late += from.late;
        }
    } // namespace

    float VoiceStreams::FrameLevel(const int16_t *mono) {
        double sum = 0.0;
        for (uint32_t i = 0; i < kFrameSamples; i++) {
            const double s = static_cast<double>(mono[i]) / 32768.0;
            sum += s * s;
        }

        return std::min(1.0f, static_cast<float>(std::sqrt(sum / kFrameSamples)));
    }

    void VoiceStreams::SyncAtomics(Entry &entry) {
        entry.lastPacketMs.store(entry.stream.LastPacketMs(), std::memory_order_release);
        entry.lastAudioMs.store(entry.stream.LastAudioMs(), std::memory_order_release);
        entry.bufferedFrames.store(entry.stream.BufferedFrames(), std::memory_order_release);
    }

    void VoiceStreams::RetireEntries(std::vector<std::shared_ptr<Entry>> &gone, bool foldCounters, uint64_t generation) {
        if (gone.empty()) {
            return;
        }

        SpeakerStream::Counters batch {};
        for (const std::shared_ptr<Entry> &entry : gone) {
            const std::lock_guard entryLock(entry->mutex);
            if (entry->removed) {
                continue;
            }
            entry->removed = true;
            if (foldCounters) {
                Add(batch, entry->stream.GetCounters());
            }
        }

        if (foldCounters) {
            const std::lock_guard lock(_mutex);
            if (_generation == generation) {
                Add(_retired, batch);
            }
        }

        // Destroy retired entries and their Opus decoders outside every lock.
        gone.clear();
    }

    void VoiceStreams::Push(uint64_t speaker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs) {
        if (speaker == 0 || payload == nullptr || length == 0 || length > kMaxFramePayloadBytes) {
            return;
        }

        for (;;) {
            std::shared_ptr<Entry> discard;
            std::shared_ptr<Entry> entry;
            {
                std::unique_lock lock(_mutex);
                if (_stopped) {
                    return;
                }

                const auto it = _speakers.find(speaker);
                if (it != _speakers.end()) {
                    entry = it->second;
                }
                else {
                    // A pause marker from someone we are not hearing has nothing to end.
                    if (length <= kPauseMarkerBytes) {
                        return;
                    }

                    // A decoder and a jitter buffer are made and seeded with the lock released:
                    // neither the device thread nor main-thread queries wait behind allocation,
                    // and the map never exposes an entry with lastPacketMs == 0.
                    lock.unlock();
                    auto fresh = std::make_shared<Entry>();
                    fresh->stream.Push(sequence, payload, length, nowMs);
                    SyncAtomics(*fresh);

                    lock.lock();
                    if (_stopped) {
                        discard = std::move(fresh);
                        return;
                    }
                    auto [insertedIt, inserted] = _speakers.try_emplace(speaker, std::move(fresh));
                    if (inserted) {
                        return;
                    }
                    entry   = insertedIt->second;
                    discard = std::move(fresh);
                }
            }

            const std::lock_guard entryLock(entry->mutex);
            if (entry->removed) {
                continue;
            }
            entry->stream.Push(sequence, payload, length, nowMs);
            SyncAtomics(*entry);
            return;
        }
    }

    bool VoiceStreams::HasSpoken(uint64_t speaker, int64_t nowMs, int64_t holdMs) const {
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        if (it == _speakers.end()) {
            return false;
        }

        // A burst can hand over more audio than the hold covers: they are talking for as long as
        // any of it is still to be played.
        const int64_t last = it->second->lastAudioMs.load(std::memory_order_acquire);
        return last != 0 && ((nowMs - last) < holdMs || it->second->bufferedFrames.load(std::memory_order_acquire) > 0);
    }

    float VoiceStreams::Level(uint64_t speaker) const {
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        return it != _speakers.end() ? it->second->level.load(std::memory_order_relaxed) : 0.0f;
    }

    void VoiceStreams::Snapshot(std::vector<Heard> &heard) const {
        heard.clear();
        const std::lock_guard lock(_mutex);
        heard.reserve(_speakers.size());
        for (const auto &[speaker, entry] : _speakers) {
            heard.push_back({speaker, entry->level.load(std::memory_order_relaxed)});
        }
    }

    void VoiceStreams::ReleaseSilent(int64_t nowMs, std::vector<uint64_t> &released) {
        // Taken out under the lock and retired after it, like every stream that goes: freeing
        // a decoder is not something the device thread should wait behind.
        std::vector<std::shared_ptr<Entry>> gone;
        uint64_t generation = 0;
        {
            const std::lock_guard lock(_mutex);
            generation = _generation;
            for (auto it = _speakers.begin(); it != _speakers.end();) {
                if ((nowMs - it->second->lastPacketMs.load(std::memory_order_acquire)) <= static_cast<int64_t>(kSpeakerSilenceTimeoutMs)) {
                    ++it;
                    continue;
                }

                released.push_back(it->first);
                gone.push_back(std::move(it->second));
                it = _speakers.erase(it);
            }
        }
        RetireEntries(gone, true, generation);
    }

    void VoiceStreams::Remove(uint64_t speaker) {
        std::vector<std::shared_ptr<Entry>> gone;
        uint64_t generation = 0;
        {
            const std::lock_guard lock(_mutex);
            generation    = _generation;
            const auto it = _speakers.find(speaker);
            if (it != _speakers.end()) {
                gone.push_back(std::move(it->second));
                _speakers.erase(it);
            }
        }
        RetireEntries(gone, true, generation);
    }

    void VoiceStreams::Clear() {
        std::vector<std::shared_ptr<Entry>> gone;
        {
            const std::lock_guard lock(_mutex);
            gone.reserve(_speakers.size());
            for (auto &[speaker, entry] : _speakers) {
                gone.push_back(std::move(entry));
            }
            _speakers.clear();
            _retired = {};
            _generation++;
        }
        RetireEntries(gone, false);
    }

    void VoiceStreams::Stop() {
        std::vector<std::shared_ptr<Entry>> gone;
        {
            const std::lock_guard lock(_mutex);
            _stopped = true;
            gone.reserve(_speakers.size());
            for (auto &[speaker, entry] : _speakers) {
                gone.push_back(std::move(entry));
            }
            _speakers.clear();
            _retired = {};
            _generation++;
        }
        RetireEntries(gone, false);
    }

    void VoiceStreams::Start() {
        const std::lock_guard lock(_mutex);
        _stopped = false;
    }

    void VoiceStreams::DropBacklog(uint32_t keepFrames, int64_t nowMs) {
        std::vector<std::shared_ptr<Entry>> entries;
        {
            const std::lock_guard lock(_mutex);
            entries.reserve(_speakers.size());
            for (const auto &[speaker, entry] : _speakers) {
                entries.push_back(entry);
            }
        }

        std::array<int16_t, kFrameSamples> dropped {};
        for (const std::shared_ptr<Entry> &entry : entries) {
            const std::lock_guard entryLock(entry->mutex);
            if (entry->removed) {
                continue;
            }
            const uint32_t waiting = entry->stream.BufferedFrames();
            // Played out to nobody rather than cut out, so the decoder hears every frame and
            // the next one played follows from the last.
            for (uint32_t i = keepFrames; i < waiting; i++) {
                entry->stream.Pull(dropped.data(), nowMs);
            }
            entry->bufferedFrames.store(entry->stream.BufferedFrames(), std::memory_order_release);
        }
    }

    bool VoiceStreams::Has(uint64_t speaker) const {
        const std::lock_guard lock(_mutex);
        return _speakers.find(speaker) != _speakers.end();
    }

    void VoiceStreams::Realign() {
        std::vector<std::shared_ptr<Entry>> entries;
        {
            const std::lock_guard lock(_mutex);
            entries.reserve(_speakers.size());
            for (const auto &[speaker, entry] : _speakers) {
                entries.push_back(entry);
            }
        }

        for (const std::shared_ptr<Entry> &entry : entries) {
            const std::lock_guard entryLock(entry->mutex);
            if (entry->removed) {
                continue;
            }
            entry->left = 0;
        }
    }

    size_t VoiceStreams::Count() const {
        const std::lock_guard lock(_mutex);
        return _speakers.size();
    }

    SpeakerStream::Counters VoiceStreams::Totals() const {
        SpeakerStream::Counters totals {};
        std::vector<std::shared_ptr<Entry>> entries;
        {
            const std::lock_guard lock(_mutex);
            totals = _retired;
            entries.reserve(_speakers.size());
            for (const auto &[speaker, entry] : _speakers) {
                entries.push_back(entry);
            }
        }

        for (const std::shared_ptr<Entry> &entry : entries) {
            const std::lock_guard entryLock(entry->mutex);
            if (entry->removed) {
                continue;
            }
            Add(totals, entry->stream.GetCounters());
        }
        return totals;
    }
} // namespace Framework::Voice
