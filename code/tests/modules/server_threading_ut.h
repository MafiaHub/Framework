/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../free_port.h"

#include "core_modules.h"
#include "integrations/server/instance.h"
#include "networking/replication/replication_manager.h"
#include "scripting/resource/resource_manager.h"
#include "utils/crypto.h"
#include "utils/path.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <utils/version.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <cstdio>
#include <thread>
#include <utility>
#include <vector>

// A whole server, started on loopback and ticked from this thread as Run() ticks it: what the thread
// pools are wired to is only visible with all of it up.
namespace ServerThreadingTest {
    struct Server final: Framework::Integrations::Server::Instance {
        std::filesystem::path root;
        int32_t port = 0;
        std::vector<int> squares;
        uint32_t lanesUsed = 0;
        bool started       = false;
        // The resources folder as the server is given it, relative to the working directory.
        std::string resources;
        std::filesystem::path previousDirectory;
        // Set before Start: announces the server to this masterlist.
        std::string masterlistUrl;
        // Set before Start: reports to this telemetry endpoint. Without it the server reports nowhere, whatever
        // else gives it a token: a test must never reach the real endpoint.
        std::string telemetryUrl;

        ~Server() {
            Stop();
        }

        // A game's own per-tick loop, spread over the replication workers.
        void PostUpdate() override {
            squares.assign(256, 0);
            std::atomic<uint32_t> lanes {0};
            GetTickWorkers()->Run(static_cast<uint32_t>(squares.size()), [&](uint32_t i, uint32_t lane) {
                squares[i] = static_cast<int>(i * i);
                lanes.fetch_or(1u << lane);
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            });
            lanesUsed |= lanes.load();
        }

        static void Write(const std::filesystem::path &path, const std::string &text) {
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
        }

        bool Start(const char *name, int32_t replicationThreads, int32_t backgroundThreads) {
            // Beside the executable, and run from there, as a server is: the server finds its resources from the
            // working directory and stages their packages from the executable's, so the two have to agree.
            const std::filesystem::path home = std::filesystem::path(Framework::Utils::GetAbsolutePathA("."));
            previousDirectory                = std::filesystem::current_path();
            std::filesystem::current_path(home);
            resources = std::string(name) + "/resources";
            root      = home / name;
            std::filesystem::remove_all(root);
            Write(root / "resources" / "demo" / "package.json", R"({"name":"demo","version":"1.0.0","main":"server.js","mafiahub":{"server":"server.js","client":"client.js"}})");
            Write(root / "resources" / "demo" / "server.js", "globalThis.started = true;");
            Write(root / "resources" / "demo" / "client.js", "console.log('one');");

            static char arg0[] = "server";
            static char *argv[] = {arg0, nullptr};
            Framework::Integrations::Server::InstanceOptions opts;
            opts.services.masterlistUrl = masterlistUrl;

            opts.modSlug            = "threading_ut";
            opts.modName            = "Threading test";
            opts.modVersion         = "1.0.0";
            opts.gameName           = "test";
            opts.gameVersion        = "1";
            opts.bindHost           = "127.0.0.1";
            opts.bindPort           = TestNetwork::FreePort();
            opts.maxPlayers         = 8;
            opts.bindPublicServer   = !masterlistUrl.empty();
            opts.bindSecretKey      = masterlistUrl.empty() && telemetryUrl.empty() ? "" : "token";
            opts.telemetry          = !telemetryUrl.empty();
            opts.services.telemetryUrl = telemetryUrl;
            // The shortest a server may ask for is what it gets: 15 seconds.
            opts.services.telemetryIntervalSeconds = 1;
            opts.services.telemetryStatePath       = TelemetryState().string();
            opts.enableSignals      = false;
            opts.modConfigFile      = (root / "server.json").string();
            opts.resourcesPath      = resources;
            opts.replicationThreads = replicationThreads;
            opts.backgroundThreads  = backgroundThreads;
            opts.argc               = 1;
            opts.argv               = argv;
            auto result             = Init(opts);
            if (!result) {
                // Logging is paused in the suite: say why here, or a failure on another platform is a guess.
                fprintf(stderr, "server_threading: Init failed: %s\n", result.GetError().message.c_str());
                Shutdown();
                return false;
            }
            port    = opts.bindPort;
            started = true;
            return true;
        }

        // Ticks until `done` or the time is up.
        template <typename Done>
        bool TickUntil(Done done, std::chrono::milliseconds limit = std::chrono::seconds(10)) {
            const auto deadline = std::chrono::steady_clock::now() + limit;
            while (!done()) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return false;
                }
                Update();
            }
            return true;
        }

        std::filesystem::path TelemetryState() const {
            return root / "telemetry_state.json";
        }

        // The staging directory sits beside the resources folder.
        std::filesystem::path Staging() const {
            return root / ".packages";
        }

        std::filesystem::path Package() const {
            // Named after its hash; the earlier one is gone by the time a new one is served.
            for (const auto &entry : std::filesystem::directory_iterator(Staging())) {
                const std::string name = entry.path().filename().string();
                if (name.starts_with("demo.") && name.ends_with(".fwpak")) {
                    return entry.path();
                }
            }
            return {};
        }

        void Stop() {
            if (std::exchange(started, false)) {
                Shutdown();
            }
            std::error_code code;
            if (!previousDirectory.empty()) {
                std::filesystem::current_path(previousDirectory, code);
                previousDirectory.clear();
            }
            if (!root.empty()) {
                std::filesystem::remove_all(root, code);
            }
        }
    };
} // namespace ServerThreadingTest

MODULE(server_threading, {
    IT("starts a server with the thread pools it was asked for and shares them with the game", {
        ServerThreadingTest::Server server;
        const bool up = server.Start("fw_server_threading_pools", 3, 2);
        EQUALS(up, true);
        if (!up) {
            break;
        }
        EQUALS(Framework::CoreModules::GetTaskScheduler() == server.GetScheduler(), true);
        EQUALS(Framework::CoreModules::GetTickWorkers() == server.GetTickWorkers(), true);
        EQUALS(server.GetScheduler()->BackgroundWorkers(), 2u);
        // Three workers and the tick thread.
        EQUALS(server.GetTickWorkers()->Lanes(), 4u);

        for (int i = 0; i < 5; ++i) {
            server.Update();
        }
        // The game's loop in PostUpdate ran whole, on more than the tick thread.
        EQUALS(server.squares.size(), static_cast<size_t>(256));
        EQUALS(server.squares[255], 255 * 255);
        GREATER(std::popcount(server.lanesUsed), 1);
        server.Stop();
        EQUALS(Framework::CoreModules::GetTaskScheduler() == nullptr, true);
    });

    IT("runs background work off the tick thread and its completion inside a tick", {
        ServerThreadingTest::Server server;
        const bool up = server.Start("fw_server_threading_background", 0, 2);
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto tickThread = std::this_thread::get_id();
        std::atomic<bool> workedElsewhere {false};
        bool completedInTick = false;
        Framework::CoreModules::GetTaskScheduler()->RunInBackground(
            [&] {
                workedElsewhere = std::this_thread::get_id() != tickThread;
            },
            [&] {
                completedInTick = std::this_thread::get_id() == tickThread;
            });
        EQUALS(server.TickUntil([&] {
            return completedInTick;
        }),
            true);
        EQUALS(workedElsewhere.load(), true);
        server.Stop();
    });

    IT("answers a tick-thread web route from inside the server's tick", {
        ServerThreadingTest::Server server;
        const bool up = server.Start("fw_server_threading_route", 0, 1);
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto tickThread = std::this_thread::get_id();
        std::atomic<bool> onTick {false};
        server.GetWebserver()->RegisterTickThreadRequest("/world", [&](const httplib::Request &, httplib::Response &res) {
            onTick = std::this_thread::get_id() == tickThread;
            // The replicated world, which only the tick thread may read.
            res.set_content(std::to_string(Framework::CoreModules::GetReplication()->GetWorld().IdsOf<Framework::Networking::Replication::AnyEntity>().size()), "text/plain");
        });

        std::atomic<int> status {0};
        std::string body;
        std::thread client([&] {
            httplib::Client http("127.0.0.1", server.port);
            if (const auto res = http.Get("/world")) {
                body   = res->body;
                status = res->status;
            }
            else {
                status = -1;
            }
        });
        EQUALS(server.TickUntil([&] {
            return status.load() != 0;
        }),
            true);
        client.join();
        EQUALS(status.load(), 200);
        EQUALS(body == "0", true);
        EQUALS(onTick.load(), true);
        server.Stop();
    });

    IT("packages every client resource at boot, then a hot reload off the tick thread", {
        ServerThreadingTest::Server server;
        const bool up = server.Start("fw_server_threading_reload", 3, 2);
        EQUALS(up, true);
        if (!up) {
            break;
        }
        EQUALS(std::filesystem::exists(server.Package()), true);
        const std::string before = Framework::Utils::Crypto::Sha256FileHex(server.Package().string());
        EQUALS(server.TickUntil([&] {
            return server.GetScriptingModule()->GetResourceManager()->IsResourceRunning("demo");
        }),
            true);

        ServerThreadingTest::Server::Write(server.root / "resources" / "demo" / "client.js", "console.log('two, changed');");
        EQUALS(static_cast<bool>(server.GetScriptingModule()->GetResourceManager()->RestartResource("demo")), true);

        // The restart returned without the package having been rebuilt on this thread: what clients are
        // served is still what they were told, until a tick puts the new one in place.
        EQUALS(Framework::Utils::Crypto::Sha256FileHex(server.Package().string()) == before, true);
        EQUALS(server.TickUntil([&] {
            return Framework::Utils::Crypto::Sha256FileHex(server.Package().string()) != before;
        }),
            true);
        // Nothing of the build is left beside the served files.
        bool leftover = false;
        for (const auto &entry : std::filesystem::directory_iterator(server.Staging())) {
            leftover = leftover || entry.path().extension() == ".next";
        }
        EQUALS(leftover, false);
        EQUALS(server.GetScheduler()->PendingBackground(), static_cast<size_t>(0));
        server.Stop();
    });

    // A ping thread left running ends the process in std::terminate when the server is destroyed.
    IT("stops announcing itself to the masterlist when it shuts down", {
        httplib::Server masterlist;
        std::atomic<int> pings {0};
        masterlist.Post("/ping", [&](const httplib::Request &, httplib::Response &res) {
            ++pings;
            res.set_content("{}", "application/json");
        });
        const int masterlistPort = masterlist.bind_to_any_port("127.0.0.1");
        std::thread listener([&] {
            masterlist.listen_after_bind();
        });
        masterlist.wait_until_ready();
        {
            ServerThreadingTest::Server server;
            server.masterlistUrl = "http://127.0.0.1:" + std::to_string(masterlistPort);
            const bool up        = server.Start("fw_server_threading_masterlist", 0, 1);
            EQUALS(up, true);
            if (up) {
                EQUALS(server.TickUntil([&] {
                    return pings.load() > 0;
                }),
                    true);
            }
            server.Stop();
        }
        masterlist.stop();
        listener.join();
    });

    // The whole path: the tick thread's counts and times, the script thread's runtimes, the connector's thread and
    // its report, as the endpoint receives it. Slow by nature: a server reports every 15 seconds at the soonest.
    IT("reports what it measures to the telemetry endpoint", {
        httplib::Server endpoint;
        std::mutex mutex;
        std::vector<nlohmann::json> reports;
        std::string pushKey;
        endpoint.Post("/v1/metrics", [&](const httplib::Request &req, httplib::Response &res) {
            std::lock_guard lock(mutex);
            pushKey = req.get_header_value("X-API-KEY");
            reports.push_back(nlohmann::json::parse(req.body, nullptr, false));
            res.set_content("{}", "application/json");
        });
        const int endpointPort = endpoint.bind_to_any_port("127.0.0.1");
        std::thread listener([&] {
            endpoint.listen_after_bind();
        });
        endpoint.wait_until_ready();
        // A failed check leaves the case at once: the listener must be joined on that way out too, or destroying
        // it ends the process before the failure is reported.
        struct StopListener {
            httplib::Server &endpoint;
            std::thread &listener;
            ~StopListener() {
                endpoint.stop();
                if (listener.joinable()) {
                    listener.join();
                }
            }
        } stopListener {endpoint, listener};

        nlohmann::json report;
        nlohmann::json state;
        nlohmann::json stateAfter;
        {
            ServerThreadingTest::Server server;
            server.telemetryUrl = "http://127.0.0.1:" + std::to_string(endpointPort);
            const bool up       = server.Start("fw_server_threading_telemetry", 0, 1);
            EQUALS(up, true);
            if (up) {
                EQUALS(server.TickUntil([&] {
                    std::lock_guard lock(mutex);
                    return !reports.empty();
                }, std::chrono::seconds(30)), true);
                std::ifstream running(server.TelemetryState(), std::ios::binary);
                state = nlohmann::json::parse(running, nullptr, false);
            }
            const auto statePath = server.TelemetryState();
            // Shutdown alone: Stop() removes the server's folder, and the state with it.
            server.Shutdown();
            std::ifstream stopped(statePath, std::ios::binary);
            stateAfter = nlohmann::json::parse(stopped, nullptr, false);
            server.started = false;
            server.Stop();
        }
        {
            std::lock_guard lock(mutex);
            report = reports.empty() ? nlohmann::json() : reports.front();
        }

        EQUALS(report.is_object(), true);
        if (report.is_object()) {
            STREQUALS(pushKey.c_str(), "token");
            const auto &resource = report["resourceMetrics"][0]["resource"]["attributes"];
            const auto attribute = [](const nlohmann::json &attributes, const std::string &key) {
                for (const auto &entry : attributes) {
                    if (entry["key"] == key) {
                        return entry["value"]["stringValue"].get<std::string>();
                    }
                }
                return std::string("<none>");
            };
            STREQUALS(attribute(resource, "service.version").c_str(), Framework::Utils::Version::rel);
            STREQUALS(attribute(resource, "mafiahub.mod.version").c_str(), "1.0.0");

            const auto metric = [&report](const std::string &name) {
                for (const auto &entry : report["resourceMetrics"][0]["scopeMetrics"][0]["metrics"]) {
                    if (entry["name"] == "mafiahub.server." + name) {
                        return entry;
                    }
                }
                return nlohmann::json();
            };
            STREQUALS(metric("players")["gauge"]["dataPoints"][0]["asInt"].get<std::string>().c_str(), "0");
            STREQUALS(metric("players.max")["gauge"]["dataPoints"][0]["asInt"].get<std::string>().c_str(), "8");
            STREQUALS(metric("connections.pending")["gauge"]["dataPoints"][0]["asInt"].get<std::string>().c_str(), "0");
            // Every tick since the start is in the histogram, and they took time. How many there were in the 15
            // seconds depends on the machine: a loaded one ticks this server a few times a second.
            const auto ticks = metric("tick.duration")["histogram"]["dataPoints"][0];
            GREATER(std::stoull(ticks["count"].get<std::string>()), 5ULL);
            GREATER(ticks["sum"].get<double>(), 0.0);
            GREATER(metric("tick.rate")["gauge"]["dataPoints"][0]["asDouble"].get<double>(), 1.0);
            // The runtimes come from the script thread: the demo resource's is among them.
            bool demo = false;
            const auto heaps = metric("runtime.heap.used");
            if (heaps.is_object()) {
                for (const auto &point : heaps["gauge"]["dataPoints"]) {
                    demo = demo || (attribute(point["attributes"], "runtime") == "demo" && std::stoull(point["asInt"].get<std::string>()) > 0);
                }
            }
            EQUALS(demo, true);
            GREATER(std::stoull(metric("process.memory.rss")["gauge"]["dataPoints"][0]["asInt"].get<std::string>()), 1'000'000ULL);
        }

        // Not clean while it runs, clean once it has shut down: a crash leaves the first.
        EQUALS(state.is_object() && state.value("clean", true) == false, true);
        EQUALS(stateAfter.is_object() && stateAfter.value("clean", false) == true, true);
    });

    IT("reports nowhere when telemetry is off or the server has no token", {
        ServerThreadingTest::Server server;
        const bool up = server.Start("fw_server_threading_no_telemetry", 0, 1);
        EQUALS(up, true);
        if (up) {
            server.Update();
            // The connector writes its state the moment it starts: none means it never did.
            EQUALS(std::filesystem::exists(server.TelemetryState()), false);
        }
        server.Stop();
    });
});
