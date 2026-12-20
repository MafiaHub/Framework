/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <atomic>
#include <cstdint>

// The audio devices VoiceClient opens, for a test binary that has none (voice_test_devices.cpp, in
// place of voice/client/audio_device.cpp and miniaudio). There is no microphone. The playback
// device is a thread that asks for 10ms of audio every 10ms, as a sound card would, and keeps
// count of what it is given.
namespace VoiceTestDevices {
    // Whether PlaybackDevice::Start finds a device.
    extern std::atomic<bool> playbackAvailable;
    // Blocks rendered since the last Reset, and how many of them were not silence.
    extern std::atomic<uint64_t> blocks;
    extern std::atomic<uint64_t> audibleBlocks;
    // The loudest sample rendered since the last Reset, either ear.
    extern std::atomic<float> peakLeft;
    extern std::atomic<float> peakRight;

    void Reset();
} // namespace VoiceTestDevices
