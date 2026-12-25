/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "commands.h"

#include "instance_file.h"
#include "text.h"

#include <logging/logger.h>
#include <utils/version.h>

#include <spdlog/spdlog.h>

#include <chrono>
#include <utility>

namespace Framework::Devtools {
    void RegisterProcessCommands(Registry &registry, std::string role, std::string name) {
        registry.Add({"process.info", "Which process this is: pid, role (server or client), name, framework version, start time and uptime. `logLinesDropped`: lines lost because the log outputs could not keep up.", ObjectSchema(), Affinity::Any, Effect::Reads,
            [role = std::move(role), name = std::move(name), started = std::chrono::system_clock::now(), since = std::chrono::steady_clock::now()](const nlohmann::json &) -> nlohmann::json {
                return {{"pid", ProcessId()}, {"role", role}, {"name", name}, {"frameworkVersion", Utils::Version::rel}, {"startedAt", UtcText(started)}, {"uptimeSeconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count()},
                    {"logLinesDropped", Logging::GetInstance()->GetDroppedLineCount()}};
            }});

        registry.Add({"logs.query",
            "The process's log since the devtools started (its last 10000 lines). The newest `limit` matches (default 100), oldest first. `minLevel`: trace, debug, info, warning, error or critical; `logger`: a whole logger name (Server, Networking, Scripting...); `contains`: a text in the message; "
            "`afterSequence`: only newer lines, to follow the log. What scripts print is in it.",
            ObjectSchema({{"minLevel", {{"enum", {"trace", "debug", "info", "warning", "error", "critical"}}}}, {"logger", {{"type", "string"}}}, {"contains", {{"type", "string"}}}, {"afterSequence", {{"type", "integer"}, {"minimum", 0}}},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}}}),
            Affinity::Any, Effect::Reads, [](const nlohmann::json &params) -> nlohmann::json {
                const auto minLevel        = spdlog::level::from_str(params.value("minLevel", std::string("trace")));
                const std::string logger   = params.value("logger", std::string());
                const std::string contains = params.value("contains", std::string());
                const uint64_t after       = params.value("afterSequence", uint64_t {0});
                bool truncated             = false;
                const auto records         = Logging::GetInstance()->GetRecords(
                    params.value("limit", size_t {100}),
                    [&](const Logging::LogRecord &record) {
                        return record.level >= minLevel && record.sequence > after && (logger.empty() || record.logger == logger) && record.message.find(contains) != std::string::npos;
                    },
                    truncated);
                nlohmann::json lines = nlohmann::json::array();
                for (const Logging::LogRecord &record : records) {
                    const auto level = spdlog::level::to_string_view(record.level);
                    lines.push_back({{"sequence", record.sequence}, {"time", UtcText(record.time)}, {"level", std::string(level.data(), level.size())}, {"logger", record.logger}, {"message", record.message}});
                }
                return {{"records", std::move(lines)}, {"truncated", truncated}};
            }});
    }
} // namespace Framework::Devtools
