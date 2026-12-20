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

    void VoiceStreams::Push(uint64_t speaker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs) {
        if (speaker == 0 || payload == nullptr || length == 0 || length > kMaxFramePayloadBytes) {
            return;
        }

        std::unique_lock lock(_mutex);
        if (_stopped) {
            return;
        }

        auto it = _speakers.find(speaker);
        if (it == _speakers.end()) {
            // A pause marker from someone we are not hearing has nothing to end.
            if (length <= kPauseMarkerBytes) {
                return;
            }

            // A decoder and a jitter buffer are made with the lock released: the device thread
            // must not wait behind their allocation. Only this thread adds speakers, so nobody
            // can have added this one meanwhile; the session may have closed.
            lock.unlock();
            std::unique_ptr<Entry> entry = std::make_unique<Entry>();
            lock.lock();
            if (_stopped) {
                lock.unlock();
                return;
            }
            it = _speakers.try_emplace(speaker, std::move(entry)).first;
        }

        it->second->stream.Push(sequence, payload, length, nowMs);
    }

    bool VoiceStreams::HasSpoken(uint64_t speaker, int64_t nowMs, int64_t holdMs) const {
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        if (it == _speakers.end()) {
            return false;
        }

        // A burst can hand over more audio than the hold covers: they are talking for as long as
        // any of it is still to be played.
        const int64_t last = it->second->stream.LastAudioMs();
        return last != 0 && ((nowMs - last) < holdMs || it->second->stream.BufferedFrames() > 0);
    }

    float VoiceStreams::Level(uint64_t speaker) const {
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        return it != _speakers.end() ? it->second->level : 0.0f;
    }

    void VoiceStreams::Snapshot(std::vector<Heard> &heard) const {
        heard.clear();
        const std::lock_guard lock(_mutex);
        for (const auto &[speaker, entry] : _speakers) {
            heard.push_back({speaker, entry->level});
        }
    }

    void VoiceStreams::ReleaseSilent(int64_t nowMs, std::vector<uint64_t> &released) {
        // Taken out under the lock and destroyed after it, like every stream that goes: freeing
        // a decoder is not something the device thread should wait behind.
        std::vector<std::unique_ptr<Entry>> gone;
        const std::lock_guard lock(_mutex);
        for (auto it = _speakers.begin(); it != _speakers.end();) {
            if ((nowMs - it->second->stream.LastPacketMs()) <= static_cast<int64_t>(kSpeakerSilenceTimeoutMs)) {
                ++it;
                continue;
            }

            released.push_back(it->first);
            Add(_retired, it->second->stream.GetCounters());
            gone.push_back(std::move(it->second));
            it = _speakers.erase(it);
        }
    }

    void VoiceStreams::Remove(uint64_t speaker) {
        std::unique_ptr<Entry> gone;
        const std::lock_guard lock(_mutex);
        const auto it = _speakers.find(speaker);
        if (it != _speakers.end()) {
            Add(_retired, it->second->stream.GetCounters());
            gone = std::move(it->second);
            _speakers.erase(it);
        }
    }

    void VoiceStreams::Clear() {
        std::unordered_map<uint64_t, std::unique_ptr<Entry>> gone;
        const std::lock_guard lock(_mutex);
        gone.swap(_speakers);
        _retired = {};
    }

    void VoiceStreams::Stop() {
        std::unordered_map<uint64_t, std::unique_ptr<Entry>> gone;
        const std::lock_guard lock(_mutex);
        _stopped = true;
        gone.swap(_speakers);
        _retired = {};
    }

    void VoiceStreams::Start() {
        const std::lock_guard lock(_mutex);
        _stopped = false;
    }

    void VoiceStreams::DropBacklog(uint32_t keepFrames, int64_t nowMs) {
        std::array<int16_t, kFrameSamples> dropped {};
        const std::lock_guard lock(_mutex);
        for (auto &[speaker, entry] : _speakers) {
            const uint32_t waiting = entry->stream.BufferedFrames();
            // Played out to nobody rather than cut out, so the decoder hears every frame and
            // the next one played follows from the last.
            for (uint32_t i = keepFrames; i < waiting; i++) {
                entry->stream.Pull(dropped.data(), nowMs);
            }
        }
    }

    bool VoiceStreams::Has(uint64_t speaker) const {
        const std::lock_guard lock(_mutex);
        return _speakers.find(speaker) != _speakers.end();
    }

    void VoiceStreams::Realign() {
        const std::lock_guard lock(_mutex);
        for (auto &[speaker, entry] : _speakers) {
            entry->left = 0;
        }
    }

    size_t VoiceStreams::Count() const {
        const std::lock_guard lock(_mutex);
        return _speakers.size();
    }

    SpeakerStream::Counters VoiceStreams::Totals() const {
        const std::lock_guard lock(_mutex);
        SpeakerStream::Counters totals = _retired;
        for (const auto &[speaker, entry] : _speakers) {
            Add(totals, entry->stream.GetCounters());
        }
        return totals;
    }
} // namespace Framework::Voice
