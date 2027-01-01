/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "external/imgui/widgets/world_text_markup.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace Framework::Integrations::Client::UI {
    // A name a server or a resource gave itself, safe to set in a line of our own UI: without what breaks a line,
    // hides or reorders text (controls, zero-width and bidirectional marks). Runs of spaces become one, so a name
    // cannot push the words after it out of sight.
    inline std::string PlainLabel(std::string_view text) {
        std::string label;
        bool space = false;
        for (size_t at = 0; at < text.size();) {
            const size_t start   = at;
            const uint32_t c     = External::ImGUI::Widgets::DecodeUtf8(text, at);
            const bool blank     = c <= 0x20 || (c >= 0x7F && c <= 0xA0) || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
            const bool invisible = c == 0xAD || c == 0x061C || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF || c == 0xFFFD;
            if (blank) {
                space = !label.empty();
            }
            else if (!invisible) {
                if (space) {
                    label += ' ';
                    space = false;
                }
                label.append(text.substr(start, at - start));
            }
        }
        return label;
    }
} // namespace Framework::Integrations::Client::UI
