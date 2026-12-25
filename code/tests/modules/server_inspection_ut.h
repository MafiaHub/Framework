/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "devtools_ut.h"
#include "server_packet_thread_ut.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <utility>

// The devtools of a whole server, with its script and packet threads running and a client on loopback.
namespace ServerInspectionTest {
    using Server = ServerPacketThreadTest::Server;
    using Client = ServerPacketThreadTest::Client;

    // Calls a command while the server ticks; a call nothing answers is an empty object.
    inline nlohmann::json Call(Server &server, const std::string &name, nlohmann::json params = nlohmann::json::object(), std::initializer_list<Client *> clients = {}) {
        auto ticket         = server.GetDevtools()->Commands().Submit(name, std::move(params));
        const bool answered = ServerPacketThreadTest::Pump(server, clients, [&ticket] {
            return ticket.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
        nlohmann::json answer = answered ? ticket.result.get() : nlohmann::json {{"ok", false}, {"error", "no answer"}};
        if (!answer["ok"].get<bool>()) {
            answer["result"] = nlohmann::json::object();
        }
        return answer;
    }

    inline constexpr const char *kScript = R"(
globalThis.seen = [];
Events.on('hello', (value) => { globalThis.seen.push(value); });
Events.on('broken', () => { throw new Error('handler broke'); });
Events.on('brokenLater', async () => { throw new Error('rejected later'); });
)";
} // namespace ServerInspectionTest

MODULE(server_inspection, {
    IT("is off unless asked for", {
        ServerInspectionTest::Server server;
        EQUALS(server.Start("fw_devtools_off"), true);
        EQUALS(server.GetDevtools() == nullptr, true);
    });

    IT("evaluates, emits and reports what scripts throw", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_scripts", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        const auto eval = [&server](const char *code) {
            return ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", code}});
        };
        const auto resources = ServerInspectionTest::Call(server, "script.resources")["result"]["resources"];
        EQUALS(resources.size() == 1 && resources[0]["name"] == "demo" && resources[0]["state"] == "running", true);

        EQUALS(eval("[1, {a: 'b'}]")["result"]["value"].dump() == R"([1,{"a":"b"}])", true);
        EQUALS(eval("undefined")["result"]["value"].is_null(), true);
        EQUALS(eval("nope.nope")["error"].get<std::string>().find("nope is not defined") != std::string::npos, true);
        EQUALS(ServerInspectionTest::Call(server, "script.eval", {{"name", "ghost"}, {"code", "1"}})["ok"].get<bool>(), false);

        EQUALS(ServerInspectionTest::Call(server, "script.emit", {{"name", "hello"}, {"args", nlohmann::json::parse(R"([{"n": 5}])")}})["ok"].get<bool>(), true);
        EQUALS(eval("seen[0].n")["result"]["value"] == 5, true);

        ServerInspectionTest::Call(server, "script.emit", {{"name", "broken"}});
        ServerInspectionTest::Call(server, "script.emit", {{"name", "brokenLater"}});
        const auto errors = ServerInspectionTest::Call(server, "script.errors", {{"name", "demo"}})["result"];
        const auto text   = errors.dump();
        EQUALS(errors["total"].get<int>(), 2);
        EQUALS(text.find("handler broke") != std::string::npos && text.find("rejected later") != std::string::npos, true);
        EQUALS(ServerInspectionTest::Call(server, "events.query", {{"kinds", {"script.error"}}})["result"]["events"].size(), size_t {2});

        EQUALS(ServerInspectionTest::Call(server, "script.restart", {{"name", "demo"}})["ok"].get<bool>(), true);
        const auto states = ServerInspectionTest::Call(server, "events.query", {{"kinds", {"script.state"}}})["result"]["events"];
        // Started at boot, then stopped and started again.
        EQUALS(states.size(), size_t {3});
        EQUALS(!states.empty() && states.back()["data"]["state"] == "started", true);
        EQUALS(eval("seen.length")["result"]["value"] == 0, true);
        EQUALS(ServerInspectionTest::Call(server, "script.resmon")["result"]["runtimes"].empty(), false);
    });

    IT("stops an endless script it was given, and runs the next one", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_endless", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        for (const char *code : {"while (true) {}", "Promise.resolve().then(() => { while (true) {} }); 1"}) {
            const auto stopped = ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", code}});
            EQUALS(stopped["ok"].get<bool>(), false);
            EQUALS(stopped.value("error", std::string()).starts_with("stopped"), true);
        }
        EQUALS(ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", "2 + 2"}})["result"]["value"] == 4, true);
    });

    IT("pauses, steps and resumes the tick while scripts go on", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_pause", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        EQUALS(ServerInspectionTest::Call(server, "tick.step", {{"count", 1}})["ok"].get<bool>(), false);
        EQUALS(ServerInspectionTest::Call(server, "tick.pause")["ok"].get<bool>(), true);
        const int held = server.ticks;
        ServerPacketThreadTest::PumpFor(server, {}, std::chrono::milliseconds(150));
        EQUALS(server.ticks, held);
        EQUALS(ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", "1"}})["ok"].get<bool>(), true);
        ServerInspectionTest::Call(server, "tick.step", {{"count", 3}});
        EQUALS(ServerPacketThreadTest::Pump(server, {}, [&] { return server.ticks >= held + 3; }), true);
        // And no further.
        ServerPacketThreadTest::PumpFor(server, {}, std::chrono::milliseconds(150));
        EQUALS(server.ticks, held + 3);
        EQUALS(ServerInspectionTest::Call(server, "tick.stats")["result"]["paused"].get<bool>(), true);
        ServerInspectionTest::Call(server, "tick.resume");
        EQUALS(ServerPacketThreadTest::Pump(server, {}, [&] { return server.ticks > held + 3; }), true);
        const auto timing = ServerInspectionTest::Call(server, "timing.systems")["result"];
        EQUALS(timing["systems"].empty(), false);
    });

    IT("describes a player from its join to its kick", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_player", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        ServerInspectionTest::Client client;
        EQUALS(ServerPacketThreadTest::Join(server, client), true);
        const std::string guid = Framework::Devtools::GuidText(static_cast<uint64_t>(client.Guid()));
        const uint64_t avatar  = server.Replication()->GetViewerId(client.Guid());
        const auto call        = [&](const char *name, nlohmann::json params = nlohmann::json::object()) {
            return ServerInspectionTest::Call(server, name, std::move(params), {&client});
        };

        const auto clients = call("net.clients")["result"]["clients"];
        EQUALS(clients.size(), size_t {1});
        EQUALS(!clients.empty() && clients[0]["guid"] == guid && clients[0]["name"] == "tester" && clients[0]["joined"] == true && clients[0]["replicating"] == true && clients[0]["avatar"] == avatar, true);
        EQUALS(call("net.status")["result"].value("joined", 0), 1);
        const auto interest = call("net.interest.player", {{"player", guid}})["result"];
        EQUALS(interest.value("visibleCount", 0), 1);
        EQUALS(!interest["visible"].empty() && interest["visible"][0] == avatar, true);
        EQUALS(call("net.interest.grid")["result"].value("occupiedCells", 0), 1);
        const auto entity = call("net.replication.entity", {{"networkId", avatar}})["result"];
        EQUALS(entity["owner"] == guid && entity["avatarOf"] == guid && entity["visibleTo"].size() == 1, true);
        EQUALS(call("net.replication.stats", {{"player", guid}})["result"]["stats"].value("spawns", 0) > 0, true);
        const auto voices = call("voice.players")["result"]["players"];
        EQUALS(voices.size() == 1 && voices[0]["guid"] == guid && voices[0]["tier"] == "normal", true);
        EQUALS(call("voice.status")["ok"].get<bool>(), true);
        EQUALS(call("net.kick", {{"player", "12"}})["ok"].get<bool>(), false);

        // The owner writes its own pose: the server's value is forced on it.
        const auto moved = call("ecs.set", {{"networkId", avatar}, {"component", DevtoolsTest::kTransform}, {"value", {{"position", {{"x", 25.0}}}}}});
        EQUALS(moved["result"].value("forcedOnOwner", false), true);
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&client] {
            const auto own = client.OwnAvatar();
            return own && own.get<Framework::Networking::Replication::Transform>().position.x == 25.0f;
        }), true);

        EQUALS(call("net.kick", {{"player", guid}, {"reason", "bye"}})["ok"].get<bool>(), true);
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            return client.disconnected && server.disconnects.load() == 1;
        }), true);
        const auto log = call("events.query", {{"kinds", {"player."}}, {"player", guid}})["result"]["events"];
        std::string kinds;
        for (const auto &event : log) {
            kinds += event["kind"].get<std::string>() + ' ';
        }
        STREQUALS(kinds.c_str(), "player.join player.ready player.leave ");
    });

    IT("shuts down with calls in hand", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_shutdown", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        auto tick   = server.GetDevtools()->Commands().Submit("tick.stats", nlohmann::json::object());
        auto script = server.GetDevtools()->Commands().Submit("script.eval", {{"name", "demo"}, {"code", "new Entity(1).position"}});
        server.Stop();
        EQUALS(tick.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready, true);
        EQUALS(script.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready, true);
    });
})
