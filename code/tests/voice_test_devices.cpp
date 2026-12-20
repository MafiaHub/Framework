/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_test_devices.h"

#include "voice/client/audio_device.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <thread>

// miniaudio's device, which this binary does not have: here, the thread standing in for one.
struct ma_device {
    std::thread thread;
    std::atomic<bool> stop {false};
};

namespace VoiceTestDevices {
    std::atomic<bool> playbackAvailable {true};
    std::atomic<uint64_t> blocks {0};
    std::atomic<uint64_t> audibleBlocks {0};
    std::atomic<float> peakLeft {0.0f};
    std::atomic<float> peakRight {0.0f};

    void Reset() {
        blocks        = 0;
        audibleBlocks = 0;
        peakLeft      = 0.0f;
        peakRight     = 0.0f;
    }
} // namespace VoiceTestDevices

namespace Framework::Voice {
    CaptureDevice::~CaptureDevice() = default;

    bool CaptureDevice::Start() {
        return false;
    }

    void CaptureDevice::Stop() {}

    bool CaptureDevice::ReadFrame(int16_t *) {
        return false;
    }

    std::vector<std::string> CaptureDevice::ListDevices() const {
        return {};
    }

    void CaptureDevice::SelectDevice(const std::string &name) {
        _deviceName = name;
    }

    PlaybackDevice::~PlaybackDevice() {
        Stop();
    }

    bool PlaybackDevice::Start(RenderFn render, void *user) {
        if (_device != nullptr) {
            return true;
        }
        if (!VoiceTestDevices::playbackAvailable) {
            return false;
        }

        _render = render;
        _user   = user;
        _device = new ma_device();
        _device->thread = std::thread([this, device = _device] {
            constexpr uint32_t kBlock = 480;
            std::array<float, kBlock * 2> out {};
            const auto start = std::chrono::steady_clock::now();
            uint64_t played  = 0;
            while (!device->stop) {
                const uint64_t due = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()) * kSampleRate / 1000000u;
                while (due - played >= kBlock) {
                    out.fill(0.0f);
                    _render(out.data(), kBlock, _user);

                    float left = 0.0f, right = 0.0f;
                    for (uint32_t i = 0; i < kBlock; i++) {
                        left  = std::max(left, std::abs(out[i * 2]));
                        right = std::max(right, std::abs(out[i * 2 + 1]));
                    }
                    VoiceTestDevices::blocks++;
                    VoiceTestDevices::audibleBlocks += (left > 0.001f || right > 0.001f) ? 1 : 0;
                    VoiceTestDevices::peakLeft  = std::max(VoiceTestDevices::peakLeft.load(), left);
                    VoiceTestDevices::peakRight = std::max(VoiceTestDevices::peakRight.load(), right);
                    played += kBlock;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        return true;
    }

    void PlaybackDevice::Stop() {
        if (_device == nullptr) {
            return;
        }

        _device->stop = true;
        _device->thread.join();
        delete _device;
        _device = nullptr;
    }
} // namespace Framework::Voice
