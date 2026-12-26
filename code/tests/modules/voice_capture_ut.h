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
#include <array>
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
    // long each frame waited to be read, every call VoiceClient made into it, and whether two of
    // them ever ran at once.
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
            const int64_t frame = _read.load();
            if (!_running || frame >= _fed.load()) {
                _drained = frame;
                return false;
            }

            // Held here, inside the read, until the test lets go (or a second passes, so that a
            // regression fails the test rather than hanging it).
            if (holdReads) {
                _inRead = true;
                const auto deadline = Clock::now() + std::chrono::seconds(1);
                while (holdReads && Clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                _inRead = false;
            }

            VoiceStreamTest::Voice(frame, out);
            _waitUs[static_cast<size_t>(frame) % kTimes] = SinceUs(_epoch) - _fedAtUs[static_cast<size_t>(frame) % kTimes].load();
            _read++;
            return true;
        }
        bool SetFrameSignal(Framework::Voice::FrameSignal *signal) override {
            const Call call(*this);
            _signal = _signals ? signal : nullptr;
            _installed = signal != nullptr;
            return _signals;
        }
        std::string GetSelectedDevice() const override {
            const Call call(*this);
            return {};
        }

        // What a capture callback does: one frame made readable, then the signal, for a source
        // that gives one.
        void Feed() {
            const int64_t frame = _fed.load();
            _fedAtUs[static_cast<size_t>(frame) % kTimes] = SinceUs(_epoch);
            _fed++;
            if (Framework::Voice::FrameSignal *signal = _signal.load()) {
                signal->Notify();
            }
        }

        // Running without a session, as a device that is already open would be. Not a call
        // VoiceClient makes.
        void Open() {
            _running = true;
        }

        int64_t Read() const {
            return _read.load();
        }
        // How many frames VoiceClient is done with: it asks for the next one, and finds none, only
        // once it has gated and queued the last. Read() says no more than that it has the samples.
        int64_t Drained() const {
            return _drained.load();
        }
        int64_t Calls() const {
            return _calls.load();
        }
        // How long the frames read so far waited, at the given fraction of them (0.5, the median).
        int64_t WaitUs(double quantile) const {
            const size_t count = static_cast<size_t>(std::min<int64_t>(_read.load(), static_cast<int64_t>(kTimes)));
            if (count == 0) {
                return 0;
            }
            std::vector<int64_t> waits;
            for (size_t i = 0; i < count; i++) {
                waits.push_back(_waitUs[i].load());
            }
            std::sort(waits.begin(), waits.end());
            return waits[std::min(count - 1, static_cast<size_t>(quantile * static_cast<double>(count)))];
        }
        bool Overlapped() const {
            return _overlapped.load();
        }
        bool Installed() const {
            return _installed.load();
        }
        bool InRead() const {
            return _inRead.load();
        }

        // Holds the next ReadFrame inside the read, as a stalled engine source (or an encoder far
        // slower than any real one) would.
        std::atomic<bool> holdReads {false};

      private:
        // More than are ever unread at once.
        static constexpr size_t kTimes = 1024;

        // Counts every call, and the ones in flight: two at once is what VoiceClient promises
        // never happens.
        struct Call {
            explicit Call(const FedSource &source): _source(source) {
                _source._calls++;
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
        std::atomic<int64_t> _drained {0};
        std::array<std::atomic<int64_t>, kTimes> _fedAtUs {};
        std::array<std::atomic<int64_t>, kTimes> _waitUs {};
        std::atomic<Framework::Voice::FrameSignal *> _signal {nullptr};
        std::atomic<bool> _installed {false};
        std::atomic<bool> _inRead {false};
        mutable std::atomic<int64_t> _calls {0};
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

    template <typename Condition>
    bool WaitFor(Condition condition, int maxMs = 1000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(maxMs);
        while (!condition() && Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return condition();
    }
} // namespace VoiceCaptureTest

// VoiceClient's capture thread: woken by the source rather than a timer, and never holding the
// game thread while it reads or encodes.
MODULE(voice_capture, {
    // In each test the sources are declared before the client: a check that fails leaves the
    // test at once, and the client's Shutdown must still find them alive.
    IT("reads a frame as soon as the source signals it, not on the next poll", {
        VoiceCaptureTest::FedSource source(true);
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

        source.Open();
        voice.SetSource(&source);
        EQUALS(source.Installed(), true);

        EQUALS(VoiceCaptureTest::FeedLikeASoundCard(source, 25), true);
        // Without the signal a frame waits for the backstop, kCaptureSignalTimeoutMs, 50ms on
        // average; a poll would be a Windows timer tick. Woken, it is a thread switch. The median,
        // so that a runner that stalls the whole process now and then does not decide it.
        LESSER(source.WaitUs(0.5), static_cast<int64_t>(5000));

        voice.SetSource(nullptr);
        EQUALS(source.Installed(), false);
        voice.Shutdown();
        EQUALS(source.Overlapped(), false);
    });

    IT("still drains a source that does not signal, by polling it", {
        // A wait on the signal alone would leave every frame to the backstop, 50ms on average, at each attempt. Several,
        // since one stall of the runner is long enough to delay half the frames of one.
        const int64_t limitUs = static_cast<int64_t>(Framework::Voice::kCaptureSignalTimeoutMs) * 1000 / 4;
        int64_t waitUs        = limitUs;
        for (int attempt = 0; attempt < 5 && waitUs >= limitUs; ++attempt) {
            VoiceCaptureTest::FedSource source(false);
            Framework::Networking::NetworkClient client("127.0.0.1");
            Framework::Voice::VoiceClient voice;
            EQUALS(voice.Init(&client), true);

            source.Open();
            voice.SetSource(&source);

            EQUALS(VoiceCaptureTest::FeedLikeASoundCard(source, 10), true);
            waitUs = source.WaitUs(0.5);
            voice.Shutdown();
        }
        LESSER(waitUs, limitUs);
    });

    IT("never keeps a setter or Update waiting while it reads a frame", {
        VoiceCaptureTest::FedSource source(true);
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

        source.Open();
        voice.SetSource(&source);

        // The capture thread is held inside a read, far longer than any encode takes.
        source.holdReads = true;
        source.Feed();
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.InRead();
        }),
            true);

        const auto start = VoiceCaptureTest::Clock::now();
        voice.SetPushToTalk(true);
        voice.SetTransmitMode(Framework::Voice::TransmitMode::VoiceActivity);
        voice.SetNoiseSuppression(true);
        voice.SetTransmitBlocked(true);
        voice.SetVoiceActivationThreshold(0.1f);
        voice.Update();
        (void)voice.HasMicrophone();
        const int64_t tookUs = VoiceCaptureTest::SinceUs(start);
        const bool stillReading = source.InRead();
        source.holdReads = false;

        // Each of them would have waited out the read (a second) had it waited for it.
        EQUALS(stillReading, true);
        LESSER(tookUs, static_cast<int64_t>(100000));

        // Changing the source is the one thing that waits: for the frame in hand, and no more.
        voice.SetSource(nullptr);
        EQUALS(source.Read(), static_cast<int64_t>(1));
        voice.Shutdown();
        EQUALS(source.Overlapped(), false);
    });

    IT("never calls a source after SetSource took it away, nor two of its methods at once", {
        VoiceCaptureTest::FedSource first(true);
        VoiceCaptureTest::FedSource second(false);
        Framework::Networking::NetworkClient client("127.0.0.1");
        Framework::Voice::VoiceClient voice;
        EQUALS(voice.Init(&client), true);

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
        bool calledAfterRemoval = false;
        int64_t readWhileInstalled = 0;
        for (int i = 0; VoiceCaptureTest::Clock::now() < deadline; i++) {
            VoiceCaptureTest::FedSource &in  = (i % 2) == 0 ? first : second;
            VoiceCaptureTest::FedSource &out = (i % 2) == 0 ? second : first;
            // Outside a session SetSource does not start a source, and it stopped this one when
            // it took it away: running again, as an engine's microphone that never closed.
            in.Open();
            const int64_t readBefore = in.Read();
            voice.SetSource(&in);
            const int64_t callsByOut = out.Calls();
            voice.SetPushToTalk((i % 3) == 0);
            (void)voice.GetCaptureDevice();
            voice.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            calledAfterRemoval = calledAfterRemoval || out.Calls() != callsByOut;
            readWhileInstalled += in.Read() - readBefore;
        }
        stop = true;
        card.join();
        voice.Shutdown();

        EQUALS(calledAfterRemoval, false);
        EQUALS(first.Overlapped(), false);
        EQUALS(second.Overlapped(), false);
        // About 5ms installed each time, with a frame fed every millisecond: most turns read.
        GREATER(readWhileInstalled, static_cast<int64_t>(50));
    });

    IT("sends what it captures while the game thread changes every setting under it", {
        // The whole path, encoder and transport included, against the real relay: the talker's
        // game thread is this one, and it never stops changing what the capture thread gates on.
        VoiceCaptureTest::FedSource source(true);
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        world.StopGames();

        Framework::Voice::VoiceClient &talker = world.players[1]->voice;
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

    IT("sends nothing captured before a cut once the cut has returned", {
        // A talker blocked by a gamemode while the capture thread is inside a frame begun with
        // voice activation open: nothing of that frame is queued once the block has returned.
        // Voice activation, because its gate reopens on the frame's own level after a cut.
        VoiceCaptureTest::FedSource source(true);
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        world.StopGames();

        Framework::Voice::VoiceClient &talker = world.players[1]->voice;
        talker.SetSource(&source);
        EQUALS(world.PumpUntil([&] {
            talker.Update();
            return talker.HasMicrophone();
        }),
            true);
        talker.SetTransmitMode(Framework::Voice::TransmitMode::VoiceActivity);
        talker.SetVoiceActivationThreshold(0.001f);

        source.holdReads = true;
        source.Feed();
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.InRead();
        }),
            true);
        talker.SetTransmitBlocked(true);
        source.holdReads = false;
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.Drained() == 1;
        }),
            true);

        // The talker's own meter counts what its gate let out; a frame alone is too short for
        // the listener's jitter buffer to play, so that side is checked over more of them.
        talker.Update();
        const bool transmitted = talker.IsTransmitting();
        for (int i = 0; i < 10; i++) {
            source.Feed();
        }
        world.PumpFor(600);
        talker.SetSource(nullptr);
        EQUALS(transmitted, false);
        EQUALS(world.Listener().engine.HeardMs(world.players[1]->Guid()), static_cast<int64_t>(0));
    });

    IT("does not send a frame that began before the push-to-talk key went down", {
        // Pressed while the capture thread is inside a frame: that frame skipped the denoiser
        // and holds audio from before the press, so it is not the player's to send.
        VoiceCaptureTest::FedSource source(true);
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        world.StopGames();

        Framework::Voice::VoiceClient &talker = world.players[1]->voice;
        talker.SetSource(&source);
        EQUALS(world.PumpUntil([&] {
            talker.Update();
            return talker.HasMicrophone();
        }),
            true);

        source.holdReads = true;
        source.Feed();
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.InRead();
        }),
            true);
        talker.SetPushToTalk(true);
        source.holdReads = false;
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.Drained() == 1;
        }),
            true);

        talker.Update();
        const bool transmitted = talker.IsTransmitting();
        talker.SetSource(nullptr);
        EQUALS(transmitted, false);
    });

    IT("does not send a frame whose read outlasted the push-to-talk release", {
        // Held when the frame began, released during a read that then takes longer than the
        // release delay: the key has been up for good by the time there is anything to send.
        VoiceCaptureTest::FedSource source(true);
        VoiceClientTest::World world;
        EQUALS(world.Start(1, true), true);
        world.StopGames();

        Framework::Voice::VoiceClient &talker = world.players[1]->voice;
        talker.SetSource(&source);
        EQUALS(world.PumpUntil([&] {
            talker.Update();
            return talker.HasMicrophone();
        }),
            true);

        talker.SetPushToTalkReleaseDelay(50);
        talker.SetPushToTalk(true);
        source.holdReads = true;
        source.Feed();
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.InRead();
        }),
            true);
        talker.SetPushToTalk(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const bool stillReading = source.InRead();
        source.holdReads = false;
        EQUALS(VoiceCaptureTest::WaitFor([&] {
            return source.Drained() == 1;
        }),
            true);

        talker.Update();
        const bool transmitted = talker.IsTransmitting();
        talker.SetSource(nullptr);
        EQUALS(stillReading, true);
        EQUALS(transmitted, false);
    });
});
