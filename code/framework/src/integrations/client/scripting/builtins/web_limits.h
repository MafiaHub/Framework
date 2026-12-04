/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstddef>

namespace Framework::Integrations::Client::Scripting::Builtins::WebLimits {
    // What a server's script may ask of the views it creates. The numbers are far past what a
    // page needs and short of what lets one resource take the screen, the memory or the
    // stacking order from the game and the mod's own UI.

    // Views are stacked by z-index, the mod's own among them. A script's stay within this band:
    // a view the mod puts above it cannot be covered by a server's page.
    inline constexpr int kMaxZIndex = 1000;

    // In pixels, per side. Each view is a texture of this size.
    inline constexpr int kMaxDimension = 8192;

    // Live views of one resource.
    inline constexpr std::size_t kMaxViewsPerResource = 16;

    constexpr int ClampZIndex(int zIndex) {
        return zIndex > kMaxZIndex ? kMaxZIndex : (zIndex < -kMaxZIndex ? -kMaxZIndex : zIndex);
    }

    // 0 keeps its meaning of "fill the viewport".
    constexpr int ClampDimension(int pixels) {
        return pixels > kMaxDimension ? kMaxDimension : (pixels < 0 ? 0 : pixels);
    }
} // namespace Framework::Integrations::Client::Scripting::Builtins::WebLimits
