/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "commands.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace Framework::Devtools {
    void RegisterTimingCommands(Registry &registry, ReplicationSource source, const WorldProbe &probe) {
        registry.Add({"timing.systems",
            "What is slow in the replicated world: the `limit` (default 10) flecs systems with the largest `p95Us`, largest first, of the `total` that ran. `runs` since the start; the durations, in microseconds, over the last `window` (300) runs. "
            "`world` holds running totals since the world was made (observers are in `emitUs` only): read twice and subtract for a rate. The phases of the whole tick are tick.stats'.",
            ObjectSchema({{"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}), Affinity::Tick, Effect::Reads, [source, &probe](const nlohmann::json &params) {
                return WithWorld(source, [&](auto &, flecs::world &world) -> nlohmann::json {
                    struct Row {
                        std::string name;
                        uint64_t runs;
                        SampleWindow::Stats stats;
                    };
                    std::vector<Row> rows;
                    for (const auto &[id, system] : probe.Systems()) {
                        if (system.window.Count() > 0 && ecs_is_alive(world, id)) {
                            rows.push_back({world.entity(id).path(".", "").c_str(), system.window.Count(), system.window.Compute()});
                        }
                    }
                    std::ranges::sort(rows, [](const Row &left, const Row &right) {
                        return left.stats.p95Us != right.stats.p95Us ? left.stats.p95Us > right.stats.p95Us : left.name < right.name;
                    });
                    const size_t total = rows.size();
                    rows.resize(std::min(total, params.value("limit", size_t {10})));

                    nlohmann::json systems = nlohmann::json::array();
                    for (const Row &row : rows) {
                        systems.push_back({{"name", row.name}, {"runs", row.runs}, {"lastUs", row.stats.lastUs}, {"p50Us", row.stats.p50Us}, {"p95Us", row.stats.p95Us}, {"maxUs", row.stats.maxUs}});
                    }
                    const ecs_world_info_t *info = ecs_get_world_info(world);
                    const auto microseconds      = [](double seconds) {
                        return static_cast<uint64_t>(std::max(0.0, seconds * 1e6));
                    };
                    return {{"window", SampleWindow::kSize}, {"systems", std::move(systems)}, {"total", total},
                        {"world", {{"frames", info->frame_count_total}, {"frameUs", microseconds(info->frame_time_total)}, {"systemsUs", microseconds(info->system_time_total)}, {"emitUs", microseconds(info->emit_time_total)}, {"mergeUs", microseconds(info->merge_time_total)},
                                      {"systemsRan", info->systems_ran_total}, {"observersRan", info->observers_ran_total}}}};
                });
            }});
    }
} // namespace Framework::Devtools
