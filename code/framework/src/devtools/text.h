/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Framework::Devtools {
    // "2026-01-31T12:34:56.789Z"
    std::string UtcText(std::chrono::system_clock::time_point time);

    // Texts come from scripts and peers and may be cut anywhere: bytes that are not UTF-8 are replaced, not refused.
    std::string ToText(const nlohmann::json &value);

    // A connection guid uses all 64 bits, more than a JavaScript number holds, so in JSON it is always a
    // decimal string.
    std::string GuidText(uint64_t guid);
    std::optional<uint64_t> ParseGuid(std::string_view text);
} // namespace Framework::Devtools
