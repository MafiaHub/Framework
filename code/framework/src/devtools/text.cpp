/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "text.h"

#include <fmt/format.h>

#include <charconv>
#include <system_error>

namespace Framework::Devtools {
    std::string UtcText(std::chrono::system_clock::time_point time) {
        const auto milliseconds = std::chrono::floor<std::chrono::milliseconds>(time);
        const auto days         = std::chrono::floor<std::chrono::days>(milliseconds);
        const std::chrono::year_month_day date {days};
        const std::chrono::hh_mm_ss clock {milliseconds - days};
        return fmt::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", static_cast<int>(date.year()), static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()), clock.hours().count(), clock.minutes().count(), clock.seconds().count(), clock.subseconds().count());
    }

    std::string ToText(const nlohmann::json &value) {
        return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }

    std::string GuidText(uint64_t guid) {
        return std::to_string(guid);
    }

    std::optional<uint64_t> ParseGuid(std::string_view text) {
        uint64_t guid     = 0;
        const char *end   = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, guid);
        return parsed.ec == std::errc {} && parsed.ptr == end ? std::optional(guid) : std::nullopt;
    }
} // namespace Framework::Devtools
