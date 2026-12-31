/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/client/voice_streams.h"
#include "voice/client/voice_transport.h"
#include "networking/rpc/voice_crowd_talkers.h"
#include "voice/server/crowd_mixer.h"
#include "voice/server/crowd_talkers.h"
#include "voice/server/voice_router.h"
#include "voice/speaker_stream.h"
#include "voice/voice_config.h"
#include "voice/voice_uplink.h"
#include "voice_classroom_ut.h"
#include "voice_client_ut.h"

#include <glm/glm.hpp>
#include <mafianet/types.h>
#include <mafianet/voice.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <set>
#include <span>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace VoiceCrowdTest {
    using Router = Framework::Voice::VoiceRouter;
    using Groups = std::vector<Framework::Voice::CrowdGroup>;

    // Everyone in `guids` talking.
    inline std::vector<Router::Speaker> Talking(const std::vector<uint64_t> &guids) {
        std::vector<Router::Speaker> speakers;
        for (const uint64_t guid : guids) {
            speakers.push_back({guid, true, true});
        }
        return speakers;
    }

    // `count` people in a square, one every `spacing`, from guid 1000 on.
    inline std::vector<uint64_t> Formation(Router &router, int count, float spacing) {
        const int side = static_cast<int>(std::ceil(std::sqrt(count)));
        std::vector<uint64_t> guids;
        for (int i = 0; i < count; i++) {
            guids.push_back(1000 + static_cast<uint64_t>(i));
            // Their guid stands in for the network id of their avatar.
            router.SetPlayerAvatar(guids.back(), glm::vec3(static_cast<float>(i % side) * spacing, 0.0f, static_cast<float>(i / side) * spacing), MafiaNet::VIRTUAL_WORLD_DEFAULT, guids.back());
        }
        return guids;
    }

    // How each listener gets each talker, and how often.
    struct Ways {
        std::map<std::pair<uint64_t, uint64_t>, int> alone, mixed; // (listener, talker)

        Ways(const Router::RelayTable &table, const Groups &groups) {
            for (const auto &[talker, listeners] : table) {
                for (const uint64_t listener : listeners) {
                    alone[{listener, talker}]++;
                }
            }
            for (const Framework::Voice::CrowdGroup &group : groups) {
                for (const uint64_t listener : group.listeners) {
                    for (const uint64_t member : group.members) {
                        mixed[{listener, member}]++;
                    }
                }
            }
        }

        static int Times(const std::map<std::pair<uint64_t, uint64_t>, int> &ways, uint64_t listener, uint64_t talker) {
            const auto it = ways.find({listener, talker});
            return it != ways.end() ? it->second : 0;
        }
    };

    // Pairs served wrong: heard twice, not at all, or by somebody who must not. The rule is
    // ComputeRecipients, which knows nothing of crowds.
    inline int Mistakes(const Router &router, const std::vector<uint64_t> &guids, const std::map<uint64_t, glm::vec3> &at, const Router::RelayTable &table, const Groups &groups) {
        const Ways ways(table, groups);
        int mistakes = 0;
        for (const uint64_t talker : guids) {
            std::vector<uint64_t> recipients;
            router.ComputeRecipients(talker, recipients);
            const std::set<uint64_t> owed(recipients.begin(), recipients.end());
            for (const uint64_t listener : guids) {
                const int alone = Ways::Times(ways.alone, listener, talker);
                const int mixed = Ways::Times(ways.mixed, listener, talker);
                if (owed.contains(listener)) {
                    mistakes += alone + mixed == 1 ? 0 : 1;
                    continue;
                }
                mistakes += alone;
                if (mixed == 0) {
                    continue;
                }
                // Only the edge of the range bends, and only so far.
                const bool allowed = listener != talker && !router.IsLocallyMuted(listener, talker) && !router.IsPlayerMuted(talker) && !router.IsPlayerDeaf(listener) && !router.IsPlayerVoiceDisabled(listener) && !router.IsPlayerVoiceDisabled(talker) &&
                                     MafiaNet::VirtualWorldsCanSee(router.GetPlayerVirtualWorld(listener), router.GetPlayerVirtualWorld(talker)) &&
                                     glm::length(at.at(listener) - at.at(talker)) <= router.GetEffectivePlayerRange(talker) * Framework::Voice::kCrowdRangeSlack * 1.0001f;
                mistakes += allowed && mixed == 1 ? 0 : 1;
            }
        }
        for (const Framework::Voice::CrowdGroup &group : groups) {
            // Played from the voice's avatar over their range: whoever does not hear them hears nothing.
            std::vector<uint64_t> recipients;
            router.ComputeRecipients(group.voice, recipients);
            for (const uint64_t listener : group.listeners) {
                mistakes += std::ranges::find(recipients, listener) != recipients.end() ? 0 : 1;
            }
            mistakes += std::ranges::binary_search(group.members, group.voice) ? 0 : 1;
        }
        return mistakes;
    }

    // 20ms of a note of its own, which can be found again in a mix of many.
    inline void Note(double hz, int64_t frame, double amplitude, int16_t *out) {
        for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
            const double t = (static_cast<double>(frame) * Framework::Voice::kFrameSamples + i) / Framework::Voice::kSampleRate;
            out[i]         = static_cast<int16_t>(amplitude * std::sin(2.0 * 3.14159265358979 * hz * t));
        }
    }

    // How much of `hz` there is in `audio`, as the amplitude of the note (Goertzel).
    inline double Amount(const std::vector<float> &audio, double hz) {
        const double w = 2.0 * 3.14159265358979 * hz / Framework::Voice::kSampleRate;
        const double c = 2.0 * std::cos(w);
        double s1 = 0.0, s2 = 0.0;
        for (const float sample : audio) {
            const double s0 = sample + c * s1 - s2;
            s2              = s1;
            s1              = s0;
        }
        return 2.0 * std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - c * s1 * s2)) / static_cast<double>(std::max<size_t>(audio.size(), 1));
    }

    // The least of `hz` there is in any 40ms of `audio`.
    inline double Least(const std::vector<float> &audio, double hz) {
        double least             = 1e9;
        constexpr size_t kWindow = Framework::Voice::kFrameSamples * 2;
        for (size_t at = 0; at + kWindow <= audio.size(); at += Framework::Voice::kFrameSamples) {
            least = std::min(least, Amount(std::vector<float>(audio.begin() + static_cast<std::ptrdiff_t>(at), audio.begin() + static_cast<std::ptrdiff_t>(at + kWindow)), hz));
        }
        return least;
    }

    constexpr uint64_t kServer = 900;

    // A mixer on the test's clock, talkers with real encoders, and listeners who are the client's
    // own transport, jitter buffer and decoder.
    class Studio final {
      public:
        struct Listener {
            Framework::Voice::VoiceStreams streams;
            Framework::Voice::VoiceTransport transport {streams};
            std::map<uint64_t, std::vector<float>> heard; // voice -> audio, silence left out
            std::vector<float> all;                       // everything together
            uint32_t packets = 0;
            uint32_t largest = 0;
            std::vector<std::pair<uint64_t, uint16_t>> frames; // voice, number
            std::vector<uint32_t> payloads;                    // of `frames`, in bytes
        };

        Framework::Voice::CrowdMixer mixer {1};
        std::map<uint64_t, std::unique_ptr<Listener>> listeners;
        int64_t frame = 0;
        // Where each talker's frame numbers start.
        uint16_t firstNumber = 0;
        double amplitude     = 3000.0;

        Listener &Hearing(uint64_t guid) {
            auto &listener = listeners[guid];
            if (listener == nullptr) {
                listener = std::make_unique<Listener>();
                listener->transport.Open(MafiaNet::RakNetGUID(kServer), MafiaNet::RakNetGUID(guid));
            }
            return *listener;
        }

        // `relayed`: listeners whose lost voice Run sends them alone from here on.
        void Plan(Groups groups, std::vector<std::pair<uint64_t, uint64_t>> relayed = {}, std::vector<std::pair<uint64_t, uint64_t>> absorbed = {}) {
            auto plan      = std::make_shared<Framework::Voice::CrowdPlan>();
            plan->relayed  = relayed;
            plan->absorbed = std::move(absorbed);
            plan->atMs     = NowMs();
            _relayed      = std::move(relayed);
            for (Framework::Voice::CrowdGroup &group : groups) {
                std::ranges::sort(group.members);
                plan->voices.push_back({static_cast<uint16_t>(firstNumber + frame), NowMs()});
            }
            plan->groups = std::move(groups);
            mixer.SetPlan(std::move(plan));
        }

        int64_t NowMs() const {
            return 1'000'000 + frame * 20;
        }

        static double Hz(uint64_t talker) {
            return 400.0 + static_cast<double>(talker) * 90.0;
        }

        // Every talker in `talking` speaks their note for `frames` frames. One who spoke in the last
        // call and not in this one closes their microphone.
        void Run(int frames, const std::set<uint64_t> &talking) {
            const Framework::Voice::CrowdMixer::Send send = [this](uint64_t guid, const uint8_t *data, uint32_t length) {
                Deliver(guid, data, length);
            };
            for (int i = 0; i < frames; i++, frame++) {
                for (const uint64_t talker : talking) {
                    _uplinks.try_emplace(talker, std::make_unique<Framework::Voice::VoiceUplink>());
                }
                for (auto &[talker, uplink] : _uplinks) {
                    std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                    Note(Hz(talker), frame, amplitude, pcm.data());
                    const auto packet = talking.contains(talker) ? uplink->Encode(pcm.data()) : uplink->Close();
                    if (!packet.empty()) {
                        mixer.Push(talker, static_cast<uint16_t>(firstNumber + frame), packet.data(), static_cast<uint32_t>(packet.size()), NowMs());
                        for (const auto &[listener, voice] : _relayed) {
                            if (voice == talker) {
                                Relay(listener, talker, packet);
                            }
                        }
                    }
                }
                mixer.Tick(NowMs() + 5, send);
                for (auto &[guid, listener] : listeners) {
                    std::vector<float> block(Framework::Voice::kFrameSamples, 0.0f);
                    listener->streams.Render(Framework::Voice::kFrameSamples, NowMs() + 10, [&](uint64_t voice, const int16_t *pcm, uint32_t count, uint32_t offset) {
                        auto &track = listener->heard[voice];
                        for (uint32_t at = 0; at < count; at++) {
                            track.push_back(pcm[at]);
                            block[offset + at] += pcm[at];
                        }
                    });
                    listener->all.insert(listener->all.end(), block.begin(), block.end());
                }
            }
        }

        void Forget() {
            for (auto &[guid, listener] : listeners) {
                listener->heard.clear();
                listener->all.clear();
                listener->frames.clear();
                listener->payloads.clear();
                listener->packets = 0;
            }
        }

      private:
        // What the relay does with a voice that is not mixed.
        void Relay(uint64_t listener, uint64_t talker, std::span<const uint8_t> packet) {
            std::vector<uint8_t> bytes(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + packet.size());
            const auto number = static_cast<uint16_t>(firstNumber + frame);
            bytes[0]          = ID_RAKVOICE_RELAY_DATA;
            bytes[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
            std::memcpy(bytes.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &talker, sizeof(talker));
            std::memcpy(bytes.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &number, sizeof(number));
            std::memcpy(bytes.data() + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, packet.data(), packet.size());
            Deliver(listener, bytes.data(), static_cast<uint32_t>(bytes.size()));
        }

        void Deliver(uint64_t guid, const uint8_t *data, uint32_t length) {
            Listener &listener = Hearing(guid);
            listener.packets++;
            listener.largest = std::max(listener.largest, length);
            std::vector<unsigned char> bytes(data, data + length);
            const auto note = [&](size_t at, size_t size) {
                uint64_t voice  = 0;
                uint16_t number = 0;
                std::memcpy(&voice, bytes.data() + at + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, sizeof(voice));
                std::memcpy(&number, bytes.data() + at + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, sizeof(number));
                listener.frames.emplace_back(voice, number);
                listener.payloads.push_back(static_cast<uint32_t>(size - MafiaNet::RAKVOICE_RELAY_HEADER_SIZE));
            };
            if (bytes[1] == MafiaNet::RAKVOICE_RELAY_BATCH_VERSION) {
                for (size_t at = MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE; at + 2 <= bytes.size();) {
                    uint16_t size = 0;
                    std::memcpy(&size, bytes.data() + at, sizeof(size));
                    note(at + 2, size);
                    at += 2 + size;
                }
            }
            else {
                note(0, bytes.size());
            }
            VoiceClassroomTest::Deliver(listener.transport, bytes, kServer);
        }

        std::map<uint64_t, std::unique_ptr<Framework::Voice::VoiceUplink>> _uplinks;
        std::vector<std::pair<uint64_t, uint64_t>> _relayed;
    };
} // namespace VoiceCrowdTest

// 200 people who all talk at once, each heard by all: the relay had two million frames a second to
// copy, on the thread that also carries replication, and everyone's game froze. In a crowd the farther
// voices are now mixed in groups. What must stay true whoever is grouped with whom: everyone in range
// is heard, once, and nobody else.
MODULE(voice_crowd, {
    IT("serves every talker to every listener in range exactly once, and to nobody else, in any crowd", {
        std::mt19937 random(7);
        int mistakes = 0;
        int mixed    = 0;
        for (int round = 0; round < 25; round++) {
            VoiceCrowdTest::Router router;
            std::vector<uint64_t> guids;
            std::map<uint64_t, glm::vec3> at;
            const int count = 120 + static_cast<int>(random() % 100);
            std::uniform_real_distribution<float> spread(0.0f, 8.0f + static_cast<float>(random() % 60));
            const auto one = [&random](uint32_t in) {
                return random() % in == 0;
            };
            for (int i = 0; i < count; i++) {
                const uint64_t guid = 1000 + static_cast<uint64_t>(i);
                guids.push_back(guid);
                at[guid] = glm::vec3(spread(random), spread(random) * 0.1f, spread(random));
                router.SetPlayerAvatar(guid, at[guid], MafiaNet::VIRTUAL_WORLD_DEFAULT, guid);
                router.SetPlayerVirtualWorld(guid, one(8) ? 7 : (one(20) ? MafiaNet::VIRTUAL_WORLD_GLOBAL : MafiaNet::VIRTUAL_WORLD_DEFAULT));
                router.SetPlayerDeaf(guid, one(15));
                router.SetPlayerMuted(guid, one(15));
                router.SetPlayerVoiceDisabled(guid, one(20));
                router.SetPlayerTier(guid, one(6) ? Framework::Voice::VoiceTier::Whisper : (one(6) ? Framework::Voice::VoiceTier::Shout : Framework::Voice::VoiceTier::Normal));
                router.SetPlayerRange(guid, one(12) ? 40.0f : 0.0f);
            }
            for (int i = 0; i < 40; i++) {
                router.SetLocalMute(guids[random() % guids.size()], guids[random() % guids.size()], true);
                router.SetHeardApart(guids[random() % guids.size()], guids[random() % guids.size()], true);
            }

            VoiceCrowdTest::Router::RelayTable table;
            VoiceCrowdTest::Groups groups;
            for (int pass = 0; pass < 3; pass++) {
                router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
                mistakes += VoiceCrowdTest::Mistakes(router, guids, at, table, groups);
                mixed += static_cast<int>(groups.size());
                for (const uint64_t guid : guids) {
                    at[guid] += glm::vec3(spread(random) * 0.02f, 0.0f, spread(random) * 0.02f);
                    router.SetPlayerPosition(guid, at[guid]);
                }
            }
        }
        EQUALS(mistakes, 0);
        // The rounds were crowds, not rooms where nothing was mixed.
        GREATER(mixed, 500);
    });

    IT("leaves a class of forty as it is: everyone to everyone, one by one", {
        VoiceCrowdTest::Router router;
        const auto guids = VoiceCrowdTest::Formation(router, 40, 1.0f);
        VoiceCrowdTest::Router::RelayTable plain;
        VoiceCrowdTest::Router::RelayTable table;
        VoiceCrowdTest::Groups groups;
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), plain);
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
        EQUALS(groups.empty(), true);
        for (auto &[talker, listeners] : plain) {
            std::ranges::sort(listeners);
            std::ranges::sort(table[talker]);
        }
        EQUALS(table == plain, true);
    });

    IT("leaves a stage with a large audience as it is", {
        VoiceCrowdTest::Router router;
        const auto guids = VoiceCrowdTest::Formation(router, 200, 0.5f);
        auto speakers    = VoiceCrowdTest::Talking(guids);
        for (size_t i = 10; i < speakers.size(); i++) {
            speakers[i].talking = speakers[i].recent = false;
        }
        VoiceCrowdTest::Router::RelayTable table;
        VoiceCrowdTest::Groups groups;
        router.ComputeRelayTable(speakers, table, &groups);
        EQUALS(groups.empty(), true);
        EQUALS(table[guids[0]].size(), 199u);
    });

    IT("sends an army of two hundred singing a fraction of the voices, the nearest still one by one", {
        VoiceCrowdTest::Router router;
        const auto guids = VoiceCrowdTest::Formation(router, 200, 1.0f);
        VoiceCrowdTest::Router::RelayTable table;
        VoiceCrowdTest::Groups groups;
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);

        const VoiceCrowdTest::Ways ways(table, groups);
        size_t streams = ways.alone.size();
        for (const auto &group : groups) {
            streams += group.listeners.size();
        }
        LESSER(streams, 200u * 40u); // one by one, 25000
        // The eight around the middle of the formation.
        const uint64_t middle = guids[7 * 15 + 7];
        for (const int step : {-16, -15, -14, -1, 1, 14, 15, 16}) {
            EQUALS(VoiceCrowdTest::Ways::Times(ways.alone, middle, middle + static_cast<uint64_t>(static_cast<int64_t>(step))), 1);
        }
    });

    IT("never mixes somebody for a listener who hears them at a volume of their own", {
        VoiceCrowdTest::Router router;
        const auto guids = VoiceCrowdTest::Formation(router, 200, 1.0f);
        VoiceCrowdTest::Router::RelayTable table;
        VoiceCrowdTest::Groups groups;
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);

        // Everyone one listener is sent in some mix, and somebody else that mix goes to.
        const uint64_t listener = guids[7 * 15 + 7];
        std::vector<uint64_t> mixed;
        for (const auto &group : groups) {
            if (std::ranges::find(group.listeners, listener) != group.listeners.end()) {
                mixed.insert(mixed.end(), group.members.begin(), group.members.end());
            }
        }
        GREATER(mixed.size(), static_cast<size_t>(20));
        const std::vector<uint64_t> adjusted {mixed[0], mixed[mixed.size() / 2], mixed.back()};
        for (const uint64_t target : adjusted) {
            router.SetHeardApart(listener, target, true);
        }

        const auto count = [&](uint64_t target, bool alone) {
            const VoiceCrowdTest::Ways ways(table, groups);
            return VoiceCrowdTest::Ways::Times(alone ? ways.alone : ways.mixed, listener, target);
        };
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
        for (const uint64_t target : adjusted) {
            EQUALS(count(target, true), 1);
            EQUALS(count(target, false), 0);
        }
        // Everyone else still reaches them once, some of them mixed, and others are still sent these mixed.
        int once = 0, inMixes = 0, forOthers = 0;
        for (const uint64_t target : mixed) {
            once += count(target, true) + count(target, false) == 1 ? 1 : 0;
            inMixes += count(target, false);
        }
        for (const auto &group : groups) {
            forOthers += std::ranges::binary_search(group.members, adjusted[0]) ? 1 : 0;
        }
        EQUALS(once, static_cast<int>(mixed.size()));
        GREATER(inMixes, 0);
        GREATER(forOthers, 0);

        // Back to 1, they may be mixed again; and nobody inherits it from a player who left.
        router.SetHeardApart(listener, adjusted[0], false);
        EQUALS(router.IsHeardApart(listener, adjusted[0]), false);
        router.RemovePlayer(adjusted[1]);
        router.SetPlayerAvatar(adjusted[1], glm::vec3(0.0f), MafiaNet::VIRTUAL_WORLD_DEFAULT, adjusted[1]);
        EQUALS(router.IsHeardApart(listener, adjusted[1]), false);
        EQUALS(router.IsHeardApart(listener, adjusted[2]), true);

        // One client cannot have a whole server relayed to it one by one.
        for (uint64_t target = 1; target <= 2 * Framework::Voice::kMaxHeardApart; target++) {
            router.SetPlayerAvatar(target, glm::vec3(0.0f), MafiaNet::VIRTUAL_WORLD_DEFAULT, target);
            router.SetHeardApart(guids[0], target, true);
        }
        EQUALS(router.IsHeardApart(guids[0], Framework::Voice::kMaxHeardApart), true);
        EQUALS(router.IsHeardApart(guids[0], Framework::Voice::kMaxHeardApart + 1), false);
    });

    IT("never mixes a whisper, nor anyone with crowds turned off or a cap set", {
        VoiceCrowdTest::Router router;
        const auto guids = VoiceCrowdTest::Formation(router, 200, 0.3f);
        router.SetPlayerTier(guids[50], Framework::Voice::VoiceTier::Whisper);
        VoiceCrowdTest::Router::RelayTable table;
        VoiceCrowdTest::Groups groups;
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
        EQUALS(groups.empty(), false);
        for (const auto &group : groups) {
            EQUALS(std::ranges::binary_search(group.members, guids[50]), false);
        }

        router.SetMaxTalkersPerListener(24);
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
        EQUALS(groups.empty(), true);

        router.SetMaxTalkersPerListener(0);
        Framework::Voice::CrowdSettings settings;
        settings.enabled = false;
        router.SetCrowdSettings(settings);
        router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
        EQUALS(groups.empty(), true);
        EQUALS(table[guids[0]].size(), 199u);
    });

    IT("keeps most of a milling crowd served the same way from one table to the next", {
        VoiceCrowdTest::Router router;
        const auto guids = VoiceCrowdTest::Formation(router, 200, 1.0f);
        std::mt19937 random(3);
        std::uniform_real_distribution<float> phase(0.0f, 6.28f);
        std::vector<float> phases;
        for (size_t i = 0; i < guids.size(); i++) {
            phases.push_back(phase(random));
        }

        std::map<std::pair<uint64_t, uint64_t>, int> before;
        size_t pairs = 0;
        size_t moved = 0;
        for (int pass = 0; pass < 40; pass++) {
            for (size_t i = 0; i < guids.size(); i++) {
                // Marching at 2m/s, each swaying half a metre: a table is 250ms.
                const float t = static_cast<float>(pass) * 0.25f;
                router.SetPlayerPosition(guids[i], glm::vec3(static_cast<float>(i % 15) + 0.5f * std::sin(t + phases[i]) + 2.0f * t, 0.0f, static_cast<float>(i / 15) + 0.5f * std::cos(t + phases[i])));
            }
            VoiceCrowdTest::Router::RelayTable table;
            VoiceCrowdTest::Groups groups;
            router.ComputeRelayTable(VoiceCrowdTest::Talking(guids), table, &groups);
            const VoiceCrowdTest::Ways ways(table, groups);
            for (const auto &[pair, times] : ways.mixed) {
                pairs++;
                moved += pass > 0 && before.contains(pair) ? 1 : 0;
            }
            for (const auto &[pair, times] : ways.alone) {
                pairs++;
                moved += pass > 0 && !before.contains(pair) && !before.empty() ? 1 : 0;
            }
            before = ways.alone;
        }
        // Between being heard alone and in a mix, which is where a voice can skip.
        const double share = static_cast<double>(moved) / static_cast<double>(pairs);
        printf("   %.1f%% of voices change between alone and mixed per table\n", share * 100.0);
        LESSER(share, 0.05);
    });

    IT("carries every member of a group in its mix, and nobody else", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{3, 0, {1, 2, 3, 4, 5, 6, 7, 8}, {500}}});
        studio.Run(30, {1, 2, 3, 4, 5, 6, 7, 8, 9});
        studio.Forget();
        studio.Run(100, {1, 2, 3, 4, 5, 6, 7, 8, 9});

        // One voice, under the name of the member it goes out as.
        const auto &heard = studio.Hearing(500).heard;
        EQUALS(heard.size(), 1u);
        EQUALS(heard.contains(3), true);
        const auto &audio = heard.at(3);
        EQUALS(audio.size(), 100u * Framework::Voice::kFrameSamples);
        for (uint64_t member = 1; member <= 8; member++) {
            // As loud as each spoke, within a third.
            GREATER(VoiceCrowdTest::Amount(audio, VoiceCrowdTest::Studio::Hz(member)), 2000.0);
            LESSER(VoiceCrowdTest::Amount(audio, VoiceCrowdTest::Studio::Hz(member)), 4000.0);
        }
        LESSER(VoiceCrowdTest::Amount(audio, VoiceCrowdTest::Studio::Hz(9)), 100.0);
        EQUALS(studio.Hearing(500).streams.Totals().concealed, 0ull);
    });

    IT("numbers a mix as the player it goes out as numbers their own frames, across the wrap", {
        VoiceCrowdTest::Studio studio;
        studio.firstNumber = 65500;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2}, {500}}});
        studio.Run(100, {1, 2});
        const auto &frames = studio.Hearing(500).frames;
        GREATER(frames.size(), 90u);
        const int64_t first = studio.frame - static_cast<int64_t>(frames.size());
        bool inStep         = true;
        for (size_t i = 0; i < frames.size(); i++) {
            const auto own = static_cast<uint16_t>(studio.firstNumber + first + static_cast<int64_t>(i));
            inStep         = inStep && std::abs(static_cast<int16_t>(frames[i].second - own)) <= 1 && (i == 0 || static_cast<uint16_t>(frames[i].second - frames[i - 1].second) == 1);
        }
        EQUALS(inStep, true);
    });

    IT("says a group's silence once and then sends nothing", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2}, {500}}});
        studio.Run(50, {1, 2});
        studio.Run(15, {});
        const auto &payloads = studio.Hearing(500).payloads;
        EQUALS(payloads.back() <= Framework::Voice::kPauseMarkerBytes, true);
        EQUALS(std::ranges::count_if(payloads, [](uint32_t bytes) {
            return bytes <= Framework::Voice::kPauseMarkerBytes;
        }), 1);
        studio.Forget();
        studio.Run(50, {});
        EQUALS(studio.Hearing(500).packets, 0u);
    });

    IT("brings thirty-two shouting people down to what a sample can hold", {
        VoiceCrowdTest::Studio studio;
        studio.amplitude = 20000.0;
        studio.Hearing(500);
        std::set<uint64_t> everyone;
        Framework::Voice::CrowdGroup group {1, 0, {}, {500}};
        for (uint64_t talker = 1; talker <= 32; talker++) {
            everyone.insert(talker);
            group.members.push_back(talker);
        }
        studio.Plan({group});
        studio.Run(30, everyone);
        studio.Forget();
        studio.Run(100, everyone);
        const auto &audio = studio.Hearing(500).heard.at(1);
        size_t clipped    = 0;
        for (const float sample : audio) {
            clipped += std::fabs(sample) >= 32767.0f ? 1 : 0;
        }
        LESSER(static_cast<double>(clipped) / static_cast<double>(audio.size()), 0.001);
        for (const uint64_t talker : everyone) {
            GREATER(VoiceCrowdTest::Amount(audio, VoiceCrowdTest::Studio::Hz(talker)), 100.0);
        }
    });

    // Opus took a choir's held note for noise, and noise for silence, once it was told to work less hard.
    IT("carries a note a group holds for as long as they hold it", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2, 3}, {500}}});
        studio.Run(30, {1, 2, 3});
        studio.Forget();
        studio.Run(500, {1, 2, 3});
        EQUALS(studio.Hearing(500).payloads.size(), 500u);
        for (uint64_t talker = 1; talker <= 3; talker++) {
            GREATER(VoiceCrowdTest::Least(studio.Hearing(500).all, VoiceCrowdTest::Studio::Hz(talker)), 1500.0);
        }
    });

    IT("moves a talker from one mix to another without a hole in their voice", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2, 3}, {500}}, {4, 0, {4, 5}, {500}}});
        studio.Run(60, {1, 2, 3, 4, 5});
        studio.Forget();
        studio.Plan({{1, 0, {1, 2}, {500}}, {4, 0, {3, 4, 5}, {500}}});
        studio.Run(50, {1, 2, 3, 4, 5});
        // Their note stays as it was in every 40ms, the ones around the move included.
        GREATER(VoiceCrowdTest::Least(studio.Hearing(500).all, VoiceCrowdTest::Studio::Hz(3)), 1500.0);
    });

    IT("goes from a mix to its voice alone, and back, without a hole or a word of it having ended", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2}, {500}}});
        studio.Run(60, {1, 2});
        studio.Forget();
        studio.Plan({}, {{500, 1}});
        studio.Run(50, {1, 2});
        // As VoiceServer does it: first for nobody, the relay carrying on, then for the listener.
        studio.Plan({{1, 0, {1, 2}, {}}}, {{500, 1}});
        studio.Run(static_cast<int>(Framework::Voice::kCrowdWarmUpMs / Framework::Voice::kFrameMs), {1, 2});
        studio.Plan({{1, 0, {1, 2}, {500}}});
        studio.Run(50, {1, 2});
        EQUALS(std::ranges::count_if(studio.Hearing(500).payloads, [](uint32_t bytes) {
            return bytes <= Framework::Voice::kPauseMarkerBytes;
        }), 0);
        // By loudness: a mix runs a few frames behind the voice alone, so the note itself skips.
        const auto &all = studio.Hearing(500).all;
        double quietest = 1e9;
        for (size_t at = 0; at + 480 <= all.size(); at += 480) {
            double energy = 0.0;
            for (size_t i = at; i < at + 480; i++) {
                energy += static_cast<double>(all[i]) * all[i];
            }
            quietest = std::min(quietest, std::sqrt(energy / 480.0));
        }
        printf("   quietest 10ms %.0f\n", quietest);
        GREATER(quietest, 1000.0); // the note alone is 2100
    });

    IT("brings a member in and out over a frame, not on a click", {
        VoiceCrowdTest::Studio studio;
        studio.amplitude = 12000.0;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2}, {500}}});
        studio.Run(60, {2});
        const auto loudestClick = [&studio] {
            // Far above every note, where only a step in the audio puts anything.
            const auto &all = studio.Hearing(500).all;
            double most     = 0.0;
            for (size_t at = 0; at + 240 <= all.size(); at += 120) {
                std::vector<float> part(all.begin() + static_cast<std::ptrdiff_t>(at), all.begin() + static_cast<std::ptrdiff_t>(at + 240));
                for (size_t i = 0; i < part.size(); i++) {
                    part[i] *= static_cast<float>(0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * static_cast<double>(i) / 240.0));
                }
                most = std::max(most, VoiceCrowdTest::Amount(part, 5000.0));
            }
            return most;
        };
        double most = 0.0;
        for (int i = 0; i < 12; i++) {
            studio.Plan({{1, 0, i % 2 == 0 ? std::vector<uint64_t> {1} : std::vector<uint64_t> {1, 2}, {500}}});
            studio.Forget();
            studio.Run(13, {2});
            most = std::max(most, loudestClick());
        }
        printf("   loudest click %.0f\n", most);
        LESSER(most, 100.0);
    });

    IT("lets go of somebody taken out of a mix within a frame, whatever they had waiting", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2, 3}, {500}}});
        studio.Run(60, {1, 2, 3});
        studio.Plan({{1, 0, {1, 2}, {500}}});
        // The listener's own buffer plays out what was mixed before.
        studio.Run(6, {1, 2, 3});
        studio.Forget();
        studio.Run(50, {1, 2, 3});
        const auto &audio = studio.Hearing(500).heard.at(1);
        LESSER(VoiceCrowdTest::Amount(audio, VoiceCrowdTest::Studio::Hz(3)), 100.0);
        GREATER(VoiceCrowdTest::Amount(audio, VoiceCrowdTest::Studio::Hz(2)), 2000.0);
    });

    IT("tells a listener who loses a group that it ended, and the others go on", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Hearing(501);
        studio.Plan({{1, 0, {1, 2}, {500, 501}}});
        studio.Run(60, {1, 2});
        studio.Plan({{1, 0, {1, 2}, {501}}});
        const uint64_t concealed = studio.Hearing(500).streams.Totals().concealed;
        studio.Forget();
        studio.Run(50, {1, 2});
        EQUALS(studio.Hearing(500).payloads.size(), 1u);
        EQUALS(studio.Hearing(500).payloads[0] <= Framework::Voice::kPauseMarkerBytes, true);
        EQUALS(studio.Hearing(500).streams.Totals().concealed, concealed);
        EQUALS(studio.Hearing(501).payloads.size(), 50u);

        // The crowd over altogether.
        studio.Plan({});
        studio.Forget();
        studio.Run(20, {1, 2});
        EQUALS(studio.Hearing(501).payloads.size(), 1u);
        EQUALS(studio.mixer.GetStats().groups, 0u);
        EQUALS(studio.mixer.GetStats().talkers, 0u);
    });

    IT("ends the stream a talker had of their own when they go into a mix, with nothing made up", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2}, {}}}, {{500, 1}, {500, 2}});
        studio.Run(60, {1, 2});
        const uint64_t concealed = studio.Hearing(500).streams.Totals().concealed;
        studio.Plan({{1, 0, {1, 2}, {500}}}, {}, {{500, 2}});
        studio.Run(50, {1, 2});
        EQUALS(studio.Hearing(500).streams.Totals().concealed, concealed);
        studio.Forget();
        studio.Run(20, {1, 2});
        EQUALS(studio.Hearing(500).heard.size(), 1u);
    });

    IT("lets nobody new to a mix hear the member it is letting go", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Hearing(501);
        studio.Plan({{1, 0, {1, 2, 3}, {500}}});
        studio.Run(60, {3});
        studio.Forget();
        // 501 muted 3, which kept them out of the group until 3 left it.
        studio.Plan({{1, 0, {1, 2}, {500, 501}}});
        studio.Run(10, {3});
        GREATER(studio.Hearing(500).payloads.front(), Framework::Voice::kPauseMarkerBytes);
        for (const uint32_t bytes : studio.Hearing(501).payloads) {
            LESSEREQ(bytes, Framework::Voice::kPauseMarkerBytes);
        }
    });

    IT("does not go back in time when the player a mix goes out as opens their microphone again", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{9, 0, {2, 3, 9}, {500}}});
        studio.Run(30, {2, 3});
        // Numbers that stood still while the others went on.
        const std::array<uint8_t, 40> packet {0x78};
        studio.mixer.Push(9, 2, packet.data(), packet.size(), studio.NowMs());
        studio.Run(30, {2, 3});
        const auto &frames = studio.Hearing(500).frames;
        bool onwards       = true;
        for (size_t i = 1; i < frames.size(); i++) {
            onwards = onwards && static_cast<int16_t>(frames[i].second - frames[i - 1].second) > 0;
        }
        EQUALS(onwards, true);
        EQUALS(studio.Hearing(500).streams.Totals().late, 0ull);
    });

    IT("packs a listener's groups together, within what a datagram carries", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        VoiceCrowdTest::Groups groups;
        std::set<uint64_t> everyone;
        for (uint64_t group = 0; group < 14; group++) {
            groups.push_back({group * 2 + 1, 0, {group * 2 + 1, group * 2 + 2}, {500}});
            everyone.insert({group * 2 + 1, group * 2 + 2});
        }
        studio.Plan(groups);
        studio.Run(30, everyone);
        studio.Forget();
        studio.Run(50, everyone);
        const auto &listener = studio.Hearing(500);
        EQUALS(listener.frames.size(), 14u * 50u);
        EQUALS(listener.heard.size(), 14u);
        LESSEREQ(listener.packets, 3u * 50u);
        LESSEREQ(listener.largest, MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE + MafiaNet::RAKVOICE_RELAY_BATCH_MAX_BYTES);
    });

    IT("cuts off a talker who floods it, and nobody else", {
        VoiceCrowdTest::Studio studio;
        studio.Hearing(500);
        studio.Plan({{1, 0, {1, 2}, {500}}});
        studio.Run(30, {1, 2});
        studio.Forget();
        const std::array<uint8_t, 200> junk {0x5A};
        for (int i = 0; i < 40; i++) {
            for (int n = 0; n < 5000; n++) {
                studio.mixer.Push(7, static_cast<uint16_t>(n), junk.data(), junk.size(), studio.NowMs());
            }
            studio.Run(1, {1, 2});
        }
        EQUALS(studio.Hearing(500).payloads.size(), 40u);
        GREATER(VoiceCrowdTest::Amount(studio.Hearing(500).heard.at(1), VoiceCrowdTest::Studio::Hz(2)), 2000.0);
    });

    IT("starts, follows plans pushed from other threads, and stops with everything in flight", {
        std::atomic<uint64_t> sent {0};
        std::atomic<bool> stopped {false};
        std::atomic<int> afterStop {0};
        for (int round = 0; round < 3; round++) {
            Framework::Voice::CrowdMixer mixer;
            stopped = false;
            mixer.Start([&](uint64_t, const uint8_t *, uint32_t) {
                sent++;
                afterStop += stopped ? 1 : 0;
            });
            std::atomic<bool> done {false};
            std::vector<std::thread> threads;
            for (uint64_t talker = 1; talker <= 4; talker++) {
                threads.emplace_back([&, talker] {
                    Framework::Voice::VoiceUplink uplink;
                    std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                    for (uint16_t n = 0; !done; n++) {
                        VoiceCrowdTest::Note(500.0, n, 3000.0, pcm.data());
                        const auto packet = uplink.Encode(pcm.data());
                        mixer.Push(talker, n, packet.data(), static_cast<uint32_t>(packet.size()), Framework::Utils::Time::GetTime());
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    }
                });
            }
            threads.emplace_back([&] {
                for (int n = 0; !done; n++) {
                    auto plan = std::make_shared<Framework::Voice::CrowdPlan>();
                    if (n % 5 != 4) {
                        plan->groups.push_back({1, 0, n % 2 == 0 ? std::vector<uint64_t> {1, 2, 3} : std::vector<uint64_t> {1, 4}, {500, 501}});
                        plan->voices.push_back({0, Framework::Utils::Time::GetTime()});
                    }
                    mixer.SetPlan(plan);
                    mixer.GetStats();
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            });
            // Through a dozen plans, and for as long as a slow machine takes to send something.
            const uint64_t enough = sent + 40;
            const auto limit      = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            while (sent < enough && std::chrono::steady_clock::now() < limit) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            mixer.Stop();
            stopped = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            done = true;
            for (std::thread &thread : threads) {
                thread.join();
            }
        }
        GREATER(sent.load(), 100ull);
        EQUALS(afterStop.load(), 0);
    });

    IT("relays a crowd one by one until its mixes are running", {
        VoiceClassroomTest::Room room;
        EQUALS(room.Start(12), true);
        Framework::Voice::CrowdSettings settings;
        settings.talkers    = 4;
        settings.streams    = 4;
        settings.nearVoices = 2;
        settings.enabled    = false;
        room.voice.SetCrowdSettings(settings);
        const auto alone = [&room] {
            size_t count = 0;
            for (const auto &talker : room.talkers) {
                count += room.voice.GetRelayRecipients(talker->Guid()).size();
            }
            return count;
        };
        const auto sing = [&room] {
            std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
            for (size_t i = 0; i < room.talkers.size(); i++) {
                auto &talker = *room.talkers[i];
                VoiceCrowdTest::Note(400.0 + 60.0 * static_cast<double>(i), talker.sequence, 2000.0, pcm.data());
                const auto packet = talker.uplink.Encode(pcm.data());
                talker.transport.Send(talker.sequence++, packet);
            }
        };
        int64_t formedMs = 0;
        int64_t servedMs = 0;
        bool holes       = false;
        int64_t nextMs   = Framework::Utils::Time::GetTime();
        // Everyone heard alone first: somebody who only starts has nothing to interrupt.
        room.PumpUntil([&] {
            if (Framework::Utils::Time::GetTime() >= nextMs) {
                nextMs += 20;
                sing();
            }
            return false;
        }, 500);
        EQUALS(alone(), room.talkers.size());
        const uint64_t idleTick = room.voice.GetCrowdStats().ticks;
        settings.enabled = true;
        room.voice.SetCrowdSettings(settings);
        room.PumpUntil([&] {
            const int64_t nowMs = Framework::Utils::Time::GetTime();
            if (nowMs >= nextMs) {
                nextMs += 20;
                sing();
            }
            const auto groups = room.voice.GetCrowdGroups();
            if (groups.empty()) {
                return false;
            }
            if (formedMs == 0) {
                formedMs = nowMs;
            }
            if (std::ranges::any_of(groups, [](const auto &group) {
                    return !group.listeners.empty();
                })) {
                servedMs = nowMs;
                return true;
            }
            holes = holes || alone() < room.talkers.size();
            return false;
        }, 3000);
        EQUALS(formedMs > 0 && servedMs > 0, true);
        EQUALS(holes, false);
        GREATEREQ(servedMs - formedMs, static_cast<int64_t>(Framework::Voice::kCrowdWarmUpMs) - 20);
        GREATER(room.voice.GetCrowdStats().ticks - idleTick, Framework::Voice::kCrowdWarmUpFrames);
        LESSER(alone(), room.talkers.size());
    });

    IT("relays a talker the mixer has yet to follow one by one, though a crowd is mixed already", {
        VoiceClassroomTest::Room room;
        EQUALS(room.Start(12), true);
        Framework::Voice::CrowdSettings settings;
        settings.talkers    = 4;
        settings.streams    = 4;
        settings.nearVoices = 2;
        room.voice.SetCrowdSettings(settings);
        uint64_t late = 0;
        const auto grouped = [&](bool served) {
            return std::ranges::any_of(room.voice.GetCrowdGroups(), [&](const auto &group) {
                return std::ranges::binary_search(group.members, late) == served && !group.listeners.empty();
            });
        };
        int64_t nextMs  = Framework::Utils::Time::GetTime();
        const auto pump = [&](const auto &until, int maxMs) {
            return room.PumpUntil([&] {
                if (Framework::Utils::Time::GetTime() >= nextMs) {
                    nextMs += 20;
                    std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                    for (size_t i = 0; i < room.talkers.size(); i++) {
                        auto &talker = *room.talkers[i];
                        VoiceCrowdTest::Note(400.0 + 60.0 * static_cast<double>(i), talker.sequence, 2000.0, pcm.data());
                        const auto packet = talker.uplink.Encode(pcm.data());
                        talker.transport.Send(talker.sequence++, packet);
                    }
                }
                return until();
            }, maxMs);
        };
        pump([&] {
            for (const auto &group : room.voice.GetCrowdGroups()) {
                late = group.listeners.empty() ? late : (group.members.front() == group.voice ? group.members.back() : group.members.front());
            }
            return late != 0;
        }, 3000);
        NEQUALS(late, uint64_t {0});
        // Out of every group, but heard as far as before.
        room.voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetTierRange(Framework::Voice::VoiceTier::Whisper, 50.0f);
            router.SetPlayerTier(late, Framework::Voice::VoiceTier::Whisper);
        });
        pump([&] {
            return !grouped(true) && grouped(false) && !room.voice.GetRelayRecipients(late).empty();
        }, 3000);
        EQUALS(grouped(false), true);
        EQUALS(room.voice.GetRelayRecipients(late).empty(), false);

        room.voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetPlayerTier(late, Framework::Voice::VoiceTier::Normal);
        });
        const int64_t backMs = Framework::Utils::Time::GetTime();
        int64_t servedMs     = 0;
        bool hole            = false;
        bool apart           = false;
        pump([&] {
            if (grouped(true)) {
                servedMs = Framework::Utils::Time::GetTime();
                return true;
            }
            hole = hole || room.voice.GetRelayRecipients(late).empty();
            // Only they wait: the others are not taken out of their mixes for them.
            apart = apart || !grouped(false);
            return false;
        }, 3000);
        GREATER(servedMs, int64_t {0});
        EQUALS(hole, false);
        EQUALS(apart, false);
        GREATEREQ(servedMs - backMs, static_cast<int64_t>(Framework::Voice::kCrowdWarmUpMs) - 20);
    });

    IT("tells every listener who talks in their mixes, and only what changed", {
        std::mt19937 random(11);
        Framework::Voice::CrowdTalkers talkers;
        // What each listener's client makes of what it was sent: player -> (voice, talks).
        std::map<uint64_t, std::map<uint64_t, std::pair<uint64_t, bool>>> clients;
        std::set<uint64_t> talking;
        VoiceCrowdTest::Groups groups;
        int wrong = 0;
        int idle  = 0;
        for (int step = 0; step < 400; step++) {
            for (int i = 0; i < 4; i++) {
                const uint64_t player = 1 + random() % 40;
                if (!talking.erase(player)) {
                    talking.insert(player);
                }
            }
            const bool still = step % 10 == 9;
            if (step % 5 == 0) {
                // Forty players cut up anew, each piece for some of twenty listeners. Sometimes nobody.
                groups.clear();
                std::vector<uint64_t> players(40);
                std::iota(players.begin(), players.end(), uint64_t {1});
                std::shuffle(players.begin(), players.end(), random);
                for (size_t at = 0; at + 1 < players.size() && step % 45 != 0;) {
                    const size_t size = std::min<size_t>(players.size() - at, 2 + random() % 7);
                    Framework::Voice::CrowdGroup group;
                    group.members.assign(players.begin() + static_cast<std::ptrdiff_t>(at), players.begin() + static_cast<std::ptrdiff_t>(at + size));
                    std::ranges::sort(group.members);
                    group.voice = group.members[random() % size];
                    for (uint64_t listener = 100; listener < 120; listener++) {
                        if (random() % 3 != 0) {
                            group.listeners.push_back(listener);
                        }
                    }
                    groups.push_back(group);
                    at += size;
                }
            }
            if (step % 37 == 0) {
                // Left, and back under the same GUID with a client that knows nothing.
                talkers.Forget(105);
                clients.erase(105);
            }

            const auto update = [&] {
                int sent = 0;
                talkers.Update(
                    groups,
                    [&](uint64_t player) {
                        return talking.contains(player);
                    },
                    [&](uint64_t listener, Framework::Networking::RPC::VoiceCrowdTalkers &changes) {
                        sent++;
                        MafiaNet::BitStream bs;
                        changes.Serialize(&bs, true);
                        Framework::Networking::RPC::VoiceCrowdTalkers read;
                        read.Serialize(&bs, false);
                        auto &client = clients[listener];
                        for (const uint64_t player : read.gone) {
                            wrong += client.erase(player) == 1 ? 0 : 1;
                        }
                        for (const auto &mix : read.mixes) {
                            client[mix.voice] = {mix.voice, mix.voiceTalks};
                            for (const uint64_t talker : mix.talkers) {
                                client[talker] = {mix.voice, true};
                            }
                        }
                    });
                return sent;
            };
            update();
            if (still) {
                idle += update();
            }

            for (uint64_t listener = 100; listener < 120; listener++) {
                std::map<uint64_t, std::pair<uint64_t, bool>> truth;
                for (const auto &group : groups) {
                    if (std::ranges::find(group.listeners, listener) == group.listeners.end()) {
                        continue;
                    }
                    truth[group.voice] = {group.voice, talking.contains(group.voice)};
                    for (const uint64_t member : group.members) {
                        if (member != group.voice && talking.contains(member)) {
                            truth[member] = {group.voice, true};
                        }
                    }
                }
                wrong += truth == clients[listener] ? 0 : 1;
            }
        }
        EQUALS(wrong, 0);
        EQUALS(idle, 0);
    });

    IT("tells of more people than one message holds in several, and leaves nobody out", {
        Framework::Voice::CrowdTalkers talkers;
        VoiceCrowdTest::Groups groups(1);
        for (uint64_t player = 1; player <= 9000; player++) {
            groups[0].members.push_back(player);
        }
        groups[0].voice     = 1;
        groups[0].listeners = {20000};
        std::set<uint64_t> known;
        int messages      = 0;
        const auto update = [&] {
            talkers.Update(
                groups,
                [](uint64_t) {
                    return true;
                },
                [&](uint64_t, Framework::Networking::RPC::VoiceCrowdTalkers &changes) {
                    messages++;
                    MafiaNet::BitStream bs;
                    changes.Serialize(&bs, true);
                    Framework::Networking::RPC::VoiceCrowdTalkers read;
                    read.Serialize(&bs, false);
                    for (const uint64_t player : read.gone) {
                        known.erase(player);
                    }
                    for (const auto &mix : read.mixes) {
                        known.insert(mix.voice);
                        known.insert(mix.talkers.begin(), mix.talkers.end());
                    }
                });
        };
        update();
        EQUALS(known.size(), size_t {9000});
        groups.clear();
        messages = 0;
        update();
        EQUALS(known.size(), size_t {0});
        EQUALS(messages, 3);
    });

    IT("forgets who talked in a mix when the client is on a new connection, however quickly it came", {
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        auto &listener = world.Listener();
        Framework::Networking::RPC::VoiceCrowdTalkers changes;
        changes.mixes = {{77, true, {78}}};
        EQUALS(world.PumpUntil([&] {
            listener.voice.OnCrowdTalkers(changes);
            return listener.voice.IsSpeakerTalking(78);
        }), true);

        // Out and back in to the same server without one update of the voice client in between.
        const auto port = world.server->GetPeer()->GetMyBoundAddress().GetPort();
        EQUALS(static_cast<bool>(listener.client->Disconnect()), true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        bool connected      = false;
        while (!connected && std::chrono::steady_clock::now() < deadline) {
            if (listener.client->GetConnectionState() == Framework::Networking::PeerState::DISCONNECTED) {
                static_cast<void>(listener.client->Connect("127.0.0.1", port, "", ""));
            }
            world.server->Update();
            world.server->DrainPackets();
            listener.client->Update();
            connected = listener.client->GetConnectionState() == Framework::Networking::PeerState::CONNECTED;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EQUALS(connected, true);
        // What the new connection says first is kept, whether or not an update came before it.
        changes.mixes = {{87, true, {88}}};
        listener.voice.OnCrowdTalkers(changes);
        listener.voice.Update();
        EQUALS(listener.voice.IsSpeakerTalking(78), false);
        EQUALS(listener.voice.IsSpeakerTalking(88), true);
    });

    IT("forgets who talked in a mix when it is shut down and started again", {
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        auto &listener = world.Listener();
        Framework::Networking::RPC::VoiceCrowdTalkers changes;
        changes.mixes = {{77, true, {78}}};
        EQUALS(world.PumpUntil([&] {
            listener.voice.OnCrowdTalkers(changes);
            return listener.voice.IsSpeakerTalking(78);
        }), true);
        listener.voice.Shutdown();
        EQUALS(listener.voice.Init(listener.client.get()), true);
        listener.voice.Update();
        EQUALS(listener.voice.IsSpeakerTalking(78), false);
    });

    IT("reads a talkers message that is cut short, or claims more than it holds, without inventing anyone", {
        Framework::Networking::RPC::VoiceCrowdTalkers sent;
        sent.gone  = {1, 2, 3};
        sent.mixes = {{10, true, {11, 12}}, {20, false, {21}}};
        MafiaNet::BitStream whole;
        sent.Serialize(&whole, true);
        for (unsigned int bytes = 0; bytes < whole.GetNumberOfBytesUsed(); bytes++) {
            MafiaNet::BitStream cut(whole.GetData(), bytes, true);
            Framework::Networking::RPC::VoiceCrowdTalkers read;
            read.Serialize(&cut, false);
            // Whatever was read is the start of what was sent.
            const auto starts = [](const std::vector<uint64_t> &part, const std::vector<uint64_t> &all) {
                return part.size() <= all.size() && std::equal(part.begin(), part.end(), all.begin());
            };
            EQUALS(starts(read.gone, sent.gone), true);
            LESSEREQ(read.mixes.size(), sent.mixes.size());
            for (size_t i = 0; i < std::min(read.mixes.size(), sent.mixes.size()); i++) {
                EQUALS(read.mixes[i].voice, sent.mixes[i].voice);
                EQUALS(read.mixes[i].voiceTalks, sent.mixes[i].voiceTalks);
                EQUALS(starts(read.mixes[i].talkers, sent.mixes[i].talkers), true);
            }
        }
        const std::array<unsigned char, 2> claims {0xFF, 0xFF};
        MafiaNet::BitStream lying(const_cast<unsigned char *>(claims.data()), 2, true);
        Framework::Networking::RPC::VoiceCrowdTalkers read;
        read.Serialize(&lying, false);
        EQUALS(read.gone.empty() && read.mixes.empty(), true);
    });

    // The mouths and icons a game draws come from these two calls: everyone who talks, whether alone or
    // in a mix, and nobody who does not, whoever a mix arrives as.
    IT("shows a client who talks in a crowd, mixed or not, and nobody who is silent", {
        VoiceClientTest::World world;
        EQUALS(world.Start(40, true), true);
        world.Listener().client->RegisterRPC<Framework::Networking::RPC::VoiceCrowdTalkers>([&](const Framework::Networking::RPC::VoiceCrowdTalkers &payload, MafiaNet::Packet *) {
            world.Listener().voice.OnCrowdTalkers(payload);
        });
        Framework::Voice::CrowdSettings settings;
        settings.talkers    = 6;
        settings.streams    = 6;
        settings.nearVoices = 6;
        world.voice.SetCrowdSettings(settings);

        const auto &listener = world.Listener().voice;
        const auto wrong     = [&](const std::set<size_t> &silent) {
            int count = 0;
            for (size_t i = 1; i < world.players.size(); i++) {
                const uint64_t guid = world.players[i]->Guid();
                const bool talks    = !silent.contains(i);
                count += listener.IsSpeakerTalking(guid) == talks && (listener.GetSpeakerLevel(guid) > 0.01f) == talks ? 0 : 1;
            }
            return count;
        };
        const auto served = [&] {
            size_t mixed = 0;
            for (const auto &group : world.voice.GetCrowdGroups()) {
                mixed += group.listeners.empty() ? 0 : group.members.size();
            }
            return mixed;
        };
        world.EveryoneTalks(true);
        EQUALS(world.PumpUntil([&] { return served() > 12 && wrong({}) == 0; }, 8000), true);

        // Whoever the mixes arrive as falls silent, and another member with them. The mixes go on.
        std::set<size_t> silent;
        const auto groups = world.voice.GetCrowdGroups();
        for (const auto &group : groups) {
            int quiet = group.listeners.empty() ? 2 : 0;
            for (size_t i = 1; i < world.players.size(); i++) {
                const uint64_t guid = world.players[i]->Guid();
                if (guid == group.voice || (quiet == 0 && std::ranges::binary_search(group.members, guid))) {
                    quiet += guid == group.voice ? 0 : 1;
                    silent.insert(i);
                    world.Talk(i, false);
                }
            }
        }
        GREATER(silent.size(), 3u);
        EQUALS(world.PumpUntil([&] { return wrong(silent) == 0; }, 5000), true);
        // And stays right, tables being rebuilt meanwhile.
        int mistaken = 0;
        std::map<size_t, int64_t> restingSince;
        int64_t longestRest = 0;
        world.PumpUntil([&] {
            const int64_t nowMs = Framework::Utils::Time::GetTime();
            for (size_t i = 1; i < world.players.size(); i++) {
                const uint64_t guid = world.players[i]->Guid();
                const bool talks    = !silent.contains(i);
                const bool moves    = listener.GetSpeakerLevel(guid) > 0.01f;
                mistaken += listener.IsSpeakerTalking(guid) != talks || (moves && !talks) ? 1 : 0;
                // A mouth may rest while its mix goes over to another player's name, as in any pause.
                if (talks && !moves) {
                    longestRest = std::max(longestRest, nowMs - restingSince.try_emplace(i, nowMs).first->second);
                }
                else {
                    restingSince.erase(i);
                }
            }
            return false;
        }, 1500);
        printf("   mistaken %d times, longest rest %lld ms\n", mistaken, static_cast<long long>(longestRest));
        EQUALS(mistaken, 0);
        LESSER(longestRest, int64_t {400});

        world.EveryoneTalks(false);
        EQUALS(world.PumpUntil([&] {
            for (size_t i = 1; i < world.players.size(); i++) {
                if (listener.IsSpeakerTalking(world.players[i]->Guid())) {
                    return false;
                }
            }
            return true;
        }, 5000), true);
    });

    // People walk: whoever is heard alone now is in a group a moment later, and back. Each voice is looked
    // for in every 20ms the listener's device plays, and the same walk without mixing says what this
    // machine does to it anyway. A voice that changes streams comes a frame or three later or sooner than
    // before, which is all that may be missing.
    IT("keeps every voice while a crowd walks about, in and out of its mixes", {
        struct Walk {
            size_t windows = 0; // of 20ms, for all voices
            size_t missing = 0;
            int longestMs  = 0;
            int switches   = 0; // from alone to mixed, or back
        };
        const auto walk = [](bool mixing) {
            constexpr int kTalkers = 40;
            constexpr int kFrames  = 450;
            Walk result;
            VoiceClassroomTest::Room room;
            if (!room.Start(kTalkers)) {
                return result;
            }
            Framework::Voice::CrowdSettings settings;
            settings.enabled    = mixing;
            settings.talkers    = 8;
            settings.streams    = 8; // the talkers are deaf: the only streams are the listener's
            settings.nearVoices = 8;
            room.voice.SetCrowdSettings(settings);
            const auto place = [&](double seconds) {
                room.voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                    for (size_t i = 0; i < room.talkers.size(); i++) {
                        // Round the listener at a walk or a run, nearer and farther as they go.
                        const double phase  = static_cast<double>(i) * 0.7;
                        const double radius = 7.0 + 5.0 * std::sin(0.8 * seconds + phase * 2.3);
                        const double angle  = phase + (i % 2 == 0 ? 0.4 : -0.3) * seconds;
                        router.SetPlayerPosition(room.talkers[i]->Guid(), glm::vec3(static_cast<float>(radius * std::cos(angle)), 0.0f, static_cast<float>(radius * std::sin(angle))));
                    }
                });
            };
            place(0.0);

            // Whole periods in 20ms, so that no voice shows in another's window.
            const auto hz = [](size_t talker) {
                return 300.0 + static_cast<double>(talker) * 100.0;
            };
            std::atomic<bool> stop {false};
            const auto start     = std::chrono::steady_clock::now();
            const auto elapsedMs = [start] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            };
            std::vector<std::thread> machines;
            for (size_t machine = 0; machine < 4; machine++) {
                machines.emplace_back([&, machine] {
                    std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                    for (int next = 0; next < kFrames;) {
                        for (; next < kFrames && next * 20 <= elapsedMs(); next++) {
                            for (size_t i = machine; i < room.talkers.size(); i += 4) {
                                VoiceCrowdTest::Note(hz(i), next, 1500.0, pcm.data());
                                auto &talker          = *room.talkers[i];
                                const auto packet     = talker.uplink.Encode(pcm.data());
                                const uint16_t number = talker.sequence++;
                                if (!packet.empty()) {
                                    talker.transport.Send(number, packet);
                                }
                            }
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                });
            }
            std::vector<float> heard;
            std::thread device([&] {
                for (int64_t played = 0; !stop;) {
                    for (const int64_t due = elapsedMs() * 48; due - played >= 480; played += 480) {
                        std::vector<float> block(480, 0.0f);
                        room.listener.streams.Render(480, Framework::Utils::Time::GetTime(), [&](uint64_t, const int16_t *pcm, uint32_t count, uint32_t offset) {
                            for (uint32_t at = 0; at < count; at++) {
                                block[offset + at] += pcm[at];
                            }
                        });
                        heard.insert(heard.end(), block.begin(), block.end());
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            });

            std::vector<int> alone(room.talkers.size(), -1);
            room.PumpUntil([&] {
                place(static_cast<double>(elapsedMs()) / 1000.0);
                for (size_t i = 0; i < room.talkers.size(); i++) {
                    const int now = room.voice.GetRelayRecipients(room.talkers[i]->Guid()).empty() ? 0 : 1;
                    result.switches += alone[i] >= 0 && alone[i] != now ? 1 : 0;
                    alone[i] = now;
                }
                return false;
            }, kFrames * 20 - 200);
            stop = true;
            for (std::thread &machine : machines) {
                machine.join();
            }
            device.join();

            constexpr size_t kWindow = 960;
            for (size_t i = 0; i < room.talkers.size(); i++) {
                int gapMs = 0;
                for (size_t at = kWindow * 100; at + kWindow <= heard.size(); at += kWindow) {
                    const double amount = VoiceCrowdTest::Amount(std::vector<float>(heard.begin() + static_cast<std::ptrdiff_t>(at), heard.begin() + static_cast<std::ptrdiff_t>(at + kWindow)), hz(i));
                    result.windows++;
                    gapMs = amount < 500.0 ? gapMs + 20 : 0;
                    result.missing += gapMs > 0 ? 1 : 0;
                    result.longestMs = std::max(result.longestMs, gapMs);
                }
            }
            printf("   %s: %d switches, %zu windows, %zu missing, longest %d ms\n", mixing ? "mixed" : "alone", result.switches, result.windows, result.missing, result.longestMs);
            return result;
        };
        const Walk control = walk(false);
        const Walk mixed   = walk(true);
        GREATER(control.windows, size_t {8000});
        GREATER(mixed.windows, size_t {8000});
        GREATER(mixed.switches, 60);
        LESSER(mixed.missing, mixed.windows / 12 + control.missing * 2);
        LESSER(mixed.longestMs, 300 + control.longestMs * 2);
    });

    // More talkers than any limit there ever was, through the shipped server and client, most of them
    // in groups: everyone's note must be in what the listener's device plays.
    IT("lets a listener hear all sixty people of a crowd over a real connection, grouped", {
        constexpr int kTalkers = 60;
        VoiceClassroomTest::Room room;
        EQUALS(room.Start(kTalkers), true);
        Framework::Voice::CrowdSettings settings;
        settings.talkers    = 8;
        settings.streams    = 8; // the talkers are deaf: the only streams are the listener's
        settings.nearVoices = 8;
        room.voice.SetCrowdSettings(settings);
        // One of them muted by the listener, one by the server.
        const size_t mutedHere  = 40;
        const size_t mutedThere = 45;
        room.voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetLocalMute(room.listener.Guid(), room.talkers[mutedHere]->Guid(), true);
            router.SetPlayerMuted(room.talkers[mutedThere]->Guid(), true);
        });

        const auto hz = [](size_t talker) {
            return 300.0 + static_cast<double>(talker) * 50.0;
        };
        constexpr int kFrames = 250;
        std::atomic<bool> stop {false};
        std::vector<std::thread> machines;
        const auto start = std::chrono::steady_clock::now();
        for (size_t machine = 0; machine < 4; machine++) {
            machines.emplace_back([&, machine] {
                std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                for (int next = 0; next < kFrames && !stop;) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
                    for (; next < kFrames && next * 20 <= elapsed; next++) {
                        for (size_t i = machine; i < room.talkers.size(); i += 4) {
                            VoiceCrowdTest::Note(hz(i), next, 1500.0, pcm.data());
                            auto &talker      = *room.talkers[i];
                            const auto packet = talker.uplink.Encode(pcm.data());
                            const uint16_t number = talker.sequence++;
                            if (!packet.empty()) {
                                talker.transport.Send(number, packet);
                            }
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            });
        }

        std::vector<float> heard;
        std::set<uint64_t> voices;
        std::thread device([&] {
            int64_t played = 0;
            while (!stop) {
                const int64_t due = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() * 48;
                while (due - played >= 480) {
                    const bool measured = played >= 48 * 2000;
                    std::vector<float> block(480, 0.0f);
                    room.listener.streams.Render(480, Framework::Utils::Time::GetTime(), [&](uint64_t voice, const int16_t *pcm, uint32_t count, uint32_t offset) {
                        if (measured) {
                            voices.insert(voice);
                        }
                        for (uint32_t at = 0; at < count; at++) {
                            block[offset + at] += pcm[at];
                        }
                    });
                    if (measured) {
                        heard.insert(heard.end(), block.begin(), block.end());
                    }
                    played += 480;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        VoiceCrowdTest::Groups groups;
        room.PumpUntil([&] {
            // The most there were: on a slow machine the talkers are done before this is.
            if (auto now = room.voice.GetCrowdGroups(); now.size() >= groups.size()) {
                groups = std::move(now);
            }
            return false;
        }, kFrames * 20);
        stop = true;
        for (std::thread &machine : machines) {
            machine.join();
        }
        device.join();

        GREATER(groups.size(), 3u);
        LESSER(voices.size(), 40u);
        int missing = 0;
        for (size_t i = 0; i < room.talkers.size(); i++) {
            const double amount = VoiceCrowdTest::Amount(heard, hz(i));
            if (i == mutedHere || i == mutedThere) {
                LESSER(amount, 150.0);
            }
            else {
                missing += amount > 500.0 ? 0 : 1;
            }
        }
        EQUALS(missing, 0);
    });
});
