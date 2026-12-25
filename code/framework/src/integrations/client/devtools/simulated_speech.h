/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <voice/client/i_voice_source.h>
#include <voice/client/voice_client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace Framework::Integrations::Client {
    // Makes a client talk with no microphone: stands in for its source, with a signal like speech, one frame every
    // 20 ms, and opens the gate by voice activation meanwhile, since the game writes the push-to-talk key itself.
    // The client's thread, but for ReadFrame and IsRunning.
    class SimulatedSpeech final: public Framework::Voice::IVoiceSource {
      public:
        explicit SimulatedSpeech(Framework::Voice::VoiceClient &voice): _voice(voice) {}
        ~SimulatedSpeech() override;

        // False when there is no voice session to talk in. Replaces the speech in progress.
        bool Speak(uint32_t frames);
        // Puts the microphone back once the speech is over. Every tick.
        void Step();
        uint32_t RemainingFrames() const;
        // Whether the client's source, mode and threshold are ours now, to be put back.
        bool IsInstalled() const {
            return _installed;
        }

        bool Start() override;
        void Stop() override;
        bool IsRunning() const override {
            return _running;
        }
        bool ReadFrame(int16_t *out) override;
        // The microphone's, chosen here and given to it once it is back.
        std::vector<std::string> ListDevices() const override {
            return _previousSource != nullptr ? _previousSource->ListDevices() : std::vector<std::string> {};
        }
        void SelectDevice(const std::string &name) override {
            _device = name;
        }
        std::string GetSelectedDevice() const override {
            return _device;
        }

      private:
        // `source` in our place, unless the game already put one there.
        void Restore(Framework::Voice::IVoiceSource *source);

        Framework::Voice::VoiceClient &_voice;
        bool _installed                                  = false;
        Framework::Voice::IVoiceSource *_previousSource  = nullptr;
        Framework::Voice::TransmitMode _previousMode     = Framework::Voice::TransmitMode::PushToTalk;
        float _previousThreshold                         = 0.0f;
        std::string _device;
        std::chrono::steady_clock::time_point _restoreAt = {};

        std::atomic<bool> _running {false};
        std::atomic<uint32_t> _total {0};
        std::atomic<uint32_t> _read {0};
        // Written with the source stopped.
        std::chrono::steady_clock::time_point _startedAt {};
        std::minstd_rand _noise {12345};
        double _phase = 0.0;
    };
} // namespace Framework::Integrations::Client
