/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "simulated_speech.h"

#include <voice/voice_config.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Framework::Integrations::Client {
    namespace {
        constexpr std::chrono::milliseconds kFrame {20};
        // Well under the signal, over silence.
        constexpr float kThreshold = 0.01f;
        // For the last frames to leave the capture thread before the source goes.
        constexpr std::chrono::milliseconds kTail {100};
    } // namespace

    SimulatedSpeech::~SimulatedSpeech() {
        // Not the previous source: whoever owned it may have gone already.
        Restore(nullptr);
    }

    bool SimulatedSpeech::Speak(uint32_t frames) {
        // Not a frame between the open gate and the new source: it would be of the player's microphone.
        const Framework::Voice::VoiceClient::CapturePause pause(_voice);
        Restore(_previousSource);
        // Voice chat that never came up, or was shut down, has no source to stand in for.
        if (_voice.GetSource() == nullptr) {
            return false;
        }
        _previousSource    = _voice.GetSource();
        _previousMode      = _voice.GetTransmitMode();
        _previousThreshold = _voice.GetVoiceActivationThreshold();
        _device            = _previousSource->GetSelectedDevice();
        _total             = frames;
        _read              = 0;
        _phase             = 0.0;
        _installed         = true;
        _voice.SetTransmitMode(Framework::Voice::TransmitMode::VoiceActivity);
        _voice.SetVoiceActivationThreshold(kThreshold);
        // Starts it, inside a session.
        _voice.SetSource(this);
        if (!_running) {
            Restore(_previousSource);
            return false;
        }
        _restoreAt = std::chrono::steady_clock::now() + frames * kFrame + kTail;
        return true;
    }

    void SimulatedSpeech::Step() {
        // Stopped before its time: the session ended.
        if (_installed && (!_running || std::chrono::steady_clock::now() >= _restoreAt)) {
            Restore(_previousSource);
        }
    }

    uint32_t SimulatedSpeech::RemainingFrames() const {
        return _installed ? _total - std::min(_total.load(), _read.load()) : 0;
    }

    void SimulatedSpeech::Restore(Framework::Voice::IVoiceSource *source) {
        if (!_installed) {
            return;
        }
        _installed = false;
        // What the game set meanwhile is newer than what was put aside, and stays.
        if (_voice.GetTransmitMode() == Framework::Voice::TransmitMode::VoiceActivity) {
            _voice.SetTransmitMode(_previousMode);
        }
        if (_voice.GetVoiceActivationThreshold() == kThreshold) {
            _voice.SetVoiceActivationThreshold(_previousThreshold);
        }
        // Replaced by the game meanwhile: `source` is no longer ours to touch, and may be gone.
        if (_voice.GetSource() != this) {
            return;
        }
        if (source != nullptr && source->GetSelectedDevice() != _device) {
            source->SelectDevice(_device);
        }
        _voice.SetSource(source);
    }

    bool SimulatedSpeech::Start() {
        // Goes on where it was: choosing a microphone starts the source again.
        _startedAt = std::chrono::steady_clock::now() - _read.load() * kFrame;
        _running   = true;
        return true;
    }

    void SimulatedSpeech::Stop() {
        _running = false;
    }

    bool SimulatedSpeech::ReadFrame(int16_t *out) {
        const uint32_t read = _read;
        if (!_running || read >= _total || std::chrono::steady_clock::now() - _startedAt < read * kFrame) {
            return false;
        }
        constexpr double kTau        = 2.0 * std::numbers::pi;
        constexpr double kRate       = Framework::Voice::kSampleRate;
        constexpr double kNoiseScale = 2.0 / static_cast<double>(std::minstd_rand::max());
        for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; ++i) {
            const double t = (static_cast<double>(read) * Framework::Voice::kFrameSamples + i) / kRate;
            // A voice of about 140 Hz with its harmonics, swelling four times a second as syllables do, and breath.
            _phase        = std::fmod(_phase + kTau * (140.0 + 20.0 * std::sin(kTau * 1.3 * t)) / kRate, kTau);
            double voiced = 0.0;
            for (int harmonic = 1; harmonic <= 20; ++harmonic) {
                voiced += std::sin(harmonic * _phase) / harmonic;
            }
            const double envelope = 0.6 + 0.4 * std::sin(kTau * 4.0 * t);
            const double breath   = static_cast<double>(_noise()) * kNoiseScale - 1.0;
            out[i]                = static_cast<int16_t>(std::lround(8000.0 * (0.3 * envelope * voiced + 0.05 * breath)));
        }
        _read = read + 1;
        return true;
    }
} // namespace Framework::Integrations::Client
