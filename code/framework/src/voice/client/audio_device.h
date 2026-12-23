/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "i_voice_source.h"
#include "spsc_ring.h"
#include "voice/voice_config.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// miniaudio.h expands to roughly four megabytes, so it stays out of this header.
struct ma_device;
struct ma_context;

namespace Framework::Voice {
    // ~340ms of mono capture.
    constexpr size_t kCaptureRingSamples = 16384;

    using CaptureRing = SpscRing<int16_t, kCaptureRingSamples>;

    // Microphone input, and the built-in IVoiceSource. The device thread pushes s16 mono at
    // kSampleRate into a ring and wakes VoiceClient's capture thread, which drains whole frames.
    // Nothing allocates or locks once Start() returns.
    class CaptureDevice final: public IVoiceSource {
      public:
        CaptureDevice() = default;
        ~CaptureDevice() override;

        // The ring's address is handed to the device thread.
        CaptureDevice(const CaptureDevice &)            = delete;
        CaptureDevice &operator=(const CaptureDevice &) = delete;

        // False when there is no usable microphone; callers treat that as listen-only.
        bool Start() override;
        // Idempotent, and safe when Start() failed.
        void Stop() override;

        bool IsRunning() const override {
            return _device != nullptr;
        }

        // The capture thread. Pops exactly kFrameSamples, or writes nothing and returns false.
        bool ReadFrame(int16_t *out) override;

        // Notified from the device thread after every block it pushes.
        bool SetFrameSignal(FrameSignal *signal) override {
            _signal.store(signal, std::memory_order_release);
            return true;
        }

        std::vector<std::string> ListDevices() const override;
        void SelectDevice(const std::string &name) override;

        std::string GetSelectedDevice() const override {
            return _deviceName;
        }

      private:
        static void OnCapture(ma_device *device, void *output, const void *input, uint32_t frameCount);

        bool OpenContext();
        void CloseContext();

        ma_device *_device = nullptr;
        // Only while a chosen device is open; the default device needs none of its own.
        ma_context *_context = nullptr;
        std::string _deviceName;
        CaptureRing _ring;
        // Read by the device thread; the VoiceClient that owns the signal outlives the device.
        std::atomic<FrameSignal *> _signal {nullptr};
    };

    // Speaker output. Pulls interleaved stereo float from a render function that runs on the
    // device thread, so that function must not allocate, wait, or touch networking. The locks
    // it takes are the voice streams' and the mixer's world, which the other threads hold for a
    // packet's copy or a swap; it holds the first itself for the whole block it decodes.
    class PlaybackDevice final {
      public:
        // `stereoOut` holds frameCount * 2 floats and arrives zeroed. frameCount is whatever
        // the backend asks for, which is usually but not always kFrameSamples.
        using RenderFn = void (*)(float *stereoOut, uint32_t frameCount, void *user);

        PlaybackDevice() = default;
        ~PlaybackDevice();

        PlaybackDevice(const PlaybackDevice &)            = delete;
        PlaybackDevice &operator=(const PlaybackDevice &) = delete;

        // `render` and `user` must outlive the device.
        bool Start(RenderFn render, void *user);
        void Stop();

        bool IsRunning() const {
            return _device != nullptr;
        }

      private:
        static void OnPlayback(ma_device *device, void *output, const void *input, uint32_t frameCount);

        ma_device *_device = nullptr;
        RenderFn _render   = nullptr;
        void *_user        = nullptr;
    };
} // namespace Framework::Voice
