/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/network_client.h"
#include "networking/network_server.h"
#include "utils/time.h"
#include "voice/client/spatial_mix.h"
#include "voice/client/voice_streams.h"
#include "voice/client/voice_transport.h"
#include "voice/client/voice_uplink.h"
#include "voice/server/voice_server.h"
#include "voice/voice_config.h"
#include "voice_stream_ut.h"

#include <glm/glm.hpp>
#include <mafianet/message_identifiers.h>
#include <mafianet/types.h>
#include <mafianet/voice.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

namespace VoiceClassroomTest {
    // One player's voice, as VoiceClient wires it: the real encoder and the real transport on a
    // real connection.
    struct Player {
        std::unique_ptr<Framework::Networking::NetworkClient> client = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceTransport transport {streams};
        Framework::Voice::VoiceUplink uplink;
        uint16_t sequence = 0;

        uint64_t Guid() const {
            return static_cast<uint64_t>(MafiaNet::ToPeerGuid(client->GetPeer()->GetMyGUID()));
        }
    };

    // A real server with the real voice relay, and a room of players around one listener, over
    // loopback. Everything between a talker's microphone samples and the listener's speaker
    // samples is the shipped code; only the devices are missing.
    class Room final {
      public:
        std::unique_ptr<Framework::Networking::NetworkServer> server = std::make_unique<Framework::Networking::NetworkServer>();
        Framework::Voice::VoiceServer voice;
        std::vector<std::unique_ptr<Player>> talkers;
        Player listener;

        bool Start(int talkerCount) {
            Framework::Networking::AdmissionSettings admission;
            admission.pendingConnections           = 128;
            admission.pendingConnectionsPerAddress = 128;
            admission.sessionTimeoutMs             = 20000;

            int32_t port = 0;
            std::mt19937 random(static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count()));
            for (int attempt = 0; attempt < 8 && port == 0; ++attempt) {
                port = 42000 + static_cast<int32_t>(random() % 20000);
                if (!server->Init("127.0.0.1", port, talkerCount + 1, "", admission)) {
                    server = std::make_unique<Framework::Networking::NetworkServer>();
                    port   = 0;
                }
            }
            if (port == 0) {
                return false;
            }
            server->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
            if (!voice.Init(server.get())) {
                return false;
            }

            for (int i = 0; i < talkerCount; i++) {
                talkers.push_back(std::make_unique<Player>());
            }
            std::vector<Player *> everyone {&listener};
            for (auto &talker : talkers) {
                everyone.push_back(talker.get());
            }

            for (Player *player : everyone) {
                player->client->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
                player->client->SetOnPlayerConnectedCallback([this](MafiaNet::Packet *) {
                    _connected++;
                });
                if (!player->client->Connect("127.0.0.1", port, "", "")) {
                    return false;
                }
            }
            if (!PumpUntil([&] {
                    return _connected == static_cast<int>(everyone.size());
                })) {
                return false;
            }

            // A class: the listener at the back, everyone else in rows within earshot.
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.SetPlayerPosition(listener.Guid(), glm::vec3(0, 0, 0));
                for (size_t i = 0; i < talkers.size(); i++) {
                    router.SetPlayerPosition(talkers[i]->Guid(), glm::vec3(static_cast<float>(i % 8) - 3.5f, 0, 1.0f + static_cast<float>(i / 8)));
                    // The talkers are here to be heard. Relaying forty of them to each other is
                    // sixteen hundred streams through one process, which measures the machine
                    // running the test and not what the listener is sent.
                    router.SetPlayerDeaf(talkers[i]->Guid(), true);
                }
            });

            for (Player *player : everyone) {
                player->client->GetPeer()->AttachPlugin(&player->transport);
                player->transport.Open(player->client->GetPeer()->GetGUIDFromIndex(0), player->client->GetPeer()->GetMyGUID());
            }
            return true;
        }

        void Pump() {
            server->Update();
            server->DrainPackets();
            voice.Update();
            listener.client->Update();
            for (auto &talker : talkers) {
                talker->client->Update();
            }
        }

        template <typename Condition>
        bool PumpUntil(Condition condition, int maxMs = 20000) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
            while (std::chrono::steady_clock::now() < deadline) {
                Pump();
                if (condition()) {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return false;
        }

        // Everyone for whom `speaking(talker, frame)` holds speaks, a frame every 20ms for
        // `frames` frames, while the listener's device plays. Returns the milliseconds of audio the
        // listener's device was given of each talker, by guid, from `measureFromFrame` on.
        template <typename Speaking>
        std::unordered_map<uint64_t, int64_t> Speak(int frames, int measureFromFrame, Speaking speaking) {
            std::unordered_map<uint64_t, int64_t> heardSamples;
            std::atomic<bool> stop {false};
            std::atomic<bool> measuring {false};

            // The listener's playback device: its own thread, its own clock, an odd block size.
            std::thread device([&] {
                const auto start = std::chrono::steady_clock::now();
                int64_t played   = 0;
                while (!stop) {
                    const int64_t due = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count() * Framework::Voice::kSampleRate / 1000000;
                    while (due - played >= 441) {
                        const bool count = measuring;
                        listener.streams.Render(441, Framework::Utils::Time::GetTime(), [&](uint64_t speaker, const int16_t *, uint32_t samples, uint32_t) {
                            if (count) {
                                heardSamples[speaker] += samples;
                            }
                        });
                        played += 441;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
            });

            // The talkers' machines: a few threads, each encoding and sending for its share of the
            // room, since forty Opus encoders are more than this one thread's work.
            constexpr size_t kMachines = 4;
            const auto start           = std::chrono::steady_clock::now();
            std::vector<std::thread> machines;
            for (size_t machine = 0; machine < kMachines; machine++) {
                machines.emplace_back([&, machine] {
                    std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                    for (int next = 0; next < frames;) {
                        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
                        for (; next < frames && next * 20 <= elapsed; next++) {
                            for (size_t i = machine; i < talkers.size(); i += kMachines) {
                                Player &talker          = *talkers[i];
                                const uint16_t sequence = talker.sequence++;
                                std::span<const uint8_t> packet;
                                if (speaking(i, next)) {
                                    VoiceStreamTest::Voice(next + static_cast<int64_t>(i) * 7, pcm.data());
                                    packet = talker.uplink.Encode(pcm.data());
                                }
                                else {
                                    packet = talker.uplink.Close();
                                }
                                if (!packet.empty()) {
                                    talker.transport.Send(sequence, packet);
                                }
                            }
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                });
            }

            PumpUntil(
                [&] {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
                    measuring          = elapsed >= static_cast<int64_t>(measureFromFrame) * 20;
                    return false;
                },
                frames * 20 + 600);
            for (std::thread &machine : machines) {
                machine.join();
            }

            stop = true;
            device.join();

            std::unordered_map<uint64_t, int64_t> heardMs;
            for (const auto &[speaker, samples] : heardSamples) {
                heardMs[speaker] = samples * 1000 / Framework::Voice::kSampleRate;
            }
            return heardMs;
        }

        ~Room() {
            for (auto &talker : talkers) {
                talker->transport.Close();
                talker->client->GetPeer()->DetachPlugin(&talker->transport);
            }
            listener.transport.Close();
            if (listener.client->GetPeer() != nullptr) {
                listener.client->GetPeer()->DetachPlugin(&listener.transport);
            }
            voice.Shutdown();
            talkers.clear();
            listener.client.reset();
            server->Shutdown();
        }

      private:
        std::atomic<int> _connected {0};
    };

    // A relay frame as it reaches a client's plugin.
    inline std::vector<unsigned char> RelayFrame(uint64_t origin, uint16_t sequence, const uint8_t *payload, size_t length, uint8_t version = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION) {
        std::vector<unsigned char> frame(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + length, 0);
        frame[0]                                       = ID_RAKVOICE_RELAY_DATA;
        frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = version;
        std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &origin, sizeof(origin));
        std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &sequence, sizeof(sequence));
        if (length > 0) {
            std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, payload, length);
        }
        return frame;
    }

    inline MafiaNet::PluginReceiveResult Deliver(Framework::Voice::VoiceTransport &transport, std::vector<unsigned char> &frame, uint64_t from) {
        MafiaNet::Packet packet {};
        packet.data    = frame.data();
        packet.length  = static_cast<unsigned int>(frame.size());
        packet.guid.g  = from;
        return transport.OnReceiveNetworkThread(&packet);
    }
} // namespace VoiceClassroomTest

// The report that started this: in a class, a listener heard the teacher and heard the students in
// pieces, and which students depended on who was listening. A client had six mixer slots, then
// thirty, then RakVoice's thirty-two decoders; whoever did not fit was cut, mid-word, for as long
// as others kept talking. A client now holds one stream per speaker it is sent, with no number
// anywhere, and these tests are the proof that keeps it so.
MODULE(voice_classroom, {
    constexpr uint64_t kServer = 900;
    constexpr uint64_t kSelf   = 901;

    // 20ms of the test voice from `speaker`, as a relay frame's payload.
    const auto encode = [](Framework::Voice::VoiceUplink &uplink, int64_t frame) {
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        VoiceStreamTest::Voice(frame, pcm.data());
        const auto packet = uplink.Encode(pcm.data());
        return std::vector<uint8_t>(packet.begin(), packet.end());
    };

    IT("plays a hundred speakers at once, each whole, with no slot to compete for", {
        constexpr int kSpeakers = 100;
        constexpr int kFrames   = 150;
        Framework::Voice::VoiceStreams streams;
        std::vector<std::unique_ptr<Framework::Voice::VoiceUplink>> uplinks;
        for (int i = 0; i < kSpeakers; i++) {
            uplinks.push_back(std::make_unique<Framework::Voice::VoiceUplink>());
        }

        std::unordered_map<uint64_t, int> heard;
        for (int frame = 0; frame < kFrames + 10; frame++) {
            const int64_t now = frame * 20;
            if (frame < kFrames) {
                for (int i = 0; i < kSpeakers; i++) {
                    const auto packet = encode(*uplinks[i], frame + i);
                    streams.Push(1000 + i, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), now);
                }
            }
            else if (frame == kFrames) {
                for (int i = 0; i < kSpeakers; i++) {
                    const auto marker = uplinks[i]->Close();
                    streams.Push(1000 + i, static_cast<uint16_t>(frame), marker.data(), static_cast<uint32_t>(marker.size()), now);
                }
            }
            streams.Render(Framework::Voice::kFrameSamples, now + 7, [&](uint64_t speaker, const int16_t *, uint32_t count, uint32_t) {
                heard[speaker] += count == Framework::Voice::kFrameSamples ? 1 : 0;
            });
        }

        EQUALS(streams.Count(), static_cast<size_t>(kSpeakers));
        EQUALS(heard.size(), static_cast<size_t>(kSpeakers));
        int fewest = kFrames;
        for (const auto &[speaker, frames] : heard) {
            fewest = std::min(fewest, frames);
        }
        EQUALS(fewest, kFrames);
        EQUALS(streams.Totals().concealed, 0ull);
    });

    IT("hands a device its audio in whatever block size it asks for, without losing a sample", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        for (int frame = 0; frame < 100; frame++) {
            const auto packet = encode(uplink, frame);
            streams.Push(7, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), frame);
        }
        const auto marker = uplink.Close();
        streams.Push(7, 100, marker.data(), static_cast<uint32_t>(marker.size()), 100);

        // Everything is already waiting; the device takes it in blocks of 441, 1024 and 37.
        uint64_t samples = 0;
        bool inside      = true;
        int64_t now      = 200;
        for (int block = 0; block < 400; block++) {
            const uint32_t size = block % 3 == 0 ? 441u : (block % 3 == 1 ? 1024u : 37u);
            streams.Render(size, now, [&](uint64_t, const int16_t *, uint32_t count, uint32_t offset) {
                samples += count;
                inside = inside && offset + count <= size;
            });
            now += 5;
        }

        EQUALS(samples, static_cast<uint64_t>(100u * Framework::Voice::kFrameSamples));
        EQUALS(inside, true);
        EQUALS(streams.Totals().decoded, 100ull);
    });

    IT("forgets a speaker two seconds after their last packet, and not before", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        const auto packet = encode(uplink, 0);
        streams.Push(7, 0, packet.data(), static_cast<uint32_t>(packet.size()), 1000);
        streams.Push(8, 0, packet.data(), static_cast<uint32_t>(packet.size()), 2500);

        std::vector<uint64_t> released;
        streams.ReleaseSilent(1000 + Framework::Voice::kSpeakerSilenceTimeoutMs, released);
        EQUALS(released.empty(), true);
        streams.ReleaseSilent(1001 + Framework::Voice::kSpeakerSilenceTimeoutMs, released);
        EQUALS(released.size(), static_cast<size_t>(1));
        EQUALS(released[0], 7ull);
        EQUALS(streams.Count(), static_cast<size_t>(1));

        streams.Remove(8);
        EQUALS(streams.Count(), static_cast<size_t>(0));
    });

    IT("reports a speaker as talking from their audio, not from a pause marker", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        const uint8_t marker[] = {0xF8};

        // A marker from someone unheard makes no stream.
        streams.Push(7, 0, marker, 1, 1000);
        EQUALS(streams.Count(), static_cast<size_t>(0));
        EQUALS(streams.HasSpoken(7, 1000, 700), false);

        const auto packet = encode(uplink, 0);
        streams.Push(7, 1, packet.data(), static_cast<uint32_t>(packet.size()), 1020);
        EQUALS(streams.HasSpoken(7, 1100, 700), true);
        streams.Push(7, 2, marker, 1, 1600);
        // Played out: audio still waiting would keep them talking whatever the clock says.
        for (int frame = 0; frame < 10; frame++) {
            streams.Render(Framework::Voice::kFrameSamples, 1640 + frame * 20, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
        }
        EQUALS(streams.HasSpoken(7, 1719, 700), true);
        EQUALS(streams.HasSpoken(7, 1720, 700), false);
    });

    IT("mixes a placed speaker, and plays an unplaced one out in silence", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::SpatialMix mix;
        // Not `near` and `far`: <windows.h> defines both away.
        Framework::Voice::VoiceUplink inEarshot, unplaced, outOfRange;
        int64_t _now       = 1000;
        uint16_t _sequence = 0;
        const auto peak    = [&](bool nearPlaced) {
            Framework::Voice::ListenerTransform listener;
            std::vector<Framework::Voice::SpeakerPlacement> placed;
            if (nearPlaced) {
                placed.push_back({7, glm::vec3(0, 0, -1), 15.0f});
            }
            // In the world, and out of their own range.
            placed.push_back({9, glm::vec3(0, 0, -40), 15.0f});
            mix.Publish(listener, placed.data(), placed.size());

            float loudest = 0.0f;
            for (int frame = 0; frame < 50; frame++) {
                for (auto &[speaker, uplink] : std::initializer_list<std::pair<uint64_t, Framework::Voice::VoiceUplink *>> {{7, &inEarshot}, {8, &unplaced}, {9, &outOfRange}}) {
                    const auto packet = encode(*uplink, frame);
                    streams.Push(speaker, static_cast<uint16_t>(_sequence + frame), packet.data(), static_cast<uint32_t>(packet.size()), _now);
                }
                std::array<float, Framework::Voice::kFrameSamples * 2> out {};
                mix.Render(streams, out.data(), Framework::Voice::kFrameSamples, _now + 7);
                for (const float sample : out) {
                    loudest = std::max(loudest, std::abs(sample));
                }
                _now += 20;
            }
            _sequence += 50;
            return loudest;
        };

        GREATER(peak(true), 0.05f);
        // Nobody placed in earshot: silence out, and nothing left piling up behind it.
        EQUALS(peak(false), 0.0f);
        EQUALS(streams.Count(), static_cast<size_t>(3));
        LESSEREQ(streams.Totals().late, 0ull);
        GREATEREQ(streams.Totals().decoded, static_cast<uint64_t>(3 * 95));
    });

    IT("muffles an occluded speaker from the first word, and from the first one after a pause", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::SpatialMix mix;
        Framework::Voice::VoiceUplink uplink;
        int64_t _now       = 1000;
        uint16_t _sequence = 0;
        int64_t _sample    = 0;
        const auto place   = [&](float occlusion) {
            const Framework::Voice::SpeakerPlacement placed {7, glm::vec3(0, 0, -1), 15.0f, occlusion};
            mix.Publish({}, &placed, 1);
        };
        // Runs 20ms at a time and returns the loudest sample there was. The note is steady, so
        // that how loud it is depends on nothing but the occlusion.
        const auto run = [&](int frames, bool talking) {
            float loudest = 0.0f;
            for (int frame = 0; frame < frames; frame++) {
                if (talking) {
                    std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                    for (int16_t &sample : pcm) {
                        sample = static_cast<int16_t>(12000.0 * std::sin(6.283185307 * 1000.0 * static_cast<double>(_sample++) / Framework::Voice::kSampleRate));
                    }
                    const auto packet = uplink.Encode(pcm.data());
                    streams.Push(7, _sequence++, packet.data(), static_cast<uint32_t>(packet.size()), _now);
                }
                else if (frame == 0) {
                    const auto marker = uplink.Close();
                    streams.Push(7, _sequence++, marker.data(), static_cast<uint32_t>(marker.size()), _now);
                }
                std::array<float, Framework::Voice::kFrameSamples * 2> out {};
                mix.Render(streams, out.data(), Framework::Voice::kFrameSamples, _now + 7);
                for (const float sample : out) {
                    loudest = std::max(loudest, std::abs(sample));
                }
                _now += 20;
            }
            return loudest;
        };

        place(1.0f);
        const float firstWord = run(25, true);
        // The wall goes, and stands again before they next say anything.
        place(0.0f);
        run(25, true);
        const float clear = run(25, true);
        run(25, false);
        const float silence = run(1, false);
        place(1.0f);
        const float afterPause = run(25, true);
        // The device stops between two words, and the wall goes up before it starts again.
        place(0.0f);
        run(25, true);
        mix.Reset();
        place(1.0f);
        const float afterStop = run(25, true);

        GREATER(clear, 0.05f);
        EQUALS(silence, 0.0f);
        GREATER(firstWord, 0.0f);
        LESSER(firstWord, clear / 5.0f);
        GREATER(afterPause, 0.0f);
        LESSER(afterPause, clear / 5.0f);
        GREATER(afterStop, 0.0f);
        LESSER(afterStop, clear / 5.0f);
    });

    IT("muffles the first word after a pause too short to leave a whole block silent", {
        // A device that asks for more than a frame at a time: 960 samples of speech, 960 of
        // silence, and speech again leave some audio in each of the blocks they fall in.
        constexpr uint32_t kBlock = 1024;
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::SpatialMix mix;
        Framework::Voice::VoiceUplink uplink;
        int64_t _now       = 1000;
        uint16_t _sequence = 0;
        int64_t _sample    = 0;
        const auto place   = [&](float occlusion) {
            const Framework::Voice::SpeakerPlacement placed {7, glm::vec3(0, 0, -1), 15.0f, occlusion};
            mix.Publish({}, &placed, 1);
        };
        const auto say = [&] {
            std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
            for (int16_t &sample : pcm) {
                sample = static_cast<int16_t>(12000.0 * std::sin(6.283185307 * 1000.0 * static_cast<double>(_sample++) / Framework::Voice::kSampleRate));
            }
            const auto packet = uplink.Encode(pcm.data());
            streams.Push(7, _sequence++, packet.data(), static_cast<uint32_t>(packet.size()), _now);
        };
        // The samples of one ear, a block at a time.
        std::vector<float> ear;
        const auto play = [&](int blocks) {
            for (int block = 0; block < blocks; block++) {
                std::array<float, kBlock * 2> out {};
                mix.Render(streams, out.data(), kBlock, _now + 7);
                for (uint32_t i = 0; i < kBlock; i++) {
                    ear.push_back(out[i * 2]);
                }
            }
        };

        // A sentence, and the wall going up in the block its last word ends in.
        place(0.0f);
        for (int frame = 0; frame < 20; frame++) {
            say();
        }
        const auto marker = uplink.Close();
        streams.Push(7, _sequence++, marker.data(), static_cast<uint32_t>(marker.size()), _now);
        size_t blocks = 0;
        while (blocks < 60 && (ear.size() < kBlock || ear.back() != 0.0f || blocks < 5)) {
            play(1);
            blocks++;
        }
        const float clear = *std::max_element(ear.begin(), ear.end());
        const size_t ends = ear.size();
        place(1.0f);
        for (int frame = 0; frame < 20; frame++) {
            say();
        }
        play(15);
        size_t resumes = ends;
        while (resumes < ear.size() && ear[resumes] == 0.0f) {
            resumes++;
        }
        const float word = *std::max_element(ear.begin() + static_cast<std::ptrdiff_t>(ends), ear.end());

        GREATER(clear, 0.05f);
        // Or this is the test above again: no block between the two sentences was silent throughout.
        LESSER(resumes - ends, static_cast<size_t>(kBlock));
        GREATER(word, 0.0f);
        LESSER(word, clear / 5.0f);
    });

    IT("mixes against the world as it was published, while the game publishes the next ones", {
        // The device thread is in the middle of a block for as long as it likes; the game thread
        // goes on publishing worlds of other sizes. Under a sanitizer, a block mixed against
        // storage the game thread has since replaced is a report.
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::SpatialMix mix;
        // One world before the device asks, so the first block has speaker 7 whenever the game
        // thread gets going.
        const Framework::Voice::SpeakerPlacement first {7, glm::vec3(0, 0, -1), 15.0f};
        mix.Publish({}, &first, 1);
        std::atomic<bool> stop {false};
        std::thread game([&] {
            std::vector<Framework::Voice::SpeakerPlacement> placed;
            for (int round = 0; !stop; round++) {
                placed.clear();
                for (int i = 0; i < 1 + (round * 37) % 200; i++) {
                    placed.push_back({static_cast<uint64_t>(7 + i), glm::vec3(0, 0, -1), 15.0f});
                }
                mix.Publish({}, placed.data(), placed.size());
            }
        });

        Framework::Voice::VoiceUplink uplink;
        float loudest = 0.0f;
        for (int frame = 0; frame < 200; frame++) {
            const auto packet = encode(uplink, frame);
            streams.Push(7, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), frame * 20);
            std::array<float, Framework::Voice::kFrameSamples * 2> out {};
            mix.Render(streams, out.data(), Framework::Voice::kFrameSamples, frame * 20 + 7);
            for (const float sample : out) {
                loudest = std::max(loudest, std::abs(sample));
            }
        }
        stop = true;
        game.join();

        // Speaker 7 is in every world published, so is heard whichever one a block met.
        GREATER(loudest, 0.05f);
        LESSEREQ(loudest, 1.0f);
    });

    IT("makes no speaker of a frame that arrives after its session closed", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        const auto packet = encode(uplink, 0);
        streams.Push(7, 0, packet.data(), static_cast<uint32_t>(packet.size()), 1000);
        EQUALS(streams.Count(), static_cast<size_t>(1));

        streams.Stop();
        EQUALS(streams.Count(), static_cast<size_t>(0));
        // What the network thread was still carrying when the session went.
        streams.Push(8, 0, packet.data(), static_cast<uint32_t>(packet.size()), 1001);
        EQUALS(streams.Count(), static_cast<size_t>(0));
        EQUALS(streams.HasSpoken(8, 1002, 700), false);

        streams.Start();
        streams.Push(9, 0, packet.data(), static_cast<uint32_t>(packet.size()), 2000);
        EQUALS(streams.Count(), static_cast<size_t>(1));
    });

    IT("hands out whole frames again once realigned after a device's odd blocks", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        for (int frame = 0; frame < 30; frame++) {
            const auto packet = encode(uplink, frame);
            streams.Push(7, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), frame);
        }

        // A device that takes 441 samples at a time leaves the speaker part-way through a frame.
        for (int block = 0; block < 5; block++) {
            streams.Render(441, 100, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
        }
        streams.Realign();

        int whole = 0, pieces = 0;
        for (int frame = 0; frame < 10; frame++) {
            streams.Render(Framework::Voice::kFrameSamples, 200, [&](uint64_t, const int16_t *, uint32_t count, uint32_t offset) {
                whole += (count == Framework::Voice::kFrameSamples && offset == 0) ? 1 : 0;
                pieces++;
            });
        }
        EQUALS(whole, 10);
        EQUALS(pieces, 10);
    });

    IT("drops a speaker's backlog down to their newest audio, and nothing of a speaker with less", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink stalled, newcomer;
        // Sixty frames came for one speaker while nothing played; five for one who just began.
        for (int frame = 0; frame < 60; frame++) {
            const auto packet = encode(stalled, frame);
            streams.Push(7, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), 1000);
        }
        for (int frame = 0; frame < 5; frame++) {
            const auto packet = encode(newcomer, frame);
            streams.Push(8, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), 1000);
        }

        streams.DropBacklog(10, 1100);

        std::unordered_map<uint64_t, int> heard;
        for (int frame = 0; frame < 40; frame++) {
            streams.Render(Framework::Voice::kFrameSamples, 1100 + frame * 20, [&](uint64_t speaker, const int16_t *, uint32_t, uint32_t) {
                heard[speaker]++;
            });
        }
        // About the ten kept and a short concealed tail, not the sixty.
        GREATEREQ(heard[7], 8);
        LESSEREQ(heard[7], 18);
        // All five, and the same tail.
        GREATEREQ(heard[8], 5);
        LESSEREQ(heard[8], 12);
        EQUALS(streams.Has(7), true);
        EQUALS(streams.Has(99), false);
    });

    IT("reports a speaker as talking for as long as their audio is still waiting to be played", {
        // A relay burst hands over more audio than the hold covers, all at one moment.
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        for (int frame = 0; frame < 60; frame++) {
            const auto packet = encode(uplink, frame);
            streams.Push(7, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), 1000);
        }

        // 800ms on, past the 700ms hold, with 20 of the 60 frames still to come out.
        for (int frame = 0; frame < 40; frame++) {
            streams.Render(Framework::Voice::kFrameSamples, 1000 + frame * 20, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
        }
        EQUALS(streams.HasSpoken(7, 1800, 700), true);

        // Played out, and they are not.
        for (int frame = 40; frame < 80; frame++) {
            streams.Render(Framework::Voice::kFrameSamples, 1000 + frame * 20, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
        }
        EQUALS(streams.HasSpoken(7, 2600, 700), false);
    });

    IT("takes a relayed frame from the server on the network thread, and nothing else", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceTransport transport(streams);
        Framework::Voice::VoiceUplink uplink;
        const auto audio = encode(uplink, 0);

        // Closed: the frame is ours to drop, and is dropped.
        auto frame = VoiceClassroomTest::RelayFrame(7, 0, audio.data(), audio.size());
        EQUALS(VoiceClassroomTest::Deliver(transport, frame, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        EQUALS(streams.Count(), static_cast<size_t>(0));

        MafiaNet::RakNetGUID server, self;
        server.g = kServer;
        self.g   = kSelf;
        transport.Open(server, self);

        // From someone who is not the server.
        EQUALS(VoiceClassroomTest::Deliver(transport, frame, 555), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        // Our own voice, relayed back.
        auto own = VoiceClassroomTest::RelayFrame(kSelf, 0, audio.data(), audio.size());
        EQUALS(VoiceClassroomTest::Deliver(transport, own, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        // Another version of the format, a header with nothing after it, and no origin.
        auto versioned = VoiceClassroomTest::RelayFrame(7, 0, audio.data(), audio.size(), 3);
        EQUALS(VoiceClassroomTest::Deliver(transport, versioned, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        auto empty = VoiceClassroomTest::RelayFrame(7, 0, nullptr, 0);
        EQUALS(VoiceClassroomTest::Deliver(transport, empty, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        auto nobody = VoiceClassroomTest::RelayFrame(0, 0, audio.data(), audio.size());
        EQUALS(VoiceClassroomTest::Deliver(transport, nobody, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        // More than an Opus frame can be.
        std::vector<uint8_t> huge(Framework::Voice::kMaxFramePayloadBytes + 1, 0x55);
        auto oversized = VoiceClassroomTest::RelayFrame(7, 0, huge.data(), huge.size());
        EQUALS(VoiceClassroomTest::Deliver(transport, oversized, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        EQUALS(streams.Count(), static_cast<size_t>(0));

        // Something that is not voice goes on to whoever it is for.
        std::vector<unsigned char> other {static_cast<unsigned char>(ID_USER_PACKET_ENUM), 1, 2, 3};
        EQUALS(VoiceClassroomTest::Deliver(transport, other, kServer), MafiaNet::RR_CONTINUE_PROCESSING);

        // The real thing.
        EQUALS(VoiceClassroomTest::Deliver(transport, frame, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        EQUALS(streams.Count(), static_cast<size_t>(1));

        // A batching relay's packet: two speakers' frames, each as it would have come alone, then
        // a length that runs past the end.
        std::vector<unsigned char> batch {static_cast<unsigned char>(ID_RAKVOICE_RELAY_DATA), 2};
        for (const uint64_t speaker : {uint64_t {21}, uint64_t {22}}) {
            const auto inner      = VoiceClassroomTest::RelayFrame(speaker, 0, audio.data(), audio.size());
            const uint16_t length = static_cast<uint16_t>(inner.size());
            batch.push_back(static_cast<unsigned char>(length & 0xFF));
            batch.push_back(static_cast<unsigned char>(length >> 8));
            batch.insert(batch.end(), inner.begin(), inner.end());
        }
        batch.push_back(0xFF);
        batch.push_back(0x7F);
        batch.push_back(static_cast<unsigned char>(ID_RAKVOICE_RELAY_DATA));
        EQUALS(VoiceClassroomTest::Deliver(transport, batch, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        EQUALS(streams.Count(), static_cast<size_t>(3));
        EQUALS(streams.HasSpoken(21, Framework::Utils::Time::GetTime(), 700), true);
        EQUALS(streams.HasSpoken(22, Framework::Utils::Time::GetTime(), 700), true);
        // A batch that is only its header, and one cut inside a length.
        std::vector<unsigned char> bare {static_cast<unsigned char>(ID_RAKVOICE_RELAY_DATA), 2};
        EQUALS(VoiceClassroomTest::Deliver(transport, bare, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        bare.push_back(0x10);
        EQUALS(VoiceClassroomTest::Deliver(transport, bare, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        EQUALS(streams.Count(), static_cast<size_t>(3));

        transport.Close();
        auto later = VoiceClassroomTest::RelayFrame(8, 0, audio.data(), audio.size());
        EQUALS(VoiceClassroomTest::Deliver(transport, later, kServer), MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE);
        EQUALS(streams.Count(), static_cast<size_t>(3));
    });

    IT("lets a listener hear all forty people talking in a room, through the real relay", {
        // More than the six, the thirty and the thirty-two there ever were of anything.
        constexpr int kTalkers = 40;
        constexpr int kFrames  = 200; // four seconds
        VoiceClassroomTest::Room room;
        EQUALS(room.Start(kTalkers), true);

        // The first second lets the relay table and the jitter buffers settle.
        const auto heard = room.Speak(kFrames, 50, [](size_t, int) {
            return true;
        });

        int whole = 0;
        int64_t least = 1000000;
        for (const auto &talker : room.talkers) {
            const auto it    = heard.find(talker->Guid());
            const int64_t ms = it != heard.end() ? it->second : 0;
            least            = std::min(least, ms);
            whole += ms >= 2700 ? 1 : 0;
        }
        // Three seconds measured; each of the forty is there for at least nine tenths of them.
        EQUALS(whole, kTalkers);
        GREATEREQ(least, static_cast<int64_t>(2700));
        EQUALS(room.listener.streams.Count(), static_cast<size_t>(kTalkers));
    });

    IT("lets a listener hear the lecturer whole while thirty-nine students talk in turns", {
        constexpr int kTalkers = 40;
        constexpr int kFrames  = 250; // five seconds
        VoiceClassroomTest::Room room;
        EQUALS(room.Start(kTalkers), true);

        // Talker 0 lectures without a break. The rest speak half a second each in every two,
        // staggered, so a dozen microphones are open at any moment and all of them change.
        const auto heard = room.Speak(kFrames, 50, [](size_t talker, int frame) {
            return talker == 0 || ((frame + static_cast<int>(talker) * 11) % 100) < 25;
        });

        const auto lecturer = heard.find(room.talkers[0]->Guid());
        EQUALS(lecturer != heard.end(), true);
        // Four seconds measured.
        GREATEREQ(lecturer != heard.end() ? lecturer->second : int64_t {0}, static_cast<int64_t>(3700));

        // And every student is heard for about the second they spoke.
        int students = 0;
        for (size_t i = 1; i < room.talkers.size(); i++) {
            const auto it = heard.find(room.talkers[i]->Guid());
            students += (it != heard.end() && it->second >= 800) ? 1 : 0;
        }
        EQUALS(students, kTalkers - 1);
    });
});
