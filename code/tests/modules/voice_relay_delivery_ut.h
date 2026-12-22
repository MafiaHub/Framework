/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/channels.h"
#include "networking/network_client.h"
#include "networking/network_server.h"
#include "voice/server/voice_server.h"
#include "voice/voice_config.h"

#include <glm/glm.hpp>
#include <mafianet/message_identifiers.h>
#include <mafianet/plugin_interface2.h>
#include <mafianet/types.h>
#include <mafianet/voice.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace VoiceRelayDeliveryTest {
    // Keeps the relay's network thread busy between taking a frame in and sending it on: a cycle of
    // RakPeer's update thread handles what it received (where the relay runs), then updates its
    // plugins, then sends. A server with hundreds of connections spends that long sending.
    class BusyNetworkThread final: public MafiaNet::PluginInterface2 {
      public:
        std::atomic<int> busyMs {0};

        void UpdateNetworkThread() override {
            const int ms = busyMs.load();
            if (ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            }
        }
    };

    // Takes the relayed frames a listener receives, noting which sequences came.
    class FrameCounter final: public MafiaNet::PluginInterface2 {
      public:
        explicit FrameCounter(size_t frames): _received(frames) {}

        MafiaNet::PluginReceiveResult OnReceive(MafiaNet::Packet *packet) override {
            if (packet->length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE || packet->data[0] != ID_RAKVOICE_RELAY_DATA) {
                return MafiaNet::RR_CONTINUE_PROCESSING;
            }

            // A batch (RakVoice::SetRelayBatching) is read as VoiceTransport reads it: length-prefixed frames.
            if (packet->data[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] == MafiaNet::RAKVOICE_RELAY_BATCH_VERSION) {
                uint32_t offset = MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE;
                while (offset + sizeof(uint16_t) <= packet->length) {
                    uint16_t length = 0;
                    std::memcpy(&length, packet->data + offset, sizeof(length));
                    offset += sizeof(length);
                    if (length > packet->length - offset) {
                        break;
                    }
                    Take(packet->data + offset, length);
                    offset += length;
                }
            }
            else {
                Take(packet->data, packet->length);
            }
            return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
        }

        void Take(const unsigned char *frame, uint32_t length) {
            if (length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE || frame[0] != ID_RAKVOICE_RELAY_DATA) {
                return;
            }
            unsigned short sequence = 0;
            std::memcpy(&sequence, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, sizeof(sequence));
            if (sequence < _received.size()) {
                _received[sequence] = true;
            }
        }

        size_t Count() const {
            return static_cast<size_t>(std::count(_received.begin(), _received.end(), true));
        }

        // The longest run of frames that never came, in milliseconds of speech.
        size_t LongestHoleMs() const {
            size_t run = 0, longest = 0;
            for (const bool got : _received) {
                run     = got ? 0 : run + 1;
                longest = std::max(longest, run);
            }
            return longest * 20;
        }

      private:
        std::vector<bool> _received;
    };

    // A real server with the real voice relay, a talker and a listener, over loopback.
    class Rig final {
      public:
        std::unique_ptr<Framework::Networking::NetworkServer> server   = std::make_unique<Framework::Networking::NetworkServer>();
        std::unique_ptr<Framework::Networking::NetworkClient> talker   = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
        std::unique_ptr<Framework::Networking::NetworkClient> listener = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
        Framework::Voice::VoiceServer voice;
        BusyNetworkThread busy;
        int32_t port = 0;

        bool Start() {
            Framework::Networking::AdmissionSettings admission;
            admission.pendingConnections           = 4;
            admission.pendingConnectionsPerAddress = 4;
            admission.sessionTimeoutMs             = 20000;

            std::mt19937 random(static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count()));
            for (int attempt = 0; attempt < 8 && port == 0; ++attempt) {
                port = 42000 + static_cast<int32_t>(random() % 20000);
                if (!server->Init("127.0.0.1", port, 2, "", admission)) {
                    server = std::make_unique<Framework::Networking::NetworkServer>();
                    port   = 0;
                }
            }
            if (port == 0) {
                return false;
            }

            server->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
            for (auto *client : {talker.get(), listener.get()}) {
                client->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
                client->SetOnPlayerConnectedCallback([this](MafiaNet::Packet *) {
                    _connected++;
                });
            }

            if (!voice.Init(server.get())) {
                return false;
            }
            if (!talker->Connect("127.0.0.1", port, "", "") || !listener->Connect("127.0.0.1", port, "", "")) {
                return false;
            }
            if (!PumpUntil([this] {
                    return _connected == 2;
                })) {
                return false;
            }

            // Two players a metre apart, as the avatar pass would place them.
            voice.WithRouter([this](Framework::Voice::VoiceRouter &router) {
                router.SetPlayerPosition(Guid(*talker), glm::vec3(0, 0, 0));
                router.SetPlayerPosition(Guid(*listener), glm::vec3(1, 0, 0));
            });
            server->GetPeer()->AttachPlugin(&busy);
            return true;
        }

        static uint64_t Guid(const Framework::Networking::NetworkClient &client) {
            return static_cast<uint64_t>(MafiaNet::ToPeerGuid(client.GetPeer()->GetMyGUID()));
        }

        // A relay frame as the talker's RakVoice sends it: the header, then an Opus packet's worth.
        void SendFrame(unsigned short sequence) {
            std::vector<unsigned char> frame(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + 100, 0x5A);
            frame[0]                                       = ID_RAKVOICE_RELAY_DATA;
            frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
            const uint64_t origin                          = talker->GetPeer()->GetMyGUID().g;
            std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &origin, sizeof(origin));
            std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &sequence, sizeof(sequence));
            talker->GetPeer()->Send(reinterpret_cast<const char *>(frame.data()), static_cast<int>(frame.size()), MafiaNet::Priority::Immediate, MafiaNet::Reliability::UnreliableSequenced, Framework::Networking::ToOrderingChannel(Framework::Networking::Channel::VoiceFrames), talker->GetPeer()->GetGUIDFromIndex(0), false);
        }

        void Pump() {
            server->Update();
            server->DrainPackets();
            voice.Update();
            talker->Update();
            listener->Update();
        }

        template <typename Condition>
        bool PumpUntil(Condition condition, int maxMs = 10000) {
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

        // `frames` of continuous speech at one every 20ms, then time for the last to land.
        void Speak(unsigned short frames) {
            const auto start    = std::chrono::steady_clock::now();
            unsigned short next = 0;
            PumpUntil(
                [&] {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
                    for (; next < frames && next * 20 <= elapsed; next++) {
                        SendFrame(next);
                    }
                    return false;
                },
                frames * 20 + 1500);
        }

        ~Rig() {
            if (server->GetPeer() != nullptr) {
                server->GetPeer()->DetachPlugin(&busy);
            }
            voice.Shutdown();
            talker.reset();
            listener.reset();
            server->Shutdown();
        }

      private:
        int _connected = 0;
    };

    // Takes the relayed frames a listener receives as (talker, sequence), in arrival order.
    class FrameLog final: public MafiaNet::PluginInterface2 {
      public:
        struct Frame {
            uint64_t origin;
            unsigned short sequence;
            std::chrono::steady_clock::time_point at;
        };

        MafiaNet::PluginReceiveResult OnReceive(MafiaNet::Packet *packet) override {
            if (packet->length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE || packet->data[0] != ID_RAKVOICE_RELAY_DATA) {
                return MafiaNet::RR_CONTINUE_PROCESSING;
            }
            if (packet->data[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] == MafiaNet::RAKVOICE_RELAY_BATCH_VERSION) {
                uint32_t offset = MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE;
                while (offset + sizeof(uint16_t) <= packet->length) {
                    uint16_t length = 0;
                    std::memcpy(&length, packet->data + offset, sizeof(length));
                    offset += sizeof(length);
                    if (length > packet->length - offset) {
                        break;
                    }
                    Take(packet->data + offset, length);
                    offset += length;
                }
            }
            else {
                Take(packet->data, packet->length);
            }
            return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
        }

        // The sequences `origin`'s frames came with, in the order they came.
        std::vector<unsigned short> From(uint64_t origin) const {
            const std::lock_guard lock(_mutex);
            std::vector<unsigned short> sequences;
            for (const auto &frame : _frames) {
                if (frame.origin == origin) {
                    sequences.push_back(frame.sequence);
                }
            }
            return sequences;
        }

        bool Has(uint64_t origin, unsigned short sequence, std::chrono::steady_clock::time_point *at = nullptr) const {
            const std::lock_guard lock(_mutex);
            for (const auto &frame : _frames) {
                if (frame.origin == origin && frame.sequence == sequence) {
                    if (at != nullptr) {
                        *at = frame.at;
                    }
                    return true;
                }
            }
            return false;
        }

      private:
        void Take(const unsigned char *frame, uint32_t length) {
            if (length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE || frame[0] != ID_RAKVOICE_RELAY_DATA) {
                return;
            }
            Frame taken {0, 0, std::chrono::steady_clock::now()};
            std::memcpy(&taken.origin, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, sizeof(taken.origin));
            std::memcpy(&taken.sequence, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, sizeof(taken.sequence));
            const std::lock_guard lock(_mutex);
            _frames.push_back(taken);
        }

        mutable std::mutex _mutex;
        std::vector<Frame> _frames;
    };

    // A real server with the real voice relay batching, several talkers and several listeners
    // within a metre of each other, over loopback.
    class Crowd final {
      public:
        std::unique_ptr<Framework::Networking::NetworkServer> server = std::make_unique<Framework::Networking::NetworkServer>();
        std::vector<std::unique_ptr<Framework::Networking::NetworkClient>> talkers;
        std::vector<std::unique_ptr<Framework::Networking::NetworkClient>> listeners;
        std::vector<std::unique_ptr<FrameLog>> logs; // one per listener
        Framework::Voice::VoiceServer voice;
        int32_t port = 0;

        bool Start(size_t talkerCount, size_t listenerCount) {
            const size_t total = talkerCount + listenerCount;
            Framework::Networking::AdmissionSettings admission;
            admission.pendingConnections           = static_cast<uint32_t>(total + 2);
            admission.pendingConnectionsPerAddress = static_cast<uint32_t>(total + 2);
            admission.sessionTimeoutMs             = 20000;

            std::mt19937 random(static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count()));
            for (int attempt = 0; attempt < 8 && port == 0; ++attempt) {
                port = 42000 + static_cast<int32_t>(random() % 20000);
                if (!server->Init("127.0.0.1", port, static_cast<int32_t>(total), "", admission)) {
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
            // On whatever the Framework's major ships with: these cases are about batching.
            voice.SetRelayBatching(Framework::Voice::kRelayBatchWindowMs);

            for (size_t i = 0; i < total; ++i) {
                auto client = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
                client->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
                client->SetOnPlayerConnectedCallback([this](MafiaNet::Packet *) {
                    _connected++;
                });
                if (!client->Connect("127.0.0.1", port, "", "")) {
                    return false;
                }
                if (i < talkerCount) {
                    talkers.push_back(std::move(client));
                }
                else {
                    logs.push_back(std::make_unique<FrameLog>());
                    client->GetPeer()->AttachPlugin(logs.back().get());
                    listeners.push_back(std::move(client));
                }
            }
            if (!PumpUntil([&] {
                    return _connected == static_cast<int>(total);
                })) {
                return false;
            }

            voice.WithRouter([this](Framework::Voice::VoiceRouter &router) {
                float x = 0;
                for (auto &client : talkers) {
                    router.SetPlayerPosition(Guid(*client), glm::vec3(x, 0, 0));
                    x += 0.1f;
                }
                for (auto &client : listeners) {
                    router.SetPlayerPosition(Guid(*client), glm::vec3(x, 0, 0));
                    x += 0.1f;
                }
            });

            // A talker's first frame is what puts it in the relay table; wait until every
            // listener hears every talker before the case starts counting.
            for (size_t t = 0; t < talkers.size(); ++t) {
                SendFrame(t, kWarmup);
            }
            auto lastSent = std::chrono::steady_clock::now();
            return PumpUntil([&] {
                const bool resend = std::chrono::steady_clock::now() - lastSent > std::chrono::milliseconds(50);
                bool all          = true;
                for (size_t t = 0; t < talkers.size(); ++t) {
                    for (size_t l = 0; l < listeners.size(); ++l) {
                        if (!logs[l]->Has(Origin(t), kWarmup)) {
                            all = false;
                            if (resend) {
                                SendFrame(t, kWarmup);
                                lastSent = std::chrono::steady_clock::now();
                            }
                            break;
                        }
                    }
                }
                return all;
            });
        }

        static constexpr unsigned short kWarmup = 0xFFFF;

        static uint64_t Guid(const Framework::Networking::NetworkClient &client) {
            return static_cast<uint64_t>(MafiaNet::ToPeerGuid(client.GetPeer()->GetMyGUID()));
        }

        uint64_t Origin(size_t talker) const {
            return talkers[talker]->GetPeer()->GetMyGUID().g;
        }

        // The frames `listener` heard from `talker`, warm-up left out.
        std::vector<unsigned short> Heard(size_t listener, size_t talker) const {
            auto sequences = logs[listener]->From(Origin(talker));
            std::erase(sequences, kWarmup);
            return sequences;
        }

        void SendFrame(size_t talker, unsigned short sequence) {
            auto &client = *talkers[talker];
            std::vector<unsigned char> frame(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + 100, 0x5A);
            frame[0]                                       = ID_RAKVOICE_RELAY_DATA;
            frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
            const uint64_t origin                          = client.GetPeer()->GetMyGUID().g;
            std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &origin, sizeof(origin));
            std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &sequence, sizeof(sequence));
            client.GetPeer()->Send(reinterpret_cast<const char *>(frame.data()), static_cast<int>(frame.size()), MafiaNet::Priority::Immediate, MafiaNet::Reliability::UnreliableSequenced, Framework::Networking::ToOrderingChannel(Framework::Networking::Channel::VoiceFrames), client.GetPeer()->GetGUIDFromIndex(0), false);
        }

        void Pump() {
            server->Update();
            server->DrainPackets();
            voice.Update();
            for (auto &client : talkers) {
                client->Update();
            }
            for (auto &client : listeners) {
                if (client) {
                    client->Update();
                }
            }
        }

        template <typename Condition>
        bool PumpUntil(Condition condition, int maxMs = 10000) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
            while (std::chrono::steady_clock::now() < deadline) {
                Pump();
                if (condition()) {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        }

        // Every listener still connected has heard sequences 0..frames-1 of every talker.
        bool AllHeard(unsigned short frames) const {
            for (size_t l = 0; l < listeners.size(); ++l) {
                if (!listeners[l]) {
                    continue;
                }
                for (size_t t = 0; t < talkers.size(); ++t) {
                    if (Heard(l, t).size() < frames) {
                        return false;
                    }
                }
            }
            return true;
        }

        ~Crowd() {
            for (size_t l = 0; l < listeners.size(); ++l) {
                if (listeners[l]) {
                    listeners[l]->GetPeer()->DetachPlugin(logs[l].get());
                }
            }
            voice.Shutdown();
            talkers.clear();
            listeners.clear();
            server->Shutdown();
        }

      private:
        int _connected = 0;
    };
} // namespace VoiceRelayDeliveryTest

// What a listener receives of a talker who does not stop, through the real relay over loopback.
// MafiaNet 1.1 gave relayed frames a 120ms lifetime counted from the relay's call: a frame the
// network thread had not sent by then was dropped, not sent late. A server whose network cycle
// took longer than that -- hundreds of connections to serve -- delivered nothing for as long as
// it did, to listeners standing next to a talker the server itself heard perfectly. Late audio is
// the receiver's to judge: its playout buffer plays what it can and trims the rest.
MODULE(voice_relay_delivery, {
    constexpr unsigned short kFrames = 150; // three seconds of speech

    IT("delivers every frame of a continuous talker through an idle relay", {
        VoiceRelayDeliveryTest::Rig rig;
        EQUALS(rig.Start(), true);
        VoiceRelayDeliveryTest::FrameCounter heard(kFrames);
        rig.listener->GetPeer()->AttachPlugin(&heard);
        // The first frame is what puts the talker in the relay table.
        rig.SendFrame(0);
        rig.PumpUntil([] { return false; }, 100);

        rig.Speak(kFrames);
        rig.listener->GetPeer()->DetachPlugin(&heard);

        GREATEREQ(heard.Count(), static_cast<size_t>(kFrames - 3));
        LESSEREQ(heard.LongestHoleMs(), static_cast<size_t>(60));
    });

    IT("delivers a continuous talker through a relay whose network cycle takes 150ms", {
        VoiceRelayDeliveryTest::Rig rig;
        EQUALS(rig.Start(), true);
        VoiceRelayDeliveryTest::FrameCounter heard(kFrames);
        rig.listener->GetPeer()->AttachPlugin(&heard);
        rig.SendFrame(0);
        rig.PumpUntil([] { return false; }, 100);

        rig.busy.busyMs = 150;
        rig.Speak(kFrames);
        rig.busy.busyMs = 0;
        rig.listener->GetPeer()->DetachPlugin(&heard);

        GREATEREQ(heard.Count(), static_cast<size_t>(kFrames - 3));
        LESSEREQ(heard.LongestHoleMs(), static_cast<size_t>(60));
    });

    IT("delivers a continuous talker through a relay that stalls 150ms a cycle for a second in every two", {
        // The shape of the recording that reported it: clean stretches, then nothing.
        VoiceRelayDeliveryTest::Rig rig;
        EQUALS(rig.Start(), true);
        VoiceRelayDeliveryTest::FrameCounter heard(kFrames);
        rig.listener->GetPeer()->AttachPlugin(&heard);
        rig.SendFrame(0);
        rig.PumpUntil([] { return false; }, 100);

        std::atomic<bool> stop {false};
        std::thread load([&] {
            for (int tick = 0; !stop; tick++) {
                rig.busy.busyMs = (tick / 10) % 2 == 0 ? 150 : 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
        rig.Speak(kFrames);
        stop = true;
        load.join();
        rig.busy.busyMs = 0;
        rig.listener->GetPeer()->DetachPlugin(&heard);

        GREATEREQ(heard.Count(), static_cast<size_t>(kFrames - 3));
        LESSEREQ(heard.LongestHoleMs(), static_cast<size_t>(60));
    });

    // Relay batching (RakVoice::SetRelayBatching): the relay holds a listener's frames for
    // kRelayBatchWindowMs and sends them as one datagram, or sooner when the datagram is full.

    IT("batches frames from several talkers in one window and keeps each talker's order", {
        VoiceRelayDeliveryTest::Crowd crowd;
        EQUALS(crowd.Start(3, 2), true);
        const uint64_t batchedBefore = crowd.voice.GetRelayBatchedFrames();

        // Every round, each talker sends two frames back to back, so one window holds six frames
        // of three talkers, interleaved.
        constexpr unsigned short kRounds = 20;
        for (unsigned short round = 0; round < kRounds; ++round) {
            for (size_t t = 0; t < crowd.talkers.size(); ++t) {
                crowd.SendFrame(t, static_cast<unsigned short>(round * 2));
                crowd.SendFrame(t, static_cast<unsigned short>(round * 2 + 1));
            }
            crowd.PumpUntil([] { return false; }, 20);
        }
        crowd.PumpUntil([&] { return crowd.AllHeard(kRounds * 2); }, 2000);

        std::vector<unsigned short> expected(kRounds * 2);
        for (unsigned short i = 0; i < expected.size(); ++i) {
            expected[i] = i;
        }
        for (size_t l = 0; l < crowd.listeners.size(); ++l) {
            for (size_t t = 0; t < crowd.talkers.size(); ++t) {
                EQUALS(crowd.Heard(l, t) == expected, true);
            }
        }
        // They came batched, not one by one.
        GREATER(crowd.voice.GetRelayBatchedFrames(), batchedBefore);
    });

    IT("splits a window holding more frames than one batch carries and delivers them all", {
        VoiceRelayDeliveryTest::Crowd crowd;
        EQUALS(crowd.Start(1, 1), true);
        const uint64_t batchedBefore = crowd.voice.GetRelayBatchedFrames();

        // 9 frames fill a batch (RAKVOICE_RELAY_BATCH_MAX_BYTES); 25 at once take three.
        constexpr unsigned short kFrames = 25;
        static_assert(kFrames > MafiaNet::RAKVOICE_RELAY_BATCH_MAX_BYTES / (sizeof(uint16_t) + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + 100) * 2);
        for (unsigned short i = 0; i < kFrames; ++i) {
            crowd.SendFrame(0, i);
        }
        crowd.PumpUntil([&] { return crowd.AllHeard(kFrames); }, 2000);

        std::vector<unsigned short> expected(kFrames);
        for (unsigned short i = 0; i < kFrames; ++i) {
            expected[i] = i;
        }
        EQUALS(crowd.Heard(0, 0) == expected, true);
        GREATEREQ(crowd.voice.GetRelayBatchedFrames() - batchedBefore, static_cast<uint64_t>(kFrames - 1));
    });

    IT("sends a talker's last frame when its window ends, with nothing after it", {
        VoiceRelayDeliveryTest::Crowd crowd;
        EQUALS(crowd.Start(1, 1), true);
        // Let the warm-up's window run out so this frame opens a fresh one.
        crowd.PumpUntil([] { return false; }, 100);

        const auto sent = std::chrono::steady_clock::now();
        crowd.SendFrame(0, 0);
        std::chrono::steady_clock::time_point heardAt;
        EQUALS(crowd.PumpUntil([&] { return crowd.logs[0]->Has(crowd.Origin(0), 0, &heardAt); }, 1000), true);

        // The window, then a network cycle (10ms at most) for the flush; the rest is the talker's
        // and the listener's own cycles over loopback.
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(heardAt - sent).count();
        LESSEREQ(ms, static_cast<long long>(Framework::Voice::kRelayBatchWindowMs + 10 + 30));
    });

    IT("keeps serving the other listeners when one disconnects in the middle of a window", {
        VoiceRelayDeliveryTest::Crowd crowd;
        EQUALS(crowd.Start(2, 3), true);

        constexpr unsigned short kFrames = 30;
        for (unsigned short i = 0; i < kFrames; ++i) {
            for (size_t t = 0; t < crowd.talkers.size(); ++t) {
                crowd.SendFrame(t, i);
            }
            if (i == kFrames / 2) {
                // Frames for this listener are waiting in its batch right now.
                crowd.PumpUntil([] { return false; }, 3);
                crowd.listeners[1]->GetPeer()->DetachPlugin(crowd.logs[1].get());
                crowd.listeners[1]->Shutdown();
                crowd.listeners[1].reset();
            }
            crowd.PumpUntil([] { return false; }, 20);
        }
        EQUALS(crowd.PumpUntil([&] { return crowd.AllHeard(kFrames); }, 2000), true);

        std::vector<unsigned short> expected(kFrames);
        for (unsigned short i = 0; i < kFrames; ++i) {
            expected[i] = i;
        }
        for (const size_t l : {size_t {0}, size_t {2}}) {
            for (size_t t = 0; t < crowd.talkers.size(); ++t) {
                EQUALS(crowd.Heard(l, t) == expected, true);
            }
        }
    });

    IT("gives relayed frames the lifetime the configuration names, on the server", {
        Framework::Voice::VoiceServer voice;
        EQUALS(voice.GetFrameLifetimeMs(), Framework::Voice::kFrameLifetimeMs);
        // Long enough for a network cycle several times a frame's old 120ms.
        GREATEREQ(Framework::Voice::kFrameLifetimeMs, 500u);
    });
});
