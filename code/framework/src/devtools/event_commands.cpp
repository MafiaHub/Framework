/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "commands.h"

#include "event_log.h"
#include "text.h"

#include <utility>

namespace Framework::Devtools {
    void RegisterEventCommands(Registry &registry, std::shared_ptr<EventLog> events) {
        const nlohmann::json count {{"type", "integer"}, {"minimum", 0}};
        registry.Add({"events.query",
            "What happened in this process, in order (the last 10000 events). The newest `limit` matches (default 50), oldest first: `sequence`, `tick`, `time`, `kind`, `entity` (a networkId), `player` (a connection's guid, a string), `data`. "
            "An item of `kinds` is a whole kind (`player.join`) or a prefix ending in a dot (`player.`). `sinceTick` and `untilTick` are inclusive, `afterSequence` and `beforeSequence` are not. "
            "To follow: pass an answer's `lastSequence` as the next `afterSequence`. `truncated`: older matches remain; ask again with `beforeSequence` set to the first `sequence` returned. "
            "`oldestSequence` greater than `afterSequence` + 1: some were dropped from the log. `lastSequence` below `afterSequence`: the process restarted.",
            ObjectSchema({{"kinds", {{"type", "array"}, {"items", {{"type", "string"}}}}}, {"entity", {{"type", "integer"}, {"minimum", 1}}}, {"player", {{"type", "string"}}}, {"sinceTick", count}, {"untilTick", count}, {"afterSequence", count}, {"beforeSequence", count},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}}}),
            Affinity::Any, Effect::Reads, [events = std::move(events)](const nlohmann::json &params) -> nlohmann::json {
                EventLog::Filter filter;
                filter.kinds          = params.value("kinds", filter.kinds);
                filter.entity         = params.value("entity", filter.entity);
                filter.sinceTick      = params.value("sinceTick", filter.sinceTick);
                filter.untilTick      = params.value("untilTick", filter.untilTick);
                filter.afterSequence  = params.value("afterSequence", filter.afterSequence);
                filter.beforeSequence = params.value("beforeSequence", filter.beforeSequence);
                filter.limit          = params.value("limit", filter.limit);
                if (params.contains("player")) {
                    const auto guid = ParseGuid(params.at("player").get<std::string>());
                    if (!guid || *guid == 0) {
                        throw CommandError("'player' is a connection's guid in decimal, as net.clients gives it");
                    }
                    filter.player = *guid;
                }

                const EventLog::Page page = events->Query(filter);
                nlohmann::json list       = nlohmann::json::array();
                for (const Event &event : page.events) {
                    list.push_back({{"sequence", event.sequence}, {"tick", event.tick}, {"time", UtcText(event.time)}, {"kind", event.kind}, {"entity", event.entity != 0 ? nlohmann::json(event.entity) : nlohmann::json(nullptr)},
                        {"player", event.player != 0 ? nlohmann::json(GuidText(event.player)) : nlohmann::json(nullptr)}, {"data", event.data}});
                }
                return {{"events", std::move(list)}, {"truncated", page.truncated}, {"tick", page.tick}, {"lastSequence", page.lastSequence}, {"oldestSequence", page.oldestSequence}};
            }});
    }
} // namespace Framework::Devtools
