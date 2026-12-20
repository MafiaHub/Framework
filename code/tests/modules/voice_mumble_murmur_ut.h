/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/mumble/voice_link.h"
#include "voice/mumble/voice_session.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace VoiceMumbleMurmurTest {
    // FW_MUMBLE_TEST_SERVER=host:port[:password] names a running murmurd; unset, the module skips.
    struct Target {
        std::string host;
        uint16_t port = 0;
        std::string password;
        bool valid = false;
    };

    inline Target ReadTarget() {
        Target target;
        const char *value = std::getenv("FW_MUMBLE_TEST_SERVER");
        if (value == nullptr) {
            return target;
        }
        const std::string text(value);
        const size_t first = text.find(':');
        if (first == std::string::npos) {
            return target;
        }
        const size_t second = text.find(':', first + 1);
        target.host         = text.substr(0, first);
        target.port         = static_cast<uint16_t>(std::atoi(text.substr(first + 1, second == std::string::npos ? std::string::npos : second - first - 1).c_str()));
        target.password     = second == std::string::npos ? std::string() : text.substr(second + 1);
        target.valid        = !target.host.empty() && target.port != 0;
        return target;
    }

    inline int64_t NowMs() {
        return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    struct Client {
        Framework::Voice::Mumble::VoiceLink link;
        uint64_t guid = 0;
        std::map<uint64_t, int> heard;
        std::vector<uint64_t> speakers;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};

        void Configure(const Target &target, uint64_t self, bool tcpOnly) {
            guid = self;
            Framework::Voice::Mumble::VoiceLink::Settings settings;
            settings.mode     = Framework::Voice::MumbleMode::External;
            settings.host     = target.host;
            settings.port     = target.port;
            settings.password = target.password;
            settings.gameHost = target.host;
            settings.self     = self;
            settings.tcpOnly  = tcpOnly;
            link.Configure(settings);
        }

        void Pump() {
            link.Update(NowMs());
            link.GetActiveSpeakers(speakers);
            for (const uint64_t speaker : speakers) {
                while (link.ReceiveFrameFrom(speaker, pcm.data())) {
                    heard[speaker]++;
                }
            }
        }

        int Heard(uint64_t speaker) const {
            const auto it = heard.find(speaker);
            return it != heard.end() ? it->second : 0;
        }
    };

    inline bool WaitFor(std::vector<Client *> clients, const std::function<bool()> &done, int timeoutMs) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            for (Client *client : clients) {
                client->Pump();
            }
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return done();
    }

    inline Framework::Voice::Mumble::VoiceSession *SessionOf(Client &client) {
        return client.link.IsConnected() ? client.link.GetSession() : nullptr;
    }

    inline bool WaitTargetsRegistered(std::vector<Client *> clients, Client &talker, size_t expected, int timeoutMs = 3000) {
        return WaitFor(
            clients,
            [&] {
                const auto *session = SessionOf(talker);
                return session != nullptr && session->GetRegisteredTargetCount() == expected;
            },
            timeoutMs);
    }

    inline bool Talk(std::vector<Client *> clients, Client &talker, uint32_t frames, const std::function<bool()> &done = {}, int quietMs = 300) {
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t f = 0; f < frames; f++) {
            for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
                const double t = static_cast<double>(f * Framework::Voice::kFrameSamples + i) / Framework::Voice::kSampleRate;
                pcm[i]         = static_cast<int16_t>(8000.0 * std::sin(2.0 * 3.14159265358979 * 220.0 * t));
            }
            talker.link.SendFrame(pcm.data());
            for (Client *client : clients) {
                client->Pump();
            }
            std::this_thread::sleep_until(start + std::chrono::milliseconds(20 * (f + 1)));
        }
        if (done) {
            return WaitFor(clients, done, 3000);
        }
        WaitFor(
            clients,
            [] {
                return false;
            },
            quietMs);
        return true;
    }
} // namespace VoiceMumbleMurmurTest

// External mode against a real murmurd, which has to be started first (see docs/voice_mumble.md,
// "Testing against murmurd"). Each client whispers to exactly the players the game server says its
// voice reaches, since murmurd itself routes by channel, not by position.
MODULE(voice_mumble_murmur, {
    const VoiceMumbleMurmurTest::Target target = VoiceMumbleMurmurTest::ReadTarget();

    IT("whispers to the players the game server names, and to no one else", {
        if (!target.valid) {
            SKIP();
        }
        VoiceMumbleMurmurTest::Client talker;
        VoiceMumbleMurmurTest::Client listener;
        VoiceMumbleMurmurTest::Client bystander;
        talker.Configure(target, 81001, false);
        listener.Configure(target, 81002, false);
        bystander.Configure(target, 81003, true);
        const std::vector<VoiceMumbleMurmurTest::Client *> all = {&talker, &listener, &bystander};

        EQUALS(VoiceMumbleMurmurTest::WaitFor(
                   all,
                   [&] {
                       const auto *talkerSession    = VoiceMumbleMurmurTest::SessionOf(talker);
                       const auto *listenerSession  = VoiceMumbleMurmurTest::SessionOf(listener);
                       const auto *bystanderSession = VoiceMumbleMurmurTest::SessionOf(bystander);
                       return talkerSession != nullptr && listenerSession != nullptr && bystanderSession != nullptr && talkerSession->GetKnownSpeakerCount() >= 2 && bystanderSession->GetKnownSpeakerCount() >= 2;
                   },
                   10000),
            true);
        // The UDP crypt agrees with murmurd's, both ways.
        EQUALS(VoiceMumbleMurmurTest::WaitFor(
                   all,
                   [&] {
                       const auto *talkerSession   = VoiceMumbleMurmurTest::SessionOf(talker);
                       const auto *listenerSession = VoiceMumbleMurmurTest::SessionOf(listener);
                       return talkerSession != nullptr && listenerSession != nullptr && talkerSession->IsUdpActive() && listenerSession->IsUdpActive();
                   },
                   8000),
            true);

        talker.link.ApplyTargets(true, {listener.guid}, {});
        EQUALS(VoiceMumbleMurmurTest::WaitTargetsRegistered(all, talker, 1), true);
        EQUALS(VoiceMumbleMurmurTest::Talk(all, talker, 50,
                   [&] {
                       return listener.Heard(talker.guid) > 35;
                   }),
            true);
        GREATER(listener.Heard(talker.guid), 35);
        EQUALS(bystander.Heard(talker.guid), 0);

        // The bystander comes into range: the next change adds them, over its TLS-tunnelled voice.
        talker.link.ApplyTargets(false, {bystander.guid}, {});
        EQUALS(VoiceMumbleMurmurTest::WaitTargetsRegistered(all, talker, 2), true);
        listener.heard.clear();
        bystander.heard.clear();
        EQUALS(VoiceMumbleMurmurTest::Talk(all, talker, 50,
                   [&] {
                       return listener.Heard(talker.guid) > 35 && bystander.Heard(talker.guid) > 35;
                   }),
            true);
        GREATER(listener.Heard(talker.guid), 35);
        GREATER(bystander.Heard(talker.guid), 35);

        // Nobody in range: nothing is sent at all.
        talker.link.ApplyTargets(true, {}, {});
        EQUALS(VoiceMumbleMurmurTest::WaitTargetsRegistered(all, talker, 0), true);
        listener.heard.clear();
        bystander.heard.clear();
        const auto *talkerBefore = VoiceMumbleMurmurTest::SessionOf(talker);
        EQUALS(talkerBefore != nullptr, true);
        const uint64_t encodedBefore = talkerBefore != nullptr ? talkerBefore->GetStats().framesEncoded : 0;
        VoiceMumbleMurmurTest::Talk(all, talker, 25);
        EQUALS(listener.Heard(talker.guid), 0);
        const auto *talkerAfter = VoiceMumbleMurmurTest::SessionOf(talker);
        EQUALS(talkerAfter != nullptr, true);
        if (talkerAfter != nullptr) {
            EQUALS(talkerAfter->GetStats().framesEncoded, encodedBefore);
        }

        // A tunnelled talker reaches a UDP listener too.
        bystander.link.ApplyTargets(true, {listener.guid}, {});
        EQUALS(VoiceMumbleMurmurTest::WaitTargetsRegistered(all, bystander, 1), true);
        listener.heard.clear();
        EQUALS(VoiceMumbleMurmurTest::Talk(all, bystander, 50,
                   [&] {
                       return listener.Heard(bystander.guid) > 35;
                   }),
            true);
        GREATER(listener.Heard(bystander.guid), 35);
    });

    IT("replaces the connection a player left behind, as murmurd does for its name", {
        if (!target.valid) {
            SKIP();
        }
        // murmurd disconnects the older session of a name without a certificate ("ghost"), which is
        // what a client reconnecting before murmurd noticed its old connection die needs.
        VoiceMumbleMurmurTest::Client old;
        old.Configure(target, 82001, false);
        EQUALS(VoiceMumbleMurmurTest::WaitFor(
                   {&old},
                   [&] {
                       return old.link.IsConnected();
                   },
                   10000),
            true);
        VoiceMumbleMurmurTest::Client fresh;
        fresh.Configure(target, 82001, false);
        EQUALS(VoiceMumbleMurmurTest::WaitFor(
                   {&old, &fresh},
                   [&] {
                       return fresh.link.IsConnected() && old.link.GetFailures() > 0;
                   },
                   10000),
            true);
        // Left alone, the old one would take the name back on its next attempt: stop it.
        old.link.Reset();
        EQUALS(VoiceMumbleMurmurTest::WaitFor(
                   {&fresh},
                   [&] {
                       return fresh.link.IsConnected();
                   },
                   3000),
            true);
    });

    IT("is refused with a wrong password and keeps retrying slowly", {
        if (!target.valid || target.password.empty()) {
            SKIP();
        }
        VoiceMumbleMurmurTest::Target wrong = target;
        wrong.password                      = target.password + "-wrong";
        VoiceMumbleMurmurTest::Client client;
        client.Configure(wrong, 83001, false);
        EQUALS(VoiceMumbleMurmurTest::WaitFor(
                   {&client},
                   [&] {
                       return client.link.GetFailures() > 0;
                   },
                   10000),
            true);
        EQUALS(client.link.IsConnected(), false);
    });
});
