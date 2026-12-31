/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../voice_test_devices.h"
#include "networking/network_client.h"
#include "networking/network_server.h"
#include "voice/client/voice_client.h"
#include "voice/server/voice_server.h"
#include "voice/voice_config.h"
#include "voice_stream_ut.h"

#include <glm/glm.hpp>
#include <mafianet/types.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

namespace VoiceClientTest {
    // A microphone that always has something to say: one frame of the test voice per 20ms since
    // it was opened. Whether any of it is sent is the client's push-to-talk.
    class Microphone final: public Framework::Voice::IVoiceSource {
      public:
        // How loud it is set.
        std::atomic<float> gain = 1.0f;

        bool Start() override {
            _running = true;
            _start   = std::chrono::steady_clock::now();
            _read    = 0;
            return true;
        }
        void Stop() override {
            _running = false;
        }
        bool IsRunning() const override {
            return _running;
        }
        bool ReadFrame(int16_t *out) override {
            const int64_t due = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - _start).count() / 20;
            if (!_running || _read >= due) {
                return false;
            }
            VoiceStreamTest::Voice(_read++, out);
            for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
                out[i] = static_cast<int16_t>(static_cast<float>(out[i]) * gain);
            }
            return true;
        }

        void SelectDevice(const std::string &name) override {
            _device = name;
        }
        std::string GetSelectedDevice() const override {
            return _device;
        }

      private:
        bool _running = false;
        std::string _device;
        std::chrono::steady_clock::time_point _start;
        int64_t _read = 0;
    };

    // An engine's audio, as far as a test cares: how much of whom it was handed.
    class Engine final: public Framework::Voice::IVoiceSink {
      public:
        std::unordered_map<uint64_t, int64_t> samples;
        std::unordered_map<uint64_t, double> energy;
        std::unordered_map<uint64_t, int> released;
        std::unordered_map<uint64_t, glm::vec3> placed;
        std::unordered_map<uint64_t, float> volumes;
        bool wholeFrames = true;
        // The client this engine belongs to, which it asks about the speaker it is handed, as an
        // engine that drives a mouth from the same callback would.
        Framework::Voice::VoiceClient *owner = nullptr;
        int talkingWhenSubmitted            = 0;
        // A speaker this engine removes from its client the first time it is handed anyone, and
        // what it was handed of them after that.
        uint64_t removeOnSubmit     = 0;
        bool removed                = false;
        int64_t samplesAfterRemoval = 0;

        void Submit(uint64_t speaker, const int16_t *pcm, uint32_t count) override {
            samples[speaker] += count;
            for (uint32_t i = 0; i < count; i++) {
                energy[speaker] += static_cast<double>(pcm[i]) * pcm[i];
            }
            wholeFrames = wholeFrames && count == Framework::Voice::kFrameSamples;
            if (removed && speaker == removeOnSubmit && releasedSinceRemoval) {
                samplesAfterRemoval += count;
            }
            if (owner != nullptr && removeOnSubmit != 0 && !removed && speaker != removeOnSubmit) {
                removed = true;
                owner->RemoveSpeaker(removeOnSubmit);
            }
            if (owner != nullptr) {
                talkingWhenSubmitted += owner->IsSpeakerTalking(speaker) ? 1 : 0;
            }
        }
        // Whether the removed speaker has been released and not submitted since within the same
        // tick: a frame handed over between the two is one the removal should have stopped.
        bool releasedSinceRemoval = false;

        void ReleaseSpeaker(uint64_t speaker) override {
            released[speaker]++;
            if (removed && speaker == removeOnSubmit) {
                releasedSinceRemoval = true;
            }
        }
        void PublishWorld(const Framework::Voice::ListenerTransform &, const Framework::Voice::SpeakerPlacement *speakers, size_t count) override {
            placed.clear();
            volumes.clear();
            for (size_t i = 0; i < count; i++) {
                placed[speakers[i].speaker]  = speakers[i].position;
                volumes[speakers[i].speaker] = speakers[i].volume;
            }
        }

        int64_t HeardMs(uint64_t speaker) const {
            const auto it = samples.find(speaker);
            return it != samples.end() ? it->second * 1000 / Framework::Voice::kSampleRate : 0;
        }
    };

    // A player: a connection, and the VoiceClient a game would run on it, whole.
    struct Player {
        std::unique_ptr<Framework::Networking::NetworkClient> client = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
        Microphone microphone;
        Engine engine;
        Framework::Voice::VoiceClient voice;
        glm::vec3 position {0.0f};
        // Push-to-talk, as the thread that runs this player's game reads the key.
        std::atomic<bool> key {false};

        uint64_t Guid() const {
            return static_cast<uint64_t>(MafiaNet::ToPeerGuid(client->GetPeer()->GetMyGUID()));
        }
    };

    // A real server, the real relay, and real voice clients around one listener (players[0]),
    // over loopback. The only things that are not the shipped code are the microphones, the
    // sound card and the game that would publish where everyone stands.
    //
    // The server and the listener run on the test's thread. The talkers' games run on a few
    // threads of their own, as they would on machines of their own: forty Opus encoders are more
    // than one thread's work, and a listener starved by its neighbours' encoders is not what is
    // being measured.
    class World final {
      public:
        std::unique_ptr<Framework::Networking::NetworkServer> server = std::make_unique<Framework::Networking::NetworkServer>();
        Framework::Voice::VoiceServer voice;
        std::vector<std::unique_ptr<Player>> players;
        // Whether the listener's game tells its voice client where the others stand.
        bool placeSpeakers = true;
        // Whether the talkers are kept from hearing each other. Set before Start.
        bool deafTalkers = true;

        Player &Listener() {
            return *players[0];
        }

        // `engineSink`: the listener plays through an engine sink rather than the built-in output.
        bool Start(int talkers, bool engineSink) {
            Framework::Networking::AdmissionSettings admission;
            admission.pendingConnections           = 128;
            admission.pendingConnectionsPerAddress = 128;
            admission.sessionTimeoutMs             = 20000;

            int32_t port = 0;
            std::mt19937 random(static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count()));
            for (int attempt = 0; attempt < 8 && port == 0; ++attempt) {
                port = 42000 + static_cast<int32_t>(random() % 20000);
                if (!server->Init("127.0.0.1", port, talkers + 1, "", admission)) {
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

            for (int i = 0; i < talkers + 1; i++) {
                players.push_back(std::make_unique<Player>());
                Player &player = *players.back();
                // The listener at the origin, looking down -Z at rows of the others.
                player.position = i == 0 ? glm::vec3(0.0f) : glm::vec3(static_cast<float>((i - 1) % 8) - 3.5f, 0.0f, -1.0f - static_cast<float>((i - 1) / 8));
                player.client->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
                player.client->SetOnPlayerConnectedCallback([this](MafiaNet::Packet *) {
                    _connected++;
                });
                if (!player.client->Connect("127.0.0.1", port, "", "")) {
                    return false;
                }
            }
            _pumpVoice = false;
            if (!PumpUntil([&] {
                    return _connected == talkers + 1;
                })) {
                return false;
            }

            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                for (size_t i = 0; i < players.size(); i++) {
                    router.SetPlayerPosition(players[i]->Guid(), players[i]->position);
                    // The talkers are here to be heard. Relaying forty of them to each other is
                    // sixteen hundred streams decoded in one process, which measures the machine
                    // running the test and not the listener's client.
                    router.SetPlayerDeaf(players[i]->Guid(), i != 0 && deafTalkers);
                }
            });

            for (size_t i = 0; i < players.size(); i++) {
                Player &player = *players[i];
                if (!player.voice.Init(player.client.get())) {
                    return false;
                }
                player.voice.SetSource(&player.microphone);
                // On a machine of their own each: forty RNNoise more on this one would starve the listener.
                player.voice.SetAutomaticGain(talkers <= 8);
                if (i != 0 || engineSink) {
                    player.voice.SetSink(&player.engine);
                }
            }
            _pumpVoice = true;

            constexpr size_t kGames = 4;
            for (size_t game = 0; game < kGames; game++) {
                _games.emplace_back([this, game] {
                    while (!_stop) {
                        for (size_t i = 1 + game; i < players.size(); i += kGames) {
                            Tick(*players[i]);
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                });
            }
            return true;
        }

        // Runs `read` on talker `index` between two of their ticks.
        template <typename Read>
        auto OnTalker(size_t index, Read read) {
            StopGames();
            return read(players[index]->voice);
        }

        void Pump() {
            server->Update();
            server->DrainPackets();
            voice.Update();
            // Until the talkers' threads take them over, everyone is pumped here.
            for (size_t i = 0; i < (_games.empty() ? players.size() : size_t {1}); i++) {
                players[i]->client->Update();
            }
            if (!_pumpVoice) {
                return;
            }

            // What a game's client Instance does each tick: where the camera is, where the
            // others stand, then the voice client's own update.
            Framework::Voice::VoiceClient &listener = Listener().voice;
            Framework::Voice::ListenerTransform transform;
            listener.SetListenerTransform(transform);
            listener.BeginSpeakerUpdate();
            if (placeSpeakers) {
                for (size_t i = 1; i < players.size(); i++) {
                    // Their place in the room stands in for the network id of an avatar.
                    listener.SetSpeakerPosition(players[i]->Guid(), players[i]->position, i);
                }
            }
            listener.EndSpeakerUpdate();
            listener.Update();
        }

        // One talker's game tick.
        static void Tick(Player &player) {
            player.voice.SetPushToTalk(player.key);
            player.client->Update();
            player.voice.Update();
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

        void PumpFor(int ms) {
            PumpUntil(
                [] {
                    return false;
                },
                ms);
        }

        // Talker `index` (1 and up) holds or releases their key.
        void Talk(size_t index, bool held) {
            players[index]->key = held;
        }

        void EveryoneTalks(bool held) {
            for (size_t i = 1; i < players.size(); i++) {
                Talk(i, held);
            }
        }

        void StopGames() {
            _stop = true;
            for (std::thread &game : _games) {
                game.join();
            }
            _games.clear();
        }

        ~World() {
            StopGames();
            for (auto &player : players) {
                player->voice.Shutdown();
            }
            voice.Shutdown();
            players.clear();
            server->Shutdown();
        }

      private:
        std::atomic<int> _connected {0};
        bool _pumpVoice = false;
        std::vector<std::thread> _games;
        std::atomic<bool> _stop {false};
    };
} // namespace VoiceClientTest

// The voice client a game runs, whole, against the real relay: microphone frames in at one end,
// what an engine or the sound card is given at the other.
MODULE(voice_client, {
    IT("hands an engine sink all forty people talking around it, in whole frames", {
        constexpr int kTalkers = 40;
        VoiceClientTest::World world;
        EQUALS(world.Start(kTalkers, true), true);

        world.EveryoneTalks(true);
        world.PumpFor(1000);
        VoiceClientTest::Engine &engine = world.Listener().engine;
        engine.samples.clear();
        world.PumpFor(3000);

        int whole     = 0;
        int talking   = 0;
        int animated  = 0;
        int placed    = 0;
        int64_t least = 1000000;
        int64_t most  = 0;
        for (size_t i = 1; i < world.players.size(); i++) {
            const uint64_t speaker = world.players[i]->Guid();
            least                  = std::min(least, engine.HeardMs(speaker));
            most                   = std::max(most, engine.HeardMs(speaker));
            talking += world.Listener().voice.IsSpeakerTalking(speaker) ? 1 : 0;
            animated += world.Listener().voice.GetSpeakerLevel(speaker) > 0.02f ? 1 : 0;
            placed += engine.placed.count(speaker) != 0 ? 1 : 0;
        }
        for (size_t i = 1; i < world.players.size(); i++) {
            whole += engine.HeardMs(world.players[i]->Guid()) * 100 >= most * 85 ? 1 : 0;
        }
        // Each of the forty gets at least 85% of what the best served one got, and that one
        // most of the three seconds. Measured against each other, not the wall clock: a slow runner
        // pumps fewer frames in three seconds for everyone, and a starved speaker still stands out.
        GREATEREQ(most, static_cast<int64_t>(2400));
        GREATEREQ(least * 100, most * 85);
        EQUALS(whole, kTalkers);
        EQUALS(talking, kTalkers);
        EQUALS(animated, kTalkers);
        EQUALS(placed, kTalkers);
        EQUALS(engine.wholeFrames, true);
        // Nobody hears themselves, and nobody was dropped to make room.
        EQUALS(engine.HeardMs(world.Listener().Guid()), static_cast<int64_t>(0));
        EQUALS(engine.released.empty(), true);
    });

    IT("plays forty people through the built-in output without a gap", {
        constexpr int kTalkers = 40;
        VoiceTestDevices::playbackAvailable = true;
        VoiceClientTest::World world;
        EQUALS(world.Start(kTalkers, false), true);

        world.EveryoneTalks(true);
        world.PumpFor(1000);
        VoiceTestDevices::Reset();
        world.PumpFor(3000);

        const uint64_t blocks  = VoiceTestDevices::blocks;
        const uint64_t audible = VoiceTestDevices::audibleBlocks;
        // The sound card asked every 10ms and was given voices all but every time.
        GREATEREQ(blocks, 250ull);
        GREATEREQ(audible * 100, blocks * 98);
        // Forty voices summed stay inside the limiter's ceiling, in both ears.
        LESSEREQ(VoiceTestDevices::peakLeft.load(), 1.0f);
        LESSEREQ(VoiceTestDevices::peakRight.load(), 1.0f);
        GREATER(VoiceTestDevices::peakLeft.load(), 0.05f);
        GREATER(VoiceTestDevices::peakRight.load(), 0.05f);
    });

    IT("keeps a lecturer whole for a listener while the rest of the class talks in turns", {
        constexpr int kTalkers = 40;
        VoiceClientTest::World world;
        EQUALS(world.Start(kTalkers, true), true);

        // Talker 1 never lets go of the key. The others hold it half a second in every two,
        // staggered: a dozen microphones open at any moment, and never the same dozen.
        const auto start  = std::chrono::steady_clock::now();
        const auto driver = [&] {
            const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            world.Talk(1, true);
            for (size_t i = 2; i < world.players.size(); i++) {
                world.Talk(i, ((ms + static_cast<int64_t>(i) * 230) % 2000) < 500);
            }
            return false;
        };
        world.PumpUntil(driver, 1000);
        VoiceClientTest::Engine &engine = world.Listener().engine;
        engine.samples.clear();
        world.PumpUntil(driver, 4000);

        GREATEREQ(engine.HeardMs(world.players[1]->Guid()), static_cast<int64_t>(3700));
        int students = 0;
        for (size_t i = 2; i < world.players.size(); i++) {
            students += engine.HeardMs(world.players[i]->Guid()) >= 800 ? 1 : 0;
        }
        EQUALS(students, kTalkers - 1);
    });

    IT("stops showing a speaker as talking after their sentence, and lets them go after their silence", {
        VoiceClientTest::World world;
        EQUALS(world.Start(2, true), true);
        const uint64_t speaker = world.players[1]->Guid();
        Framework::Voice::VoiceClient &listener = world.Listener().voice;

        world.Talk(1, true);
        world.PumpFor(800);
        // Talking from their first packet, but heard only once their buffer has filled: on a runner that starts them
        // late, that is still ahead.
        const bool heard = world.PumpUntil([&] { return listener.IsSpeakerTalking(speaker) && listener.GetSpeakerLevel(speaker) > 0.02f; }, 5000);
        EQUALS(heard, true);
        // The other player, who said nothing, is not talking and holds nothing.
        EQUALS(listener.IsSpeakerTalking(world.players[2]->Guid()), false);

        world.Talk(1, false);
        world.PumpFor(Framework::Voice::kDefaultPushToTalkReleaseMs + Framework::Voice::kSpeakerTalkingHoldMs + 300);
        EQUALS(listener.IsSpeakerTalking(speaker), false);
        EQUALS(listener.GetSpeakerLevel(speaker), 0.0f);
        EQUALS(world.Listener().engine.released.count(speaker), static_cast<size_t>(0));

        world.PumpFor(Framework::Voice::kSpeakerSilenceTimeoutMs);
        EQUALS(world.Listener().engine.released[speaker], 1);

        // And they are heard again the moment they speak again.
        world.Listener().engine.samples.clear();
        world.Talk(1, true);
        world.PumpFor(1000);
        GREATEREQ(world.Listener().engine.HeardMs(speaker), static_cast<int64_t>(800));
    });

    IT("plays nothing of a speaker the game has not placed, and plays them once it has", {
        VoiceTestDevices::playbackAvailable = true;
        VoiceClientTest::World world;
        world.placeSpeakers = false;
        EQUALS(world.Start(3, false), true);

        world.EveryoneTalks(true);
        world.PumpFor(600);
        VoiceTestDevices::Reset();
        world.PumpFor(800);
        EQUALS(VoiceTestDevices::audibleBlocks.load(), 0ull);
        // Heard all the same: the indicator does not wait for a position.
        EQUALS(world.Listener().voice.IsSpeakerTalking(world.players[1]->Guid()), true);

        world.placeSpeakers = true;
        world.PumpFor(200);
        VoiceTestDevices::Reset();
        world.PumpFor(1000);
        const uint64_t blocks  = VoiceTestDevices::blocks;
        const uint64_t audible = VoiceTestDevices::audibleBlocks;
        GREATEREQ(blocks, 80ull);
        GREATEREQ(audible * 100, blocks * 95);
    });

    IT("lets an engine sink ask about the speaker it is being handed", {
        // Submit runs with nothing of the client's locked: a sink that reads the talking state
        // from inside it returns, where it would once have waited on itself for ever.
        VoiceClientTest::World world;
        EQUALS(world.Start(2, true), true);
        world.Listener().engine.owner = &world.Listener().voice;

        world.Talk(1, true);
        world.PumpFor(800);
        GREATER(world.Listener().engine.talkingWhenSubmitted, 20);
        world.Listener().engine.owner = nullptr;
    });

    IT("gives an engine sink whole frames from the first one after taking over from the sound card", {
        VoiceTestDevices::playbackAvailable = true;
        VoiceClientTest::World world;
        EQUALS(world.Start(3, false), true);

        // The sound card plays in blocks of 480, and is stopped wherever that leaves each speaker.
        world.EveryoneTalks(true);
        world.PumpFor(805);
        world.Listener().voice.SetSink(&world.Listener().engine);
        world.PumpFor(1000);

        VoiceClientTest::Engine &engine = world.Listener().engine;
        EQUALS(engine.wholeFrames, true);
        for (size_t i = 1; i < world.players.size(); i++) {
            GREATEREQ(engine.HeardMs(world.players[i]->Guid()), static_cast<int64_t>(800));
        }
    });

    IT("drops what came due during a long frame instead of playing it late", {
        // The game stops for 600ms. A sound card would have played through it; an engine sink is
        // handed the last 200ms and the rest is gone, so the voices are not 400ms behind after.
        VoiceClientTest::World world;
        EQUALS(world.Start(2, true), true);
        VoiceClientTest::Engine &engine = world.Listener().engine;
        const uint64_t speaker          = world.players[1]->Guid();

        world.Talk(1, true);
        world.PumpFor(1000);
        const int64_t before = engine.HeardMs(speaker);

        // Only the listener's game hitches; the talker and the relay carry on.
        const auto hitch = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
        while (std::chrono::steady_clock::now() < hitch) {
            world.server->Update();
            world.server->DrainPackets();
            world.voice.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        world.Pump();
        const int64_t caughtUp = engine.HeardMs(speaker) - before;
        LESSEREQ(caughtUp, static_cast<int64_t>(200));

        // And from there it is a second of audio a second, with nothing left over to play late.
        const int64_t resumed = engine.HeardMs(speaker);
        world.PumpFor(1000);
        const int64_t after = engine.HeardMs(speaker) - resumed;
        GREATEREQ(after, static_cast<int64_t>(900));
        LESSEREQ(after, static_cast<int64_t>(1060));

        // What is being played is what is being said: when the talker stops, so does the audio,
        // within the release delay and the jitter buffer. Had the 400ms the hitch left been kept
        // waiting, it would still be coming out now.
        world.Talk(1, false);
        world.PumpFor(Framework::Voice::kDefaultPushToTalkReleaseMs + 300);
        const int64_t stopped = engine.HeardMs(speaker);
        world.PumpFor(500);
        EQUALS(engine.HeardMs(speaker) - stopped, static_cast<int64_t>(0));
    });

    IT("hands a sink nothing more of a speaker it removed from inside Submit", {
        VoiceClientTest::World world;
        EQUALS(world.Start(2, true), true);
        VoiceClientTest::Engine &engine = world.Listener().engine;

        world.EveryoneTalks(true);
        world.PumpFor(600);
        // Stopped for 150ms, so the next tick takes several frames of both speakers at once and
        // the removal lands between them.
        const auto hitch = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        while (std::chrono::steady_clock::now() < hitch) {
            world.server->Update();
            world.server->DrainPackets();
            world.voice.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        engine.owner          = &world.Listener().voice;
        engine.removeOnSubmit = world.players[2]->Guid();
        world.Pump();
        engine.owner = nullptr;

        EQUALS(engine.removed, true);
        EQUALS(engine.releasedSinceRemoval, true);
        EQUALS(engine.samplesAfterRemoval, static_cast<int64_t>(0));
    });

    IT("keeps the talkers' pace on a machine with no sound card", {
        // Nothing plays the streams from a device thread, so Update does: the indicators and the
        // mouths still follow the voices, and nothing piles up for a device plugged in later.
        VoiceTestDevices::playbackAvailable = false;
        VoiceClientTest::World world;
        EQUALS(world.Start(3, false), true);

        world.EveryoneTalks(true);
        world.PumpFor(1500);
        const uint64_t speaker = world.players[1]->Guid();
        EQUALS(world.Listener().voice.IsSpeakerTalking(speaker), true);
        GREATER(world.Listener().voice.GetSpeakerLevel(speaker), 0.02f);
        VoiceTestDevices::playbackAvailable = true;
    });

    IT("hears nothing with voice turned off, and everyone again once it is back on", {
        VoiceClientTest::World world;
        EQUALS(world.Start(3, true), true);
        VoiceClientTest::Engine &engine = world.Listener().engine;

        world.EveryoneTalks(true);
        world.PumpFor(800);
        GREATER(engine.HeardMs(world.players[1]->Guid()), static_cast<int64_t>(400));

        world.Listener().voice.SetEnabled(false);
        world.PumpFor(200);
        engine.samples.clear();
        world.PumpFor(600);
        EQUALS(engine.samples.empty(), true);
        EQUALS(world.Listener().voice.IsSpeakerTalking(world.players[1]->Guid()), false);

        world.Listener().voice.SetEnabled(true);
        world.PumpFor(1000);
        for (size_t i = 1; i < world.players.size(); i++) {
            GREATER(engine.HeardMs(world.players[i]->Guid()), static_cast<int64_t>(500));
        }
    });

    IT("keeps a player's volume while they are out of the world or voice is off, and gives a mix none", {
        VoiceClientTest::World world;
        EQUALS(world.Start(2, true), true);
        VoiceClientTest::Engine &engine      = world.Listener().engine;
        Framework::Voice::VoiceClient &voice = world.Listener().voice;
        const uint64_t quiet                 = world.players[1]->Guid();
        const uint64_t other                 = world.players[2]->Guid();
        const auto hears                     = [&] {
            return engine.volumes.contains(quiet) && engine.volumes.contains(other);
        };

        // Before either was ever heard or placed.
        world.placeSpeakers = false;
        voice.SetPlayerVolume(1, 2.5f);
        world.EveryoneTalks(true);
        world.PumpFor(200);
        EQUALS(engine.volumes.empty(), true);
        world.placeSpeakers = true;
        EQUALS(world.PumpUntil(hears), true);
        EQUALS(engine.volumes[quiet], 2.5f);
        EQUALS(engine.volumes[other], 1.0f);
        EQUALS(voice.GetMasterVolume(), 1.0f);

        world.placeSpeakers = false;
        world.PumpFor(100);
        EQUALS(engine.volumes.empty(), true);
        world.placeSpeakers = true;
        EQUALS(world.PumpUntil(hears), true);
        EQUALS(engine.volumes[quiet], 2.5f);

        voice.SetEnabled(false);
        world.PumpFor(100);
        voice.SetEnabled(true);
        engine.volumes.clear();
        EQUALS(world.PumpUntil(hears), true);
        EQUALS(engine.volumes[quiet], 2.5f);

        // A crowd's mix that comes as this player holds others too.
        Framework::Networking::RPC::VoiceCrowdTalkers crowd;
        crowd.mixes.push_back({quiet, true, {other}});
        voice.OnCrowdTalkers(crowd);
        world.PumpFor(20);
        EQUALS(engine.volumes[quiet], 1.0f);
        Framework::Networking::RPC::VoiceCrowdTalkers over;
        over.gone = {quiet, other};
        voice.OnCrowdTalkers(over);
        world.PumpFor(20);
        EQUALS(engine.volumes[quiet], 2.5f);

        voice.SetPlayerVolume(1, std::numeric_limits<float>::quiet_NaN());
        EQUALS(voice.GetPlayerVolume(1), 2.5f);
        voice.SetPlayerVolume(1, 9.0f);
        EQUALS(voice.GetPlayerVolume(1), 4.0f);
        voice.SetPlayerVolume(1, -1.0f);
        EQUALS(voice.GetPlayerVolume(1), 0.0f);

        // The next server's ids are not this one's.
        voice.Shutdown();
        EQUALS(voice.GetPlayerVolume(1), 1.0f);
    });

    IT("sends a quiet microphone at the level of the others, unless told not to", {
        VoiceClientTest::World world;
        EQUALS(world.Start(2, true), true);
        const uint64_t levelled = world.players[1]->Guid();
        const uint64_t asItIs   = world.players[2]->Guid();
        for (size_t i = 1; i <= 2; i++) {
            world.players[i]->microphone.gain = 0.25f;
        }
        world.players[2]->voice.SetAutomaticGain(false);
        VoiceClientTest::Engine &engine = world.Listener().engine;
        world.EveryoneTalks(true);
        world.PumpFor(6000);
        engine.energy.clear();
        world.PumpFor(1000);
        GREATER(engine.energy[asItIs], 0.0);
        // Twice as loud, at the least.
        GREATER(engine.energy[levelled], engine.energy[asItIs] * 4.0);
    });

    IT("sends a pause as one marker and silence, not as frames", {
        // What a listener is sent of a talker who holds the key through a silence is counted at
        // the relay: speech costs a packet a frame, the pause costs one.
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        world.Talk(1, true);
        world.PumpFor(1000);
        world.Talk(1, false);
        world.PumpFor(1000);

        const int64_t heard = world.Listener().engine.HeardMs(world.players[1]->Guid());
        // A second of speech plus the release delay, and none of the second of silence.
        GREATEREQ(heard, static_cast<int64_t>(900));
        LESSEREQ(heard, static_cast<int64_t>(1000 + Framework::Voice::kDefaultPushToTalkReleaseMs + 120));
        EQUALS(world.OnTalker(1, [](Framework::Voice::VoiceClient &talker) {
            return talker.IsTransmitting() || talker.IsLocalTalking();
        }),
            false);
    });
});
