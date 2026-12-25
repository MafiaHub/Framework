/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "sample_window.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Framework::Devtools {
    void SampleWindow::Push(double seconds) {
        // Written so that a NaN is 0.
        const double microseconds  = seconds > 0.0 ? std::min(std::round(seconds * 1e6), static_cast<double>(std::numeric_limits<uint32_t>::max())) : 0.0;
        _samplesUs[_count % kSize] = static_cast<uint32_t>(microseconds);
        ++_count;
    }

    SampleWindow::Stats SampleWindow::Compute() const {
        if (_count == 0) {
            return {};
        }
        const size_t kept = static_cast<size_t>(std::min<uint64_t>(_count, kSize));
        auto sorted       = _samplesUs;
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(kept));
        // Nearest rank: the smallest sample with at least that share of them at or below it.
        const auto percentile = [&](size_t percent) {
            return sorted[(kept * percent + 99) / 100 - 1];
        };
        return {_samplesUs[(_count - 1) % kSize], percentile(50), percentile(95), percentile(99), sorted[kept - 1]};
    }
} // namespace Framework::Devtools
