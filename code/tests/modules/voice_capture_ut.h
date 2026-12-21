/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/network_client.h"
#include "voice/client/frame_signal.h"
#include "voice/client/voice_client.h"
#include "voice/voice_config.h"
#include "voice_client_ut.h"
#include "voice_stream_ut.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

namespace VoiceCaptureTest {
    using Clock = std::chrono::steady_clock;

    int64_t SinceUs(Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - from).count();
    }

    // A source the test feeds by hand, standing in for an engine's microphone. It records how
    // long each frame waited to be read, and whether VoiceClient ever had two of its methods
    // running at once.
    class FedSource final: public Framework::Voice::IVoiceSource {
      public:
        explicit FedSource(bool signals): _signals(signals) {}

        bool Start() override {
            const Call call(*this);
            _running = true;
            return true;
        }
        void Stop() override {
            const Call call(*this);
            _running = false;
        }
        bool IsRunning() const override {
            const Call call(*this);
            return _running;
        }
        bool ReadFrame(int16_t *out) override {
            const Call call(*this);
            if (!_running || _read.load() >= _fed.load()) {
                return false;
            }
            const int64_t at = _fedAtUs.load();
            if (readDelayMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(readDelayMs.load()));
            }
            VoiceStreamTest::Voice(_read.load(), out);
            _read++;
            _worstWaitUs = std::max<int64_t>(_worstWaitUs.load(), SinceUs(_epoch) - at);
            return true;
        }
        bool SetFrameSignal(Framework::Voice::FrameSignal *signal) override {
            const Call call(*this);
            _signal = signal;
            return _signals;
        }
        std::string GetSelectedDevice() const override {
            const Call call(*this);
            return {};
        }

        // What a capture callback does: one frame made readable, then the signal.
        void Feed() {
            _fedAtUs = SinceUs(_epoch);
            _fed++;
            if (Framework::Voice::FrameSignal *signal = _signal.load()) {
                signal->Notify();
            }
        }

        // Starts it without a session, as a device that is already open would be.
        void Open() {
            _running = true;
        }

        int64_t Read() const {
            return _read.load();
        }
        int64_t WorstWaitUs() const {
            return _worstWaitUs.load();
        }
        bool Overlapped() const {
            return _overlapped.load();
        }
        bool Signalled() const {
            return _signal.load() != nullptr;
        }

        // How long each ReadFrame takes, as a slow engine source (or an encoder) would.
        std::atomic<int> readDelayMs {0};

      private:
        // Counts the calls in flight; two at once is what VoiceClient promises never happens.
        struct Call {
            explicit Call(const FedSource &source): _source(source) {
                if (_source._inCall.fetch_add(1) != 0) {
                    _source._overlapped = true;
                }
            }
            ~Call() {
                _source._inCall.fetch_sub(1);
            }
            const FedSource &_source;
        };

        const bool _signals;
        const Clock::time_point _epoch = Clock::now();
        std::atomic<bool> _running {false};
        std::atomic<int64_t> _fed {0};
        std::atomic<int64_t> _read {0};
        std::atomic<int64_t> _fedAtUs {0};
        std::atomic<int64_t> _worstWaitUs {0};
        std::atomic<Framework::Voice::FrameSignal *> _signal {nullptr};
        mutable std::atomic<int> _inCall {0};
        mutable std::atomic<bool> _overlapped {false};
    };

    // Feeds `source` `frames` frames, one per 20ms, as a sound card would, and waits until the
    // capture thread has read them all.
    bool FeedLikeASoundCard(FedSource &source, int frames) {
        for (int i = 0; i < frames; i++) {
            source.Feed();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const auto deadline = Clock::now() + std::chrono::seconds(2);
        while (source.Read() < frames && Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return source.Read() == frames;
    }
} // namespace VoiceCaptureTest

// VoiceClient's capture thread: woken by the source rather than a timer, and never holding the
// game thread while it reads or encodes.
MODULE(voice_capture, {
    IT("reads a frame as soon as the source signals it, not on the next poll", {
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

        VoiceCaptureTest::FedSource source(true);
        source.Open();
        voice.SetSource(&source);
        EQUALS(source.Signalled(), true);

        EQUALS(VoiceCaptureTest::FeedLikeASoundCard(source, 25), true);
        // Without the signal a frame waits for the backstop, kCaptureSignalTimeoutMs; a poll
        // would be a Windows timer tick. Woken, it is a thread switch. The bound leaves a loaded
        // runner (and ThreadSanitizer) room, and is still under either.
        LESSER(source.WorstWaitUs(), static_cast<int64_t>(12000));

        voice.SetSource(nullptr);
        EQUALS(source.Signalled(), false);
        voice.Shutdown();
        EQUALS(source.Overlapped(), false);
    });

    IT("still drains a source that does not signal, by polling it", {
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

        VoiceCaptureTest::FedSource source(false);
        source.Open();
        voice.SetSource(&source);

        EQUALS(VoiceCaptureTest::FeedLikeASoundCard(source, 10), true);
        LESSER(source.WorstWaitUs(), static_cast<int64_t>(Framework::Voice::kCaptureSignalTimeoutMs) * 1000);
        voice.Shutdown();
    });

    IT("never keeps a setter or Update waiting while it reads a frame", {
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

        VoiceCaptureTest::FedSource source(true);
        source.Open();
        voice.SetSource(&source);

        // A read that takes far longer than any encode: the capture thread is inside it.
        source.readDelayMs = 200;
        source.Feed();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        const auto start = VoiceCaptureTest::Clock::now();
        voice.SetPushToTalk(true);
        voice.SetTransmitMode(Framework::Voice::TransmitMode::VoiceActivity);
        voice.SetNoiseSuppression(true);
        voice.SetTransmitBlocked(true);
        voice.SetVoiceActivationThreshold(0.1f);
        voice.Update();
        (void)voice.HasMicrophone();
        LESSER(VoiceCaptureTest::SinceUs(start), static_cast<int64_t>(100000));

        // Changing the source is the one thing that waits: for the frame in hand, and no more.
        voice.SetSource(nullptr);
        EQUALS(source.Read(), static_cast<int64_t>(1));
        voice.Shutdown();
        EQUALS(source.Overlapped(), false);
    });

    IT("never calls a source after SetSource took it away, nor two of its methods at once", {
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

        VoiceCaptureTest::FedSource first(true);
        VoiceCaptureTest::FedSource second(false);
        first.Open();
        second.Open();

        // Both microphones keep producing; the test thread is the game, swapping between them
        // and asking about the device while the capture thread reads.
        std::atomic<bool> stop {false};
        std::thread card([&] {
            while (!stop) {
                first.Feed();
                second.Feed();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

        const auto deadline = VoiceCaptureTest::Clock::now() + std::chrono::milliseconds(600);
        bool usedAfterRemoval = false;
        for (int i = 0; VoiceCaptureTest::Clock::now() < deadline; i++) {
            VoiceCaptureTest::FedSource &in  = (i % 2) == 0 ? first : second;
            VoiceCaptureTest::FedSource &out = (i % 2) == 0 ? second : first;
            voice.SetSource(&in);
            const int64_t readByOut = out.Read();
            voice.SetPushToTalk((i % 3) == 0);
            (void)voice.GetCaptureDevice();
            voice.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            usedAfterRemoval = usedAfterRemoval || out.Read() != readByOut;
        }
        stop = true;
        card.join();
        voice.Shutdown();

        EQUALS(usedAfterRemoval, false);
        EQUALS(first.Overlapped(), false);
        EQUALS(second.Overlapped(), false);
        GREATER(first.Read() + second.Read(), static_cast<int64_t>(0));
    });

    IT("sends what it captures while the game thread changes every setting under it", {
        // The whole path, encoder and transport included, against the real relay: the talker's
        // game thread is this one, and it never stops changing what the capture thread gates on.
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        world.StopGames();

        Framework::Voice::VoiceClient &talker = world.players[1]->voice;
        VoiceCaptureTest::FedSource source(true);
        talker.SetSource(&source);
        // The session opens on the talker's own update, and starts the source with it.
        EQUALS(world.PumpUntil([&] {
            talker.Update();
            return talker.HasMicrophone();
        }),
            true);

        std::atomic<bool> stop {false};
        std::thread card([&] {
            while (!stop) {
                source.Feed();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });

        const auto deadline = VoiceCaptureTest::Clock::now() + std::chrono::milliseconds(1500);
        for (int i = 0; VoiceCaptureTest::Clock::now() < deadline; i++) {
            talker.SetPushToTalk(true);
            talker.SetNoiseSuppression((i / 50) % 2 == 0);
            talker.SetVoiceActivationThreshold((i % 2) == 0 ? 0.01f : 0.02f);
            talker.SetPushToTalkBlocked((i % 97) == 0);
            talker.SetPushToTalkBlocked(false);
            talker.Update();
            world.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        stop = true;
        card.join();
        // What is still in the listener's jitter buffer plays out.
        world.PumpFor(500);

        talker.SetSource(nullptr);
        EQUALS(source.Overlapped(), false);
        // About 1.5s was fed. A loaded runner loses the start to the session and the listener's
        // jitter buffer, and the frames each cut drops; what matters is that the rest got through.
        GREATER(world.Listener().engine.HeardMs(world.players[1]->Guid()), static_cast<int64_t>(400));
    });
});
