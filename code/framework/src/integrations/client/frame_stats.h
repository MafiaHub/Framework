/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>

namespace Framework::Integrations::Client {

    // The lengths of the last few seconds' frames, a frame being the time from one Sample to the next.
    // One thread only.
    class FrameStats final {
      public:
        static constexpr std::chrono::seconds kWindow {5};
        static constexpr std::chrono::milliseconds kSlowFrame {50};

        struct Summary {
            double fps          = 0.0;
            double longestMs    = 0.0;
            uint32_t slowFrames = 0; // longer than kSlowFrame
        };

        void Sample(std::chrono::steady_clock::time_point now) {
            if (_started) {
                _frames.push_back({now, now - _last});
            }
            _started = true;
            _last    = now;
            // A frame counts while its end is in the window, so one longer than the window is still reported.
            while (!_frames.empty() && _frames.front().end <= now - kWindow) {
                _frames.pop_front();
            }
        }

        // The next Sample starts a frame and ends none: the time until then belongs to nobody.
        void Reset() {
            _frames.clear();
            _started = false;
        }

        // All zero until a first whole frame.
        Summary Read() const {
            Summary summary;
            std::chrono::duration<double, std::milli> total {};
            std::chrono::duration<double, std::milli> longest {};
            for (const Frame &frame : _frames) {
                total += frame.length;
                longest = std::max<std::chrono::duration<double, std::milli>>(longest, frame.length);
                summary.slowFrames += frame.length > kSlowFrame ? 1 : 0;
            }
            if (total.count() > 0.0) {
                summary.fps = static_cast<double>(_frames.size()) * 1000.0 / total.count();
            }
            summary.longestMs = longest.count();
            return summary;
        }

      private:
        struct Frame {
            std::chrono::steady_clock::time_point end;
            std::chrono::steady_clock::duration length;
        };

        std::deque<Frame> _frames;
        std::chrono::steady_clock::time_point _last;
        bool _started = false;
    };

} // namespace Framework::Integrations::Client
