/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "devtools_ut.h"
#include "voice_client_ut.h"

#include "devtools/devtools.h"
#include "gui/media_access.h"
#include "integrations/client/devtools/client_commands.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The client's own commands, on a client's network and voice without the game around them.
namespace ClientInspectionTest {
    struct Rig final {
        VoiceClientTest::Player &player;
        Framework::Integrations::Client::ClientState state;
        std::vector<std::string> said;
        std::unique_ptr<Framework::Devtools::Devtools> devtools;
        uint64_t ticks = 0;

        explicit Rig(VoiceClientTest::Player &of): player(of) {
            const auto replication = [this] {
                return player.client->GetReplicationManager();
            };
            const auto resources = []() -> Framework::Scripting::ResourceManager * {
                return nullptr;
            };
            devtools = Framework::Devtools::MakeDevtools({.role = "client", .name = "client", .replication = replication, .resources = resources});
            Framework::Integrations::Client::RegisterClientCommands(*devtools, {.network = *player.client,
                .voice                                                                   = player.voice,
                .replication                                                             = replication,
                .state =
                    [this] {
                        return state;
                    },
                .sendChat =
                    [this](const std::string &text) {
                        said.push_back(text);
                    }});
        }

        void Tick() {
            devtools->ServiceTick(++ticks);
            devtools->ServiceScripts();
        }
        nlohmann::json Call(const std::string &name, nlohmann::json params = nlohmann::json::object()) {
            auto ticket = devtools->Commands().Submit(name, std::move(params));
            Tick();
            nlohmann::json answer = ticket.result.get();
            // So that a test reading it fails rather than throws.
            if (!answer["ok"].get<bool>()) {
                answer["result"] = nlohmann::json::object();
            }
            return answer;
        }
    };
} // namespace ClientInspectionTest

MODULE(client_inspection, {
    IT("tells what a client that is not connected knows, and refuses what needs a server", {
        VoiceClientTest::Player player;
        ClientInspectionTest::Rig rig(player);
        rig.state.mod                    = "demo";
        rig.state.phase                  = Framework::Integrations::Client::ConnectionPhase::Downloading;
        rig.state.download.downloading   = true;
        rig.state.download.queuePosition = 2;
        rig.state.download.bytesTotal    = 100;
        rig.state.consentBytes           = 7;

        const auto info = rig.Call("host.info")["result"];
        EQUALS(info["role"] == "client" && info["mod"] == "demo", true);
        const auto status = rig.Call("net.status")["result"];
        EQUALS(status["state"] == "disconnected" && status["phase"] == "downloading", true);
        const auto delivery = rig.Call("delivery.status")["result"];
        EQUALS(delivery["join"]["queuePosition"] == 2 && delivery["join"]["bytesTotal"] == 100 && delivery["deferred"]["queuePosition"].is_null() && delivery["consentBytes"] == 7, true);

        EQUALS(rig.Call("chat.say", {{"text", "hello"}})["ok"].get<bool>(), false);
        EQUALS(rig.said.empty(), true);
        EQUALS(rig.Call("net.replication.entities")["ok"].get<bool>(), false);
        STREQUALS(rig.Call("voice.audio.speak", {{"seconds", 1}}).value("error", std::string()).c_str(), "not connected");
    });

    IT("changes the audio settings it is given and leaves the others", {
        VoiceClientTest::Player player;
        ClientInspectionTest::Rig rig(player);
        const auto before = rig.Call("voice.status")["result"];
        const auto after  = rig.Call("voice.audio.set", {{"mode", "voiceActivation"}, {"threshold", 0.25}, {"volume", 2}, {"tier", "whisper"}})["result"];
        EQUALS(after["mode"] == "voiceActivation" && after["threshold"] == 0.25 && after["volume"] == 2.0, true);
        EQUALS(after["noiseSuppression"] == before["noiseSuppression"] && after["enabled"] == before["enabled"], true);
        EQUALS(rig.Call("voice.status")["result"]["tier"] == "whisper", true);
        EQUALS(rig.Call("voice.audio.set", {{"volume", 5}})["ok"].get<bool>(), false);
        EQUALS(rig.Call("voice.audio.inputs")["result"]["inputs"].is_array(), true);
    });

    IT("talks without a microphone, is heard, and gives the microphone back", {
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        if (world.players.size() != 2) {
            break;
        }
        // This thread runs the talker's game from here on.
        world.StopGames();
        VoiceClientTest::Player &talker = *world.players[1];
        ClientInspectionTest::Rig rig(talker);
        const auto run = [&](auto done) {
            return world.PumpUntil([&] {
                VoiceClientTest::World::Tick(talker);
                rig.Tick();
                return done();
            });
        };
        EQUALS(rig.Call("chat.say", {{"text", "hello"}})["ok"].get<bool>(), true);
        EQUALS(rig.said.size(), size_t {1});

        // Its threads may have been stopped before the talker's first tick, which opens the voice session.
        EQUALS(run([&] {
            return talker.microphone.IsRunning();
        }), true);
        const float threshold = talker.voice.GetVoiceActivationThreshold();
        // The key is up: nothing but the command can open the gate.
        EQUALS(rig.Call("voice.audio.speak", {{"seconds", 1.5}})["result"].value("frames", 0), 75);
        EQUALS(rig.Call("voice.audio.set", {{"mode", "pushToTalk"}})["ok"].get<bool>(), false);
        EQUALS(run([&] {
            return world.Listener().engine.HeardMs(talker.Guid()) >= 1000;
        }), true);
        EQUALS(run([&] {
            return talker.voice.GetSource() == &talker.microphone;
        }), true);
        EQUALS(talker.voice.GetTransmitMode() == Framework::Voice::TransmitMode::PushToTalk, true);
        EQUALS(talker.voice.GetVoiceActivationThreshold(), threshold);
        EQUALS(talker.microphone.IsRunning(), true);
        EQUALS(rig.Call("voice.status")["result"].value("simulatedFramesLeft", -1), 0);

        // What a script sets meanwhile is what the player is left with.
        EQUALS(rig.Call("voice.audio.speak", {{"seconds", 0.1}})["ok"].get<bool>(), true);
        talker.voice.SetVoiceActivationThreshold(0.5f);
        talker.voice.SetCaptureDevice("headset");
        EQUALS(run([&] {
            return talker.voice.GetSource() == &talker.microphone;
        }), true);
        EQUALS(talker.voice.GetVoiceActivationThreshold(), 0.5f);
        STREQUALS(talker.voice.GetCaptureDevice().c_str(), "headset");
        EQUALS(talker.microphone.IsRunning(), true);
        EQUALS(talker.voice.GetTransmitMode() == Framework::Voice::TransmitMode::PushToTalk, true);

        // A microphone the game takes back meanwhile may be gone: it is not touched again.
        EQUALS(rig.Call("voice.audio.speak", {{"seconds", 10}})["ok"].get<bool>(), true);
        talker.voice.SetCaptureDevice("webcam");
        talker.voice.SetSource(nullptr);
        EQUALS(run([&] {
            return rig.Call("voice.status")["result"].value("simulatedFramesLeft", -1) == 0;
        }), true);
        STREQUALS(talker.microphone.GetSelectedDevice().c_str(), "headset");
        talker.voice.SetSource(&talker.microphone);

        // Gone in the middle of a sentence: the voice client is left with no source of ours.
        EQUALS(rig.Call("voice.audio.speak", {{"seconds", 10}})["ok"].get<bool>(), true);
        const auto *speech = talker.voice.GetSource();
        rig.devtools.reset();
        EQUALS(talker.voice.GetSource() != speech, true);
    });

    IT("tells the question, the captures and the saved answers of pages' microphone and camera", {
        const auto none = Framework::Integrations::Client::MediaAccessJson(nullptr);
        EQUALS(none["asking"].is_null() && none["captures"].empty() && none["saved"].empty(), true);

        Framework::GUI::MediaAccess access;
        access.SetOnPrompt([](const Framework::GUI::MediaAccessRequest *) {});
        access.SetServer("play.example.org", 27015);
        access.SetPermission(access.GetServer(), "owlpost", {true, false}, Framework::GUI::MediaPermission::Allow);
        access.SetCapture(3, "owlpost", {true, false});
        access.Request(4, "duels", "fw://resources", {false, true}, [](bool) {});
        const auto told = Framework::Integrations::Client::MediaAccessJson(&access);
        STREQUALS(told["asking"]["resource"].get<std::string>().c_str(), "duels");
        EQUALS(told["asking"]["camera"].get<bool>(), true);
        EQUALS(told["captures"][0]["view"].get<int>(), 3);
        STREQUALS(told["saved"][0]["microphone"].get<std::string>().c_str(), "allow");
        STREQUALS(told["saved"][0]["camera"].get<std::string>().c_str(), "ask");
    });
})
