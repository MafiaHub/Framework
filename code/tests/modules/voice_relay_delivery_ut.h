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

    IT("gives relayed frames the lifetime the configuration names, on the server", {
        Framework::Voice::VoiceServer voice;
        EQUALS(voice.GetFrameLifetimeMs(), Framework::Voice::kFrameLifetimeMs);
        // Long enough for a network cycle several times a frame's old 120ms.
        GREATEREQ(Framework::Voice::kFrameLifetimeMs, 500u);
    });
});
