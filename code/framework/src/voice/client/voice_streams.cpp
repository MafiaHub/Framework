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
#include <thread>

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

    template <typename Keep>
    std::vector<uint64_t> VoiceStreams::Retire(std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> &candidates, Keep &&keep) {
        // Marked under each speaker's own lock, where a Push that already holds the entry is
        // either done (and `keep` sees its packet) or will find it removed and start a new one.
        struct Marked {
            uint64_t speaker;
            std::shared_ptr<Entry> entry;
            SpeakerStream::Counters counters;
        };
        std::vector<Marked> marked;
        for (auto &[speaker, entry] : candidates) {
            const std::lock_guard entryLock(entry->mutex);
            if (entry->removed || keep(*entry)) {
                continue;
            }
            entry->removed = true;
            // Frozen from here: a removed entry is neither pushed to nor rendered.
            marked.push_back({speaker, entry, entry->stream.GetCounters()});
        }

        std::vector<uint64_t> retired;
        std::vector<std::shared_ptr<Entry>> gone;
        {
            const std::lock_guard lock(_mutex);
            for (Marked &m : marked) {
                const auto it = _speakers.find(m.speaker);
                // Gone already means Clear or Stop took it, and dropped the counters with it.
                if (it == _speakers.end() || it->second != m.entry) {
                    continue;
                }
                _speakers.erase(it);
                Add(_retired, m.counters);
                retired.push_back(m.speaker);
            }
            gone.swap(_graveyard);
        }

        // Destroy retired entries and their Opus decoders outside every lock.
        marked.clear();
        candidates.clear();
        gone.clear();
        return retired;
    }

    void VoiceStreams::DropAll(bool stop) {
        std::vector<std::shared_ptr<Entry>> gone;
        {
            const std::lock_guard lock(_mutex);
            if (stop) {
                _stopped = true;
            }
            gone.reserve(_speakers.size() + _graveyard.size());
            for (auto &[speaker, entry] : _speakers) {
                gone.push_back(std::move(entry));
            }
            for (auto &entry : _graveyard) {
                gone.push_back(std::move(entry));
            }
            _speakers.clear();
            _graveyard.clear();
            _retired = {};
            _generation++;
        }

        for (const std::shared_ptr<Entry> &entry : gone) {
            const std::lock_guard entryLock(entry->mutex);
            entry->removed = true;
        }
        gone.clear();
    }

    void VoiceStreams::ReleaseRenderScratch() {
        // Decided under _mutex, where retirement erases: an entry still in the map is dropped
        // here and freed by whoever retires it later, off this thread. One already out of the
        // map may be held last by this list, so it goes to the graveyard; a reference count
        // could fall to this list between the look and the release.
        const std::lock_guard lock(_mutex);
        for (auto &[speaker, entry] : _renderScratch) {
            const auto it = _speakers.find(speaker);
            if (it == _speakers.end() || it->second != entry) {
                _graveyard.push_back(std::move(entry));
            }
        }
        _renderScratch.clear();
    }

    void VoiceStreams::TakeGraveyard(std::vector<std::shared_ptr<Entry>> &into) {
        const std::lock_guard lock(_mutex);
        into.swap(_graveyard);
    }

    void VoiceStreams::Push(uint64_t speaker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs) {
        if (speaker == 0 || payload == nullptr || length == 0 || length > kMaxFramePayloadBytes) {
            return;
        }

        // The session the packet came in: a retry after a Clear or Stop would carry it into the next.
        bool firstTry       = true;
        uint64_t generation = 0;
        for (;;) {
            std::shared_ptr<Entry> discard;
            std::shared_ptr<Entry> entry;
            {
                std::unique_lock lock(_mutex);
                if (_stopped) {
                    return;
                }
                if (firstTry) {
                    generation = _generation;
                    firstTry   = false;
                }
                else if (_generation != generation) {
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
                    // A Clear, or a Stop and Start, while it was seeded: the packet belongs to the
                    // session that ended, and seeding it again would carry it into the next.
                    if (_stopped || _generation != generation) {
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
                // Retired but not yet out of the map: let the retirement finish, then start anew.
                std::this_thread::yield();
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

    int64_t VoiceStreams::LastAudioMs(uint64_t speaker) const {
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        return it != _speakers.end() ? it->second->lastAudioMs.load(std::memory_order_acquire) : 0;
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
        // Chosen by the mirrored timestamp, then checked again under each speaker's lock: a
        // packet pushed in between keeps its speaker.
        const auto silent = [&](int64_t lastPacketMs) {
            return (nowMs - lastPacketMs) > static_cast<int64_t>(kSpeakerSilenceTimeoutMs);
        };
        std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> candidates;
        {
            const std::lock_guard lock(_mutex);
            for (const auto &[speaker, entry] : _speakers) {
                if (silent(entry->lastPacketMs.load(std::memory_order_acquire))) {
                    candidates.emplace_back(speaker, entry);
                }
            }
        }
        const std::vector<uint64_t> retired = Retire(candidates, [&](const Entry &entry) {
            return !silent(entry.stream.LastPacketMs());
        });
        released.insert(released.end(), retired.begin(), retired.end());
    }

    void VoiceStreams::Remove(uint64_t speaker) {
        std::vector<std::pair<uint64_t, std::shared_ptr<Entry>>> candidates;
        {
            const std::lock_guard lock(_mutex);
            const auto it = _speakers.find(speaker);
            if (it != _speakers.end()) {
                candidates.emplace_back(speaker, it->second);
            }
        }
        (void)Retire(candidates, [](const Entry &) {
            return false;
        });
    }

    void VoiceStreams::Clear() {
        DropAll(false);
    }

    void VoiceStreams::Stop() {
        DropAll(true);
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

        // An entry listed here was not yet folded into the `_retired` copied with it: retirement
        // erases and folds in one step under _mutex. A removed one still counts, its counters frozen.
        for (const std::shared_ptr<Entry> &entry : entries) {
            const std::lock_guard entryLock(entry->mutex);
            Add(totals, entry->stream.GetCounters());
        }
        return totals;
    }
} // namespace Framework::Voice
