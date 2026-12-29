/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "crowd_mixer.h"

#include <mafianet/guid_util.h>
#include <mafianet/message_identifiers.h>
#include <mafianet/voice.h>
#include <utils/time.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <span>
#include <utility>

namespace Framework::Voice {
    namespace {
        // Frames one talker may have waiting for the next 20ms: far more than a client that sends in
        // bursts, and a bound on one that floods.
        constexpr uint32_t kMaxWaitingFrames = 50;

        // Behind by more than this, the clock starts again from now: what came due meanwhile is played
        // to nobody rather than sent late.
        constexpr int64_t kMaxBehindFrames = 5;

        // How far a voice's frame numbers may stray from those of the player it goes out as before they
        // are set right, in frames. Arrivals bunch, so a few frames mean nothing.
        constexpr int kMaxNumberDrift = 5;

        // Several people at once are louder than a sample can say. The peak a mix is brought down to,
        // how much of the way back up it goes per frame, and how fast it comes down, in samples (2ms).
        constexpr float kMixCeiling        = 30000.0f;
        constexpr float kGainRecovery      = 0.05f;
        constexpr uint32_t kGainFallFrames = 96;

        // What Opus spends on a mix, of 10. A microphone's encoder is left at Opus's default, which for the
        // 56 mixes of 200 people takes this thread nearly twice as long (FrameworkVoiceCrowdBench --mixer).
        constexpr int kMixComplexity = 5;

        constexpr uint8_t kPauseMarker = 0xF8; // as VoiceUplink's

        void AppendFrame(std::vector<uint8_t> &out, uint64_t voice, uint16_t sequence, const uint8_t *payload, size_t length) {
            const uint64_t origin  = MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(voice)).g;
            const uint16_t channel = 0;
            const size_t at        = out.size();
            out.resize(at + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + length);
            uint8_t *frame                                 = out.data() + at;
            frame[0]                                       = ID_RAKVOICE_RELAY_DATA;
            frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
            std::memcpy(frame + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &origin, sizeof(origin));
            std::memcpy(frame + MafiaNet::RAKVOICE_RELAY_OFFSET_CHANNEL_ID, &channel, sizeof(channel));
            std::memcpy(frame + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &sequence, sizeof(sequence));
            std::memcpy(frame + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, payload, length);
        }
    } // namespace

    CrowdMixer::Mix::Mix(uint32_t depth) {
        // One voice's mixes, the small group's and the wider one's around it, are told apart.
        uplink.SetForMix(kMixComplexity, depth % 2 != 0);
    }

    CrowdMixer::~CrowdMixer() {
        Stop();
    }

    void CrowdMixer::Start(Send send) {
        if (_thread.joinable()) {
            return;
        }
        _send    = std::move(send);
        _running = true;
        _thread  = std::thread([this] {
            Run();
        });
    }

    void CrowdMixer::Stop() {
        {
            const std::lock_guard lock(_inboxMutex);
            _running = false;
            _plan.reset();
            _arrivals.clear();
            _payloads.clear();
            _waiting.clear();
        }
        _wake.notify_all();
        if (_thread.joinable()) {
            _thread.join();
        }

        _following.reset();
        _outboxes.clear();
        _ended.clear();
        _absorbed.clear();
        _mixes.clear();
        _clocks.clear();
        _talkers.clear();
        _pool.reset();
        _groupCount  = 0;
        _talkerCount = 0;
    }

    void CrowdMixer::Push(uint64_t talker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs) {
        if (payload == nullptr || length == 0 || length > kMaxFramePayloadBytes) {
            return;
        }

        const std::lock_guard lock(_inboxMutex);
        if (!HasGroups(_plan) || ++_waiting[talker] > kMaxWaitingFrames) {
            return;
        }
        _arrivals.push_back({talker, nowMs, static_cast<uint32_t>(_payloads.size()), sequence, static_cast<uint16_t>(length)});
        _payloads.insert(_payloads.end(), payload, payload + length);
    }

    void CrowdMixer::SetPlan(std::shared_ptr<const CrowdPlan> plan) {
        {
            const std::lock_guard lock(_inboxMutex);
            _plan.swap(plan);
        }
        _wake.notify_all();
    }

    CrowdMixer::Stats CrowdMixer::GetStats() const {
        return {_groupCount.load(std::memory_order_relaxed), _talkerCount.load(std::memory_order_relaxed), _framesSent.load(std::memory_order_relaxed), _tickUs.load(std::memory_order_relaxed), _ticks.load(std::memory_order_relaxed)};
    }

    Framework::Utils::ForkJoinPool &CrowdMixer::Pool() {
        if (_pool == nullptr) {
            // Half of a small host, this thread included: a crowd of hundreds is several milliseconds of
            // one core's work per frame, more on an old one, and a frame has twenty.
            const uint32_t lanes = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
            _pool                = std::make_unique<Framework::Utils::ForkJoinPool>(_requestedWorkers >= 0 ? static_cast<uint32_t>(_requestedWorkers) : lanes - 1);
        }
        return *_pool;
    }

    void CrowdMixer::Run() {
        using Clock          = std::chrono::steady_clock;
        constexpr auto kStep = std::chrono::milliseconds(kFrameMs);
        Clock::time_point due;
        bool active = false;
        for (;;) {
            {
                std::unique_lock lock(_inboxMutex);
                if (!active) {
                    // Nobody to mix for, and the last voices have been closed.
                    _wake.wait(lock, [this] {
                        return !_running || HasGroups(_plan);
                    });
                    due = Clock::now();
                }
                else {
                    _wake.wait_until(lock, due, [this] {
                        return !_running;
                    });
                }
                if (!_running) {
                    return;
                }
            }

            const auto start = Clock::now();
            Tick(Utils::Time::GetTime(), _send);
            const auto spent = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
            const auto known = _tickUs.load(std::memory_order_relaxed);
            _tickUs.store(known == 0 ? spent : (known * 15 + spent) / 16, std::memory_order_relaxed);
            active = HasGroups(_following);

            due += kStep;
            const int64_t behind = (Clock::now() - due) / kStep;
            if (behind > kMaxBehindFrames) {
                std::array<int16_t, kFrameSamples> nobody {};
                for (auto &[guid, talker] : _talkers) {
                    const int64_t late = std::min<int64_t>(behind, talker->stream.BufferedFrames());
                    for (int64_t i = 0; i < late; i++) {
                        talker->stream.Pull(nobody.data(), Utils::Time::GetTime());
                    }
                }
                due += behind * kStep;
            }
        }
    }

    void CrowdMixer::Follow(const CrowdPlan *plan, int64_t nowMs) {
        for (auto &[key, mix] : _mixes) {
            mix->planned = false;
        }
        for (auto &[voice, clock] : _clocks) {
            clock.inPlan = false;
        }

        // What each listener got until now, to find the voices they lose.
        std::vector<std::pair<uint64_t, uint64_t>> before;
        for (const Outbox &outbox : _outboxes) {
            for (const auto &[mix, isNew] : outbox.mixes) {
                before.emplace_back(outbox.listener, mix->voice);
            }
        }
        _outboxes.clear();

        std::unordered_map<uint64_t, size_t> outboxOf;
        for (size_t i = 0; plan != nullptr && i < plan->groups.size(); i++) {
            const CrowdGroup &group = plan->groups[i];
            auto &mix               = _mixes[{group.voice, group.depth}];
            if (mix == nullptr) {
                mix = std::make_unique<Mix>(group.depth);
            }
            mix->voice   = group.voice;
            mix->planned = true;

            std::vector<std::pair<uint64_t, Talker *>> members;
            members.reserve(group.members.size());
            for (const uint64_t guid : group.members) {
                auto &talker = _talkers[guid];
                if (talker == nullptr) {
                    talker = std::make_unique<Talker>();
                }
                talker->neededMs = nowMs;
                members.emplace_back(guid, talker.get());
            }
            const auto addTo = [](std::vector<Talker *> &list) {
                return [&list](const std::pair<uint64_t, Talker *> &member) {
                    list.push_back(member.second);
                };
            };
            mix->joining.clear();
            mix->leaving.clear();
            std::vector<std::pair<uint64_t, Talker *>> changed;
            std::ranges::set_difference(members, mix->members, std::back_inserter(changed));
            std::ranges::for_each(changed, addTo(mix->joining));
            changed.clear();
            std::ranges::set_difference(mix->members, members, std::back_inserter(changed));
            std::ranges::for_each(changed, addTo(mix->leaving));
            mix->members = std::move(members);

            VoiceClock &clock = _clocks[group.voice];
            clock.planned     = plan->voices[i];
            clock.inPlan      = true;

            for (const uint64_t listener : group.listeners) {
                const auto [at, added] = outboxOf.try_emplace(listener, _outboxes.size());
                if (added) {
                    _outboxes.push_back({listener, {}});
                }
                _outboxes[at->second].mixes.emplace_back(mix.get(), !std::ranges::binary_search(mix->listeners, listener));
            }
            mix->listeners = group.listeners;
            std::ranges::sort(mix->listeners);
        }

        if (plan != nullptr) {
            for (const uint64_t guid : plan->warming) {
                auto &talker = _talkers[guid];
                if (talker == nullptr) {
                    talker = std::make_unique<Talker>();
                }
                talker->neededMs = nowMs;
            }
        }

        for (const auto &[listener, voice] : before) {
            const auto at      = outboxOf.find(listener);
            const bool kept    = at != outboxOf.end() && std::ranges::any_of(_outboxes[at->second].mixes, [voice](const auto &entry) {
                return entry.first->voice == voice;
            });
            const bool relayed = plan != nullptr && std::ranges::binary_search(plan->relayed, std::pair(listener, voice));
            if (!kept && !relayed) {
                _ended.emplace_back(listener, voice);
            }
        }

        std::erase_if(_mixes, [](const auto &entry) {
            return !entry.second->planned;
        });
        // A mix still fading somebody out holds them for this frame: they were needed until just now.
        std::erase_if(_talkers, [nowMs](const auto &entry) {
            return nowMs - entry.second->neededMs > static_cast<int64_t>(kSpeakerSilenceTimeoutMs);
        });

        _talkerList.clear();
        for (auto &[guid, talker] : _talkers) {
            _talkerList.push_back(talker.get());
        }
        _mixList.clear();
        for (auto &[key, mix] : _mixes) {
            _mixList.push_back(mix.get());
        }
        _groupCount.store(static_cast<uint32_t>(_mixes.size()), std::memory_order_relaxed);
        _talkerCount.store(static_cast<uint32_t>(_talkers.size()), std::memory_order_relaxed);
    }

    void CrowdMixer::TakeArrivals(int64_t nowMs) {
        std::shared_ptr<const CrowdPlan> plan;
        {
            const std::lock_guard lock(_inboxMutex);
            _arrivals.swap(_arrivalsTaken);
            _payloads.swap(_payloadsTaken);
            _waiting.clear();
            plan = _plan;
        }

        const bool isNew = plan != _following;
        if (isNew) {
            // Everyone in the outgoing plan was needed until this frame.
            for (auto &[key, mix] : _mixes) {
                for (auto &[guid, talker] : mix->members) {
                    talker->neededMs = nowMs;
                }
            }
            _following = std::move(plan);
            Follow(_following.get(), nowMs);
        }

        bool ending = isNew && _following != nullptr;
        for (const Arrival &arrival : _arrivalsTaken) {
            if (ending && arrival.atMs >= _following->atMs) {
                EndAbsorbed();
                ending = false;
            }
            const auto it = _talkers.find(arrival.talker);
            if (it == _talkers.end()) {
                continue;
            }
            Talker &talker = *it->second;
            if (!talker.heard || static_cast<int16_t>(arrival.sequence - talker.sequence) > 0 || arrival.atMs - talker.sequenceMs > static_cast<int64_t>(kTalkingTimeoutMs)) {
                talker.heard      = true;
                talker.sequence   = arrival.sequence;
                talker.sequenceMs = arrival.atMs;
            }
            talker.stream.Push(arrival.sequence, _payloadsTaken.data() + arrival.offset, arrival.length, arrival.atMs);
        }
        if (ending) {
            EndAbsorbed();
        }
        _arrivalsTaken.clear();
        _payloadsTaken.clear();
    }

    void CrowdMixer::EndAbsorbed() {
        for (const auto &[listener, voice] : _following->absorbed) {
            const auto talker = _talkers.find(voice);
            if (talker != _talkers.end() && talker->second->heard) {
                _absorbed.push_back({listener, voice, static_cast<uint16_t>(talker->second->sequence + 1)});
            }
        }
    }

    uint16_t CrowdMixer::NumberFrame(uint64_t voice, VoiceClock &clock, int64_t nowMs) const {
        // Where that player's own numbers are by now: a listener who is sent them alone next goes on
        // from the mix, and the other way round.
        CrowdPlan::Clock last = clock.planned;
        const auto it         = _talkers.find(voice);
        if (it != _talkers.end() && it->second->heard && it->second->sequenceMs >= last.atMs) {
            last = {it->second->sequence, it->second->sequenceMs};
        }
        const auto expected = static_cast<uint16_t>(last.sequence + (nowMs - last.atMs) / kFrameMs);
        const int drift     = static_cast<int16_t>(expected - clock.next);
        // Never back while the others in the mix are being heard: a player's own numbers stand still
        // while their microphone is off, and all that followed would be taken for late.
        if (!clock.started || drift > kMaxNumberDrift || (drift < -kMaxNumberDrift && !clock.speaking)) {
            clock.started = true;
            clock.next    = expected;
        }
        return clock.next++;
    }

    void CrowdMixer::MixGroup(Mix &mix, uint16_t sequence) {
        std::array<float, kFrameSamples> sum {};
        bool audio = false;
        // `from` and `to` are how much of them there is at either end of the frame.
        const auto add = [&](const Talker &talker, float from, float to) {
            if (!talker.audio) {
                return;
            }
            audio            = true;
            const float step = (to - from) / static_cast<float>(kFrameSamples);
            for (uint32_t i = 0; i < kFrameSamples; i++) {
                sum[i] += static_cast<float>(talker.pcm[i]) * (from + step * static_cast<float>(i));
            }
        };
        for (const auto &[guid, talker] : mix.members) {
            add(*talker, std::ranges::find(mix.joining, talker) != mix.joining.end() ? 0.0f : 1.0f, 1.0f);
        }
        for (const Talker *talker : mix.leaving) {
            add(*talker, 1.0f, 0.0f);
        }
        mix.fading = !mix.leaving.empty();
        mix.joining.clear();
        mix.leaving.clear();

        mix.packet.clear();
        std::span<const uint8_t> packet;
        if (audio) {
            float peak = 0.0f;
            for (const float sample : sum) {
                peak = std::max(peak, std::fabs(sample));
            }
            const float fits = peak > kMixCeiling ? kMixCeiling / peak : 1.0f;
            const float from = mix.gain;
            mix.gain         = std::min(fits, from + (1.0f - from) * kGainRecovery);

            // Down within 2ms, up over the whole frame.
            const uint32_t ramp = mix.gain < from ? kGainFallFrames : kFrameSamples;
            const float step    = (mix.gain - from) / static_cast<float>(ramp);
            std::array<int16_t, kFrameSamples> pcm {};
            for (uint32_t i = 0; i < kFrameSamples; i++) {
                const float gain = i < ramp ? from + step * static_cast<float>(i) : mix.gain;
                pcm[i]           = static_cast<int16_t>(std::clamp(sum[i] * gain, -32767.0f, 32767.0f));
            }
            packet = mix.uplink.Encode(pcm.data());
        }
        else {
            mix.gain = 1.0f;
            packet   = mix.uplink.Close();
        }

        if (!packet.empty()) {
            AppendFrame(mix.packet, mix.voice, sequence, packet.data(), packet.size());
        }
    }

    void CrowdMixer::SendAll(const Send &send) {
        // Several frames for one listener go as the relay's own batches do (RakVoice::SetRelayBatching):
        // [id][2], then [u16 length][frame] for each. One goes as it is.
        uint32_t inBatch = 0;
        const auto flush = [&](uint64_t listener) {
            if (inBatch == 1) {
                constexpr size_t kLoneFrame = MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE + sizeof(uint16_t);
                send(listener, _batch.data() + kLoneFrame, static_cast<uint32_t>(_batch.size() - kLoneFrame));
            }
            else if (inBatch > 1) {
                send(listener, _batch.data(), static_cast<uint32_t>(_batch.size()));
            }
            _batch.assign({static_cast<uint8_t>(ID_RAKVOICE_RELAY_DATA), MafiaNet::RAKVOICE_RELAY_BATCH_VERSION});
            inBatch = 0;
        };

        // The voices that ended for somebody: told, or they would take it for packets lost.
        std::vector<uint8_t> marker;
        for (const auto &[listener, voice] : _ended) {
            const auto clock = _clocks.find(voice);
            if (clock == _clocks.end()) {
                continue;
            }
            marker.clear();
            AppendFrame(marker, voice, static_cast<uint16_t>(clock->second.inPlan ? clock->second.next - 1 : clock->second.next), &kPauseMarker, sizeof(kPauseMarker));
            send(listener, marker.data(), static_cast<uint32_t>(marker.size()));
        }
        _ended.clear();
        for (const auto &[listener, voice, sequence] : _absorbed) {
            marker.clear();
            AppendFrame(marker, voice, sequence, &kPauseMarker, sizeof(kPauseMarker));
            send(listener, marker.data(), static_cast<uint32_t>(marker.size()));
        }
        _absorbed.clear();

        uint64_t frames = 0;
        _batch.assign({static_cast<uint8_t>(ID_RAKVOICE_RELAY_DATA), MafiaNet::RAKVOICE_RELAY_BATCH_VERSION});
        for (Outbox &outbox : _outboxes) {
            for (auto &[mix, isNew] : outbox.mixes) {
                const bool withheld = std::exchange(isNew, false) && mix->fading;
                if (mix->packet.empty() || withheld) {
                    continue;
                }
                const auto length = static_cast<uint16_t>(mix->packet.size());
                if (inBatch > 0 && _batch.size() - MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE + sizeof(length) + length > MafiaNet::RAKVOICE_RELAY_BATCH_MAX_BYTES) {
                    flush(outbox.listener);
                }
                const auto *bytes = reinterpret_cast<const uint8_t *>(&length);
                _batch.insert(_batch.end(), bytes, bytes + sizeof(length));
                _batch.insert(_batch.end(), mix->packet.begin(), mix->packet.end());
                inBatch++;
                frames++;
            }
            flush(outbox.listener);
        }
        _framesSent.fetch_add(frames, std::memory_order_relaxed);
    }

    void CrowdMixer::Tick(int64_t nowMs, const Send &send) {
        TakeArrivals(nowMs);

        Framework::Utils::ForkJoinPool &pool = Pool();
        pool.Run(static_cast<uint32_t>(_talkerList.size()), [&](uint32_t i, uint32_t) {
            Talker &talker = *_talkerList[i];
            talker.audio   = talker.stream.Pull(talker.pcm.data(), nowMs);
        });

        for (auto &[voice, clock] : _clocks) {
            if (clock.inPlan) {
                NumberFrame(voice, clock, nowMs);
            }
        }
        _numbers.clear();
        for (const Mix *mix : _mixList) {
            _numbers.push_back(static_cast<uint16_t>(_clocks[mix->voice].next - 1));
        }
        pool.Run(static_cast<uint32_t>(_mixList.size()), [&](uint32_t i, uint32_t) {
            MixGroup(*_mixList[i], _numbers[i]);
        });

        for (auto &[voice, clock] : _clocks) {
            clock.speaking = false;
        }
        for (const Mix *mix : _mixList) {
            _clocks[mix->voice].speaking |= mix->packet.size() > MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + kPauseMarkerBytes;
        }

        SendAll(send);
        _ticks.fetch_add(1, std::memory_order_relaxed);
        std::erase_if(_clocks, [](const auto &entry) {
            return !entry.second.inPlan;
        });
        if (!HasGroups(_following)) {
            // The crowd is over. What its talkers still had waiting is not for the next one.
            _talkerList.clear();
            _mixList.clear();
            _talkers.clear();
            _mixes.clear();
            _talkerCount.store(0, std::memory_order_relaxed);
        }
    }
} // namespace Framework::Voice
