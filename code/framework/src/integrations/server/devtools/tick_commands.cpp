/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "server_commands.h"

#include "../instance.h"
#include "tick_control.h"

#include <scripting/node_engine.h>

#include <utility>

namespace Framework::Integrations::Server {
    void RegisterTickCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;
        TickControl *ticks = &sources.ticks;

        registry.Add({"tick.stats",
            "How the server's ticks go: `ticks` run, `overruns` (over `budgetUs`), whether they are `paused` and the `stepsLeft` of tick.step, and, in microseconds over the last `window` (300) ticks, the whole tick (`total`) and each phase of it: `waitForScripts` (taking the world from a running script), `replication`, `network`, `game` (the mod's "
            "PostUpdate), `other`. `scriptsWaited`, not part of the tick: the longest the scripts waited for the world.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [ticks, tickInterval = sources.tickInterval](const nlohmann::json &) -> nlohmann::json {
                const auto stats = [](const Framework::Devtools::SampleWindow &window) -> nlohmann::json {
                    const auto computed = window.Compute();
                    return {{"lastUs", computed.lastUs}, {"p50Us", computed.p50Us}, {"p95Us", computed.p95Us}, {"p99Us", computed.p99Us}, {"maxUs", computed.maxUs}};
                };
                const TickControl::Windows &phases = ticks->Phases();
                const double interval              = tickInterval();
                return {{"ticks", ticks->Count()}, {"overruns", ticks->Overruns()}, {"paused", ticks->Paused()}, {"stepsLeft", ticks->StepsLeft()}, {"rateHz", 1.0 / interval}, {"budgetUs", interval * 1e6}, {"window", Framework::Devtools::SampleWindow::kSize},
                    {"total", stats(phases.total)}, {"phases", {{"waitForScripts", stats(phases.waitForScripts)}, {"replication", stats(phases.replication)}, {"network", stats(phases.network)}, {"game", stats(phases.game)}, {"other", stats(phases.other)}}},
                    {"scriptsWaited", stats(phases.scriptsWaited)}};
            }});
        registry.Add({"tick.pause", "Stop ticking: no replication and no game update, so the world holds still to be read. Scripts, packets and these commands go on; resume before long, since clients receive nothing meanwhile.", Framework::Devtools::ObjectSchema(),
            Affinity::Tick, Effect::Changes, [ticks](const nlohmann::json &) -> nlohmann::json {
                ticks->SetPaused(true);
                return {{"paused", true}, {"ticks", ticks->Count()}};
            }});
        registry.Add({"tick.resume", "Tick again.", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Changes, [ticks](const nlohmann::json &) -> nlohmann::json {
                          ticks->SetPaused(false);
                          return {{"paused", false}, {"ticks", ticks->Count()}};
                      }});
        registry.Add({"tick.step", "While paused, run `count` ticks (1 to 10000) at the usual rate, then hold again. Answers at once; tick.stats says when `stepsLeft` is 0. Steps asked for twice add up; only tick.resume cancels them.",
            Framework::Devtools::ObjectSchema({{"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 10000}}}}, {"count"}), Affinity::Tick, Effect::Changes, [ticks](const nlohmann::json &params) -> nlohmann::json {
                if (!ticks->Paused()) {
                    throw Framework::Devtools::CommandError("the server is not paused; call tick.pause first");
                }
                const auto count = params.at("count").get<uint32_t>();
                ticks->Step(count);
                return {{"steps", count}, {"ticks", ticks->Count()}};
            }});

        registry.Add({"tick.setRate", "Change how often the server ticks, and gives scripts their round, until it stops: `hz`, 1 to 1000. Clients already connected keep the rate they were told when they joined.",
            Framework::Devtools::ObjectSchema({{"hz", {{"type", "number"}, {"minimum", 1}, {"maximum", 1000}}}}, {"hz"}), Affinity::Tick, Effect::Changes, [set = sources.setTickInterval, tickInterval = sources.tickInterval](const nlohmann::json &params) -> nlohmann::json {
                set(1.0 / params.at("hz").get<double>());
                return {{"rateHz", 1.0 / tickInterval()}};
            }});

        registry.Add({"script.resmon",
            "What each resource costs, over the last minute: script time per tick (mean and worst), time collecting garbage, heap used, its limit and memory outside it, and how many times it was reported slow (over `slowMs`). `tick` and `packet` are the runtimes those threads build their script values in. `limits`, 0 for none: reaching `scriptMs` or `heapBytes` stops a resource; past `workers`, `new Worker()` throws.",
            Framework::Devtools::ObjectSchema(), Affinity::Script, Effect::Reads, [engine = sources.engine](const nlohmann::json &) -> nlohmann::json {
                Framework::Scripting::NodeEngine *node = engine();
                if (node == nullptr) {
                    throw Framework::Devtools::CommandError("this server has no scripting now");
                }
                nlohmann::json runtimes = nlohmann::json::array();
                for (const Framework::Scripting::RuntimeStats &runtime : node->GetRuntimeStats()) {
                    runtimes.push_back({{"name", runtime.name}, {"msPerTick", runtime.scriptMsPerTick}, {"worstTickMs", runtime.scriptMsMaxTick}, {"totalSeconds", runtime.scriptSeconds}, {"gcMsPerSecond", runtime.gcMsPerSecond}, {"gcPauses", runtime.gcPauses},
                        {"heapUsedBytes", runtime.heapUsedBytes}, {"heapTotalBytes", runtime.heapTotalBytes}, {"heapLimitBytes", runtime.heapLimitBytes}, {"externalBytes", runtime.externalBytes}, {"slowReports", runtime.slowReports}});
                }
                const Framework::Scripting::ScriptLimits &limits = node->GetLimits();
                return {{"runtimes", std::move(runtimes)}, {"slowMs", node->GetMonitor().GetSlowThresholdMs()}, {"limits", {{"scriptMs", limits.timeMs}, {"heapBytes", limits.heapBytes}, {"workers", limits.workers}}}};
            }});
    }
} // namespace Framework::Integrations::Server
