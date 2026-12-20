/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/network_server.h"
#include "voice/mumble/voice_link.h"
#include "voice/mumble/voice_session.h"
#include "voice/server/mumble_voice_host.h"
#include "voice/server/voice_server.h"

#include <glm/glm.hpp>
#include <mafianet/types.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace VoiceMumbleLoopbackTest {
    // A game server with voice over the embedded Mumble server on loopback, and headless players: real
    // TLS, real OCB2 UDP or the TLS tunnel, real Opus, routed by VoiceServer's VoiceRouter.
    struct Rig {
        Framework::Networking::NetworkServer network;
        Framework::Voice::VoiceServer voice;
        bool started = false;

        Rig() {
            MafiaNet::SocketDescriptor socket(0, "127.0.0.1");
            if (network.GetPeer()->Startup(4, &socket, 1) != MafiaNet::RAKNET_STARTED) {
                return;
            }
            Framework::Voice::VoiceBackendConfig config;
            config.backend  = Framework::Voice::VoiceBackend::Mumble;
            config.mode     = Framework::Voice::MumbleMode::Embedded;
            config.bindHost = "127.0.0.1";
            config.port     = 0;
            voice.Configure(config);
            started = voice.Init(&network) && voice.GetMumbleHost() != nullptr && voice.GetMumbleHost()->GetPort() != 0;
        }

        ~Rig() {
            voice.Shutdown();
            network.Shutdown();
        }

        Rig(const Rig &)            = delete;
        Rig &operator=(const Rig &) = delete;

        void Place(uint64_t guid, const glm::vec3 &at) {
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.SetPlayerPosition(guid, at);
            });
        }

        Framework::Voice::Mumble::VoiceSession::Settings SettingsFor(uint64_t guid, bool tcpOnly) {
            const Framework::Networking::RPC::VoiceBackendSettings transport = voice.GetMumbleHost()->Admit(guid);
            Framework::Voice::Mumble::VoiceSession::Settings settings;
            settings.connection.host              = "127.0.0.1";
            settings.connection.port              = transport.port;
            settings.connection.username          = Framework::Voice::Mumble::GuidUserName(guid);
            settings.connection.password          = transport.password;
            settings.connection.certificateSha256 = transport.certificateSha256;
            settings.connection.tcpOnly           = tcpOnly;
            return settings;
        }
    };

    struct Player {
        uint64_t guid = 0;
        std::unique_ptr<Framework::Voice::Mumble::VoiceSession> session;
        // Frames heard from each speaker since the last Reset.
        std::map<uint64_t, int> heard;
        std::vector<uint64_t> speakers;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};

        void Drain() {
            session->GetActiveSpeakers(speakers);
            for (const uint64_t speaker : speakers) {
                while (session->ReceiveFrameFrom(speaker, pcm.data())) {
                    heard[speaker]++;
                }
            }
        }

        int Heard(uint64_t speaker) const {
            const auto it = heard.find(speaker);
            return it != heard.end() ? it->second : 0;
        }
    };

    // A voiced tone, a different pitch per talker, so Opus has something to encode.
    inline void Tone(uint64_t talker, uint32_t frameIndex, int16_t *out) {
        const double pitch = 180.0 + static_cast<double>(talker % 17) * 23.0;
        for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
            const double t = static_cast<double>(frameIndex * Framework::Voice::kFrameSamples + i) / Framework::Voice::kSampleRate;
            out[i]         = static_cast<int16_t>(7000.0 * std::sin(2.0 * 3.14159265358979 * pitch * t) + 2500.0 * std::sin(2.0 * 3.14159265358979 * pitch * 2.7 * t));
        }
    }

    inline bool WaitFor(const std::function<bool()> &done, int timeoutMs, const std::function<void()> &tick = {}) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            if (tick) {
                tick();
            }
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return done();
    }

    // `talkers` speak for `frames` 20ms frames while everyone drains what they hear and the server
    // ticks, as it would.
    inline void Talk(Rig &rig, std::vector<Player> &players, const std::vector<size_t> &talkers, uint32_t frames) {
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t f = 0; f < frames; f++) {
            for (const size_t index : talkers) {
                Tone(players[index].guid, f, pcm.data());
                players[index].session->SendFrame(pcm.data());
            }
            rig.voice.Update();
            for (Player &player : players) {
                player.Drain();
            }
            std::this_thread::sleep_until(start + std::chrono::milliseconds(20 * (f + 1)));
        }
        // What is still in flight.
        WaitFor(
            [] {
                return false;
            },
            150,
            [&] {
                rig.voice.Update();
                for (Player &player : players) {
                    player.Drain();
                }
            });
    }

    inline void Forget(std::vector<Player> &players) {
        for (Player &player : players) {
            player.heard.clear();
        }
    }

    // Lets the relay table catch up with a rule change: it is rebuilt every kRecipientRefreshMs.
    inline void Settle(Rig &rig, std::vector<Player> &players) {
        WaitFor(
            [] {
                return false;
            },
            static_cast<int>(Framework::Voice::kRecipientRefreshMs) + 150,
            [&] {
                rig.voice.Update();
                for (Player &player : players) {
                    player.Drain();
                }
            });
    }
} // namespace VoiceMumbleLoopbackTest

// The Mumble voice backend end to end: VoiceServer with its embedded Mumble server, and headless
// Mumble clients (VoiceSession) sending and decoding Opus over loopback. A crowd larger than the
// RakVoice relay's old cap of 8 is heard whole, and every routing rule VoiceRouter applies -- range,
// mute, local mute, deaf, virtual worlds -- holds over Mumble as it does over RakVoice.
MODULE(voice_mumble_loopback, {
    IT("hears a crowd of twelve talkers whole, and no one out of range", {
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);

        // Player 0 listens at the origin, 1..12 talk around it within 10 m, half of them with UDP
        // blocked, and 13 stands 500 m away.
        std::vector<VoiceMumbleLoopbackTest::Player> players(14);
        bool allStarted = true;
        for (size_t i = 0; i < players.size(); i++) {
            players[i].guid    = 5000 + i;
            const float angle  = static_cast<float>(i) * 0.5f;
            const glm::vec3 at = i == 0 ? glm::vec3(0.0f) : (i == 13 ? glm::vec3(500.0f, 0.0f, 0.0f) : glm::vec3(8.0f * std::cos(angle), 8.0f * std::sin(angle), 0.0f));
            rig.Place(players[i].guid, at);
            players[i].session = std::make_unique<Framework::Voice::Mumble::VoiceSession>();
            allStarted         = allStarted && players[i].session->Start(rig.SettingsFor(players[i].guid, i % 2 == 0));
        }
        EQUALS(allStarted, true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       for (const auto &player : players) {
                           if (player.session->GetState() != Framework::Voice::Mumble::ConnectionState::Connected) {
                               return false;
                           }
                       }
                       return true;
                   },
                   8000),
            true);

        std::vector<size_t> talkers;
        for (size_t i = 1; i <= 12; i++) {
            talkers.push_back(i);
        }
        VoiceMumbleLoopbackTest::Talk(rig, players, talkers, 75);

        int least = 1 << 30;
        for (const size_t index : talkers) {
            least = std::min(least, players[0].Heard(players[index].guid));
        }
        // 75 frames sent each. The very first ones land before the talker is in the relay table (as
        // over RakVoice), so a few short is expected; a capped relay would leave four at 0.
        GREATEREQ(least, 55);
        EQUALS(players[0].speakers.size() >= 12u, true);

        // The far player heard nobody, and nobody heard themselves.
        int farHeard = 0;
        for (const auto &[speaker, frames] : players[13].heard) {
            farHeard += frames;
        }
        EQUALS(farHeard, 0);
        EQUALS(players[1].Heard(players[1].guid), 0);

        EQUALS(rig.voice.IsPlayerTalking(players[1].guid), true);
        EQUALS(rig.voice.IsPlayerTalking(players[0].guid), false);

        const Framework::Voice::MumbleServer::Stats stats = rig.voice.GetMumbleHost()->GetServer()->GetStats();
        GREATEREQ(stats.voiceIn, static_cast<uint64_t>(12 * 60));
        EQUALS(stats.decryptFailures, static_cast<uint64_t>(0));
        // Half the players never use UDP: their voice went both ways through the TLS tunnel.
        GREATER(stats.voiceOutTunnel, static_cast<uint64_t>(0));
    });

    IT("applies mute, local mute, deaf and virtual worlds as the router decides", {
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);

        std::vector<VoiceMumbleLoopbackTest::Player> players(6);
        bool allStarted = true;
        for (size_t i = 0; i < players.size(); i++) {
            players[i].guid = 7000 + i;
            rig.Place(players[i].guid, glm::vec3(static_cast<float>(i), 0.0f, 0.0f));
            players[i].session = std::make_unique<Framework::Voice::Mumble::VoiceSession>();
            allStarted         = allStarted && players[i].session->Start(rig.SettingsFor(players[i].guid, false));
        }
        EQUALS(allStarted, true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       for (const auto &player : players) {
                           if (player.session->GetState() != Framework::Voice::Mumble::ConnectionState::Connected) {
                               return false;
                           }
                       }
                       return true;
                   },
                   8000),
            true);

        const uint64_t listener           = players[0].guid;
        const uint64_t muted              = players[1].guid;
        const uint64_t ignored            = players[2].guid;
        const uint64_t elsewhere          = players[3].guid;
        const uint64_t normal             = players[4].guid;
        const std::vector<size_t> talkers = {1, 2, 3, 4};

        // Everyone heard first, so what follows is the rules and not a dead connection.
        VoiceMumbleLoopbackTest::Talk(rig, players, talkers, 25);
        GREATER(players[0].Heard(muted), 10);
        GREATER(players[0].Heard(ignored), 10);
        GREATER(players[0].Heard(elsewhere), 10);

        rig.voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetPlayerMuted(muted, true);
            router.SetLocalMute(listener, ignored, true);
            router.SetPlayerVirtualWorld(elsewhere, 5);
        });
        VoiceMumbleLoopbackTest::Settle(rig, players);
        VoiceMumbleLoopbackTest::Forget(players);
        VoiceMumbleLoopbackTest::Talk(rig, players, talkers, 40);

        EQUALS(players[0].Heard(muted), 0);
        EQUALS(players[5].Heard(muted), 0);
        // Local mute is the listener's alone.
        EQUALS(players[0].Heard(ignored), 0);
        GREATER(players[5].Heard(ignored), 25);
        EQUALS(players[0].Heard(elsewhere), 0);
        GREATER(players[0].Heard(normal), 25);

        rig.voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetPlayerDeaf(listener, true);
        });
        VoiceMumbleLoopbackTest::Settle(rig, players);
        VoiceMumbleLoopbackTest::Forget(players);
        VoiceMumbleLoopbackTest::Talk(rig, players, talkers, 30);
        EQUALS(players[0].Heard(normal), 0);
        GREATER(players[5].Heard(normal), 15);
    });

    IT("refuses a wrong token and a certificate other than the pinned one", {
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);

        Framework::Voice::Mumble::VoiceSession::Settings wrongToken = rig.SettingsFor(42, false);
        wrongToken.connection.password                              = "0123456789abcdef0123456789abcdef";
        Framework::Voice::Mumble::VoiceSession intruder;
        EQUALS(intruder.Start(wrongToken), true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return intruder.GetState() == Framework::Voice::Mumble::ConnectionState::Failed;
                   },
                   5000),
            true);
        EQUALS(intruder.GetRejectType() == Framework::Voice::Mumble::RejectType::WrongServerPassword, true);

        Framework::Voice::Mumble::VoiceSession::Settings wrongPin = rig.SettingsFor(43, false);
        wrongPin.connection.certificateSha256                     = std::string(64, '0');
        Framework::Voice::Mumble::VoiceSession impostor;
        EQUALS(impostor.Start(wrongPin), true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return impostor.GetState() == Framework::Voice::Mumble::ConnectionState::Failed;
                   },
                   5000),
            true);
        EQUALS(impostor.GetSession(), static_cast<uint32_t>(0));
    });

    IT("closes a player's voice connection and voids their token when they leave the game server", {
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);

        const Framework::Voice::Mumble::VoiceSession::Settings settings = rig.SettingsFor(77, false);
        Framework::Voice::Mumble::VoiceSession session;
        EQUALS(session.Start(settings), true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return session.GetState() == Framework::Voice::Mumble::ConnectionState::Connected;
                   },
                   5000),
            true);

        rig.voice.OnPlayerDisconnect(77);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return session.GetState() == Framework::Voice::Mumble::ConnectionState::Failed;
                   },
                   5000),
            true);

        Framework::Voice::Mumble::VoiceSession again;
        EQUALS(again.Start(settings), true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return again.GetState() == Framework::Voice::Mumble::ConnectionState::Failed;
                   },
                   5000),
            true);
        EQUALS(again.GetRejectType() == Framework::Voice::Mumble::RejectType::WrongServerPassword, true);
    });

    IT("moves voice to UDP once both ends have heard each other over it", {
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);

        std::vector<VoiceMumbleLoopbackTest::Player> players(2);
        for (size_t i = 0; i < players.size(); i++) {
            players[i].guid = 9000 + i;
            rig.Place(players[i].guid, glm::vec3(static_cast<float>(i), 0.0f, 0.0f));
            players[i].session = std::make_unique<Framework::Voice::Mumble::VoiceSession>();
            EQUALS(players[i].session->Start(rig.SettingsFor(players[i].guid, false)), true);
        }
        // The client proves its downstream through the good count in its TCP ping, every 5 s.
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return players[0].session->IsUdpActive() && players[1].session->IsUdpActive();
                   },
                   8000),
            true);
        std::this_thread::sleep_for(std::chrono::milliseconds(6000));

        const uint64_t tunnelBefore = rig.voice.GetMumbleHost()->GetServer()->GetStats().voiceOutTunnel;
        VoiceMumbleLoopbackTest::Talk(rig, players, {1}, 40);
        const Framework::Voice::MumbleServer::Stats stats = rig.voice.GetMumbleHost()->GetServer()->GetStats();
        GREATER(players[0].Heard(players[1].guid), 30);
        GREATER(stats.voiceOutUdp, static_cast<uint64_t>(30));
        EQUALS(stats.voiceOutTunnel, tunnelBefore);
        EQUALS(stats.decryptFailures, static_cast<uint64_t>(0));
    });

    IT("connects through VoiceLink the way the game client does, and reconnects after a drop", {
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);

        const Framework::Networking::RPC::VoiceBackendSettings transport = rig.voice.GetMumbleHost()->Admit(88);
        Framework::Voice::Mumble::VoiceLink link;
        Framework::Voice::Mumble::VoiceLink::Settings settings;
        settings.mode              = Framework::Voice::MumbleMode::Embedded;
        settings.port              = transport.port;
        settings.password          = transport.password;
        settings.certificateSha256 = transport.certificateSha256;
        settings.gameHost          = "127.0.0.1";
        settings.self              = 88;
        link.Configure(settings);

        const auto now = [] {
            return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        };
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return link.IsConnected();
                   },
                   5000,
                   [&] {
                       link.Update(now());
                   }),
            true);

        // The server drops the connection (as a voice server restart would); the token still holds.
        rig.voice.GetMumbleHost()->GetServer()->Disconnect(88);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return link.GetFailures() > 0;
                   },
                   5000,
                   [&] {
                       link.Update(now());
                   }),
            true);
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       return link.IsConnected();
                   },
                   6000,
                   [&] {
                       link.Update(now());
                   }),
            true);
    });

    IT("measures a crowd of twenty talking at once (FW_MUMBLE_BENCH=1)", {
        if (std::getenv("FW_MUMBLE_BENCH") == nullptr) {
            SKIP();
        }
        VoiceMumbleLoopbackTest::Rig rig;
        EQUALS(rig.started, true);
        std::vector<VoiceMumbleLoopbackTest::Player> players(20);
        std::vector<size_t> everyone;
        for (size_t i = 0; i < players.size(); i++) {
            players[i].guid = 11000 + i;
            rig.Place(players[i].guid, glm::vec3(static_cast<float>(i % 5), static_cast<float>(i / 5), 0.0f));
            players[i].session = std::make_unique<Framework::Voice::Mumble::VoiceSession>();
            EQUALS(players[i].session->Start(rig.SettingsFor(players[i].guid, false)), true);
            everyone.push_back(i);
        }
        EQUALS(VoiceMumbleLoopbackTest::WaitFor(
                   [&] {
                       for (const auto &player : players) {
                           if (!player.session->IsUdpActive()) {
                               return false;
                           }
                       }
                       return true;
                   },
                   10000),
            true);
        std::this_thread::sleep_for(std::chrono::milliseconds(6000));
        VoiceMumbleLoopbackTest::Talk(rig, players, everyone, 25);

        const Framework::Voice::MumbleServer::Stats before = rig.voice.GetMumbleHost()->GetServer()->GetStats();
        VoiceMumbleLoopbackTest::Forget(players);
        VoiceMumbleLoopbackTest::Talk(rig, players, everyone, 250);
        const Framework::Voice::MumbleServer::Stats after = rig.voice.GetMumbleHost()->GetServer()->GetStats();

        int least = 1 << 30;
        for (const auto &listener : players) {
            for (const auto &talker : players) {
                if (talker.guid != listener.guid) {
                    least = std::min(least, listener.Heard(talker.guid));
                }
            }
        }
        const double seconds = 5.0;
        std::printf("    mumble bench: 20 talking, 380 streams: in %.0f pkt/s, out udp %.0f pkt/s tunnel %.0f pkt/s, udp out %.0f kbit/s (%.1f B/copy), udp in %.0f kbit/s, least heard %d/250 frames\n", (after.voiceIn - before.voiceIn) / seconds,
            (after.voiceOutUdp - before.voiceOutUdp) / seconds, (after.voiceOutTunnel - before.voiceOutTunnel) / seconds, (after.udpBytesOut - before.udpBytesOut) * 8.0 / 1000.0 / seconds,
            static_cast<double>(after.udpBytesOut - before.udpBytesOut) / static_cast<double>(std::max<uint64_t>(1, after.voiceOutUdp - before.voiceOutUdp)), (after.udpBytesIn - before.udpBytesIn) * 8.0 / 1000.0 / seconds, least);
        GREATEREQ(least, 200);
    });
});

// The external mode's bookkeeping: what each player is told to whisper to.
MODULE(voice_mumble_targets, {
    IT("diffs two sorted guid lists", {
        std::vector<uint64_t> added;
        std::vector<uint64_t> removed;
        Framework::Voice::DiffSortedGuids({1, 3, 5, 7}, {2, 3, 7, 9}, added, removed);
        EQUALS(added == std::vector<uint64_t>({2, 9}), true);
        EQUALS(removed == std::vector<uint64_t>({1, 5}), true);
        Framework::Voice::DiffSortedGuids({}, {}, added, removed);
        EQUALS(added.empty() && removed.empty(), true);
    });

    IT("sends a newcomer their whole list, then only what changes", {
        Framework::Voice::VoiceBackendConfig config;
        config.backend  = Framework::Voice::VoiceBackend::Mumble;
        config.mode     = Framework::Voice::MumbleMode::External;
        config.host     = "voice.example.org";
        config.password = "secret";
        Framework::Voice::MumbleVoiceHost host(config);
        EQUALS(host.Start({}, {}), true);

        const Framework::Networking::RPC::VoiceBackendSettings told = host.Admit(1);
        EQUALS(told.mode, static_cast<uint8_t>(Framework::Voice::MumbleMode::External));
        STREQUALS(told.password.c_str(), "secret");
        STREQUALS(told.host.c_str(), "voice.example.org");
        host.Admit(2);

        const auto guid = [](uint64_t value) {
            return MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(value));
        };
        Framework::Voice::RelayTable table;
        table[1] = {guid(3), guid(2)};

        std::vector<Framework::Voice::MumbleVoiceHost::TargetMessage> messages;
        host.ComputeTargetChanges(table, messages);
        EQUALS(messages.size(), static_cast<size_t>(2));
        std::map<uint64_t, Framework::Networking::RPC::VoiceWhisperTargets> byGuid;
        for (auto &[player, message] : messages) {
            byGuid[player] = message;
        }
        EQUALS(byGuid[1].reset, true);
        EQUALS(byGuid[1].added == std::vector<uint64_t>({2, 3}), true);
        // Player 2 reaches nobody yet, and is told so.
        EQUALS(byGuid[2].reset, true);
        EQUALS(byGuid[2].added.empty(), true);

        // Nothing changed: nothing sent.
        host.ComputeTargetChanges(table, messages);
        EQUALS(messages.empty(), true);

        table[1] = {guid(3), guid(4)};
        table[2] = {guid(1)};
        host.ComputeTargetChanges(table, messages);
        byGuid.clear();
        for (auto &[player, message] : messages) {
            byGuid[player] = message;
        }
        EQUALS(byGuid[1].reset, false);
        EQUALS(byGuid[1].added == std::vector<uint64_t>({4}), true);
        EQUALS(byGuid[1].removed == std::vector<uint64_t>({2}), true);
        EQUALS(byGuid[2].added == std::vector<uint64_t>({1}), true);

        // Gone players are not sent anything.
        host.Remove(2);
        table.erase(2);
        host.ComputeTargetChanges(table, messages);
        EQUALS(messages.empty(), true);
    });

    IT("splits a change too long for one message", {
        Framework::Voice::VoiceBackendConfig config;
        config.backend = Framework::Voice::VoiceBackend::Mumble;
        config.mode    = Framework::Voice::MumbleMode::External;
        Framework::Voice::MumbleVoiceHost host(config);
        host.Admit(1);
        Framework::Voice::RelayTable table;
        const size_t count = Framework::Networking::RPC::VoiceWhisperTargets::kMaxPerMessage + 10;
        for (size_t i = 0; i < count; i++) {
            table[1].push_back(MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(100 + i)));
        }
        std::vector<Framework::Voice::MumbleVoiceHost::TargetMessage> messages;
        host.ComputeTargetChanges(table, messages);
        EQUALS(messages.size(), static_cast<size_t>(2));
        EQUALS(messages[0].second.reset, true);
        EQUALS(messages[1].second.reset, false);
        EQUALS(messages[0].second.added.size() + messages[1].second.added.size(), count);

        // And it survives the wire.
        MafiaNet::BitStream bs;
        messages[0].second.Serialize(&bs, true);
        Framework::Networking::RPC::VoiceWhisperTargets read;
        read.Serialize(&bs, false);
        EQUALS(read.added == messages[0].second.added, true);
    });

    IT("lets a client whisper to its targets, by guid, through the link", {
        Framework::Voice::Mumble::VoiceLink link;
        Framework::Voice::Mumble::VoiceLink::Settings settings;
        settings.mode = Framework::Voice::MumbleMode::External;
        settings.self = 10;
        link.Configure(settings);
        link.ApplyTargets(true, {11, 12, 10}, {});
        EQUALS(link.GetTargetCount(), static_cast<size_t>(2));
        link.ApplyTargets(false, {13}, {11});
        EQUALS(link.GetTargetCount(), static_cast<size_t>(2));
        link.ApplyTargets(true, {}, {});
        EQUALS(link.GetTargetCount(), static_cast<size_t>(0));
    });
});
