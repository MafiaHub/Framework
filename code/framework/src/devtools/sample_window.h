/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Framework::Devtools {
    // The last kSize durations of something that runs again and again. Pushing one allocates nothing.
    class SampleWindow final {
      public:
        static constexpr size_t kSize = 300; // 5 s of a 60 Hz tick

        struct Stats {
            uint32_t lastUs = 0;
            uint32_t p50Us  = 0;
            uint32_t p95Us  = 0;
            uint32_t p99Us  = 0;
            uint32_t maxUs  = 0;
        };

        void Push(double seconds);

        // Pushed since the start, kept or not.
        uint64_t Count() const {
            return _count;
        }
        Stats Compute() const;

      private:
        std::array<uint32_t, kSize> _samplesUs {};
        uint64_t _count = 0;
    };
} // namespace Framework::Devtools
