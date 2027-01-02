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

#include "utils/streamed_assets/policy.h"
#include "voice/server/voice_server.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

    // One lane, `models`, of whatever files are in it.
    struct ModelsPolicy final: Framework::Utils::StreamedAssets::Policy {
        const std::vector<std::string> &GetLanes() const override {
            static const std::vector<std::string> lanes {"models"};
            return lanes;
        }
        bool broken = false;
        bool NormalizeEntry(std::string_view, std::string_view, std::string_view raw, std::string &out, std::string &) const override {
            if (broken) {
                throw std::runtime_error("this policy is broken");
            }
            out = raw;
            return true;
        }
        bool PrefersStore(std::string_view) const override {
            return true;
        }
    };

    // Lets nobody in, and never says no.
    inline constexpr const char *kDoorman = R"(
Events.on('playerConnecting', (connection) => {
    connection.update('in the queue');
    return new Promise(() => {});
});
)";
} // namespace ServerInspectionTest

MODULE(server_inspection, {
    IT("is off unless asked for", {
        ServerInspectionTest::Server server;
        EQUALS(server.Start("fw_devtools_off"), true);
        EQUALS(server.GetDevtools() == nullptr, true);
    });

    IT("has none in a build that was given no factory, whatever it is asked", {
        ServerInspectionTest::Server server;
        server.devtools        = true;
        server.devtoolsFactory = nullptr;
        EQUALS(server.Start("fw_devtools_absent"), true);
        EQUALS(server.GetDevtools() == nullptr, true);
    });

    IT("changes the tick rate while it runs", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_rate", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        EQUALS(ServerInspectionTest::Call(server, "tick.setRate", {{"hz", 0}})["ok"].get<bool>(), false);
        // A mod may write its options while the server runs.
        server.GetOptions().worldConfig.tickInterval = 0.01f;
        const auto set                               = ServerInspectionTest::Call(server, "host.info")["result"].value("tickRateHz", 0.0);
        EQUALS(set > 99.0 && set < 101.0, true);
        const auto rate = ServerInspectionTest::Call(server, "tick.setRate", {{"hz", 200}})["result"].value("rateHz", 0.0);
        EQUALS(rate > 199.9 && rate < 200.1, true);
        const auto info = ServerInspectionTest::Call(server, "host.info")["result"];
        EQUALS(info.value("role", std::string()) == "server" && info.value("listening", false) && info.value("tickRateHz", 0.0) > 199.0, true);
        EQUALS(Framework::CoreModules::GetTickInterval() < 0.0051, true);
        // Other modules read it too.
        Framework::CoreModules::SetTickInterval(1.0 / 60.0);
    });

    IT("shows who waits to be let in, refuses them, and counts how it ended", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_admission", ServerInspectionTest::kDoorman), true);
        if (!server.started) {
            break;
        }
        ServerInspectionTest::Client client;
        EQUALS(client.Connect(server.port), true);
        nlohmann::json waiting;
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            waiting = ServerInspectionTest::Call(server, "admission.list", nlohmann::json::object(), {&client})["result"]["requests"];
            return waiting.size() == 1 && waiting[0]["status"] == "in the queue";
        }), true);
        if (waiting.size() != 1) {
            break;
        }
        const std::string guid = waiting[0]["guid"].get<std::string>();
        EQUALS(waiting[0]["name"] == "tester" && waiting[0]["leftMs"].get<int64_t>() > 0, true);
        const auto call = [&](const char *name, nlohmann::json params = nlohmann::json::object()) {
            return ServerInspectionTest::Call(server, name, std::move(params), {&client});
        };
        EQUALS(call("admission.refuse", {{"guid", "12"}})["ok"].get<bool>(), false);
        EQUALS(call("admission.refuse", {{"guid", guid}, {"reason", "not today"}})["ok"].get<bool>(), true);
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            return call("admission.stats")["result"].value("refused", 0) == 1;
        }), true);
        EQUALS(call("admission.list")["result"]["requests"].empty(), true);
        const auto log = call("events.query", {{"kinds", {"admission."}}})["result"]["events"];
        EQUALS(log.size(), size_t {2});
        EQUALS(log.size() == 2 && log[0]["kind"] == "admission.request" && log[1]["data"]["outcome"] == "refused" && log[1]["data"]["reason"] == "not today", true);
    });

    IT("offers what is on disk, again when asked to", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools     = true;
        server.clientScript = "console.log('first');";
        EQUALS(server.Start("fw_devtools_delivery", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        const auto offered = [&server] {
            return ServerInspectionTest::Call(server, "delivery.offer")["result"]["resources"];
        };
        const auto before = offered();
        EQUALS(before.size(), size_t {1});
        // Whole answers, so that a failure says what went wrong.
        STREQUALS(ServerInspectionTest::Call(server, "delivery.refresh").dump().c_str(), R"({"ok":true,"result":{"changed":[],"failed":[],"stopped":[]}})");
        server.WriteClientScript("console.log('edited');");
        STREQUALS(ServerInspectionTest::Call(server, "delivery.refresh").dump().c_str(), R"({"ok":true,"result":{"changed":["demo"],"failed":[],"stopped":[]}})");
        const auto after = offered();
        EQUALS(before.size() == 1 && after.size() == 1 && before[0]["package"] != after[0]["package"], true);

        // Clients do not run what the server stopped, so they are told nothing of it.
        EQUALS(ServerInspectionTest::Call(server, "script.stop", {{"name", "demo"}})["ok"].get<bool>(), true);
        server.WriteClientScript("console.log('edited while stopped');");
        STREQUALS(ServerInspectionTest::Call(server, "delivery.refresh").dump().c_str(), R"({"ok":true,"result":{"changed":[],"failed":[],"stopped":[]}})");
        EQUALS(offered().empty(), true);
    });

    IT("says which resources it could not package, and why", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools     = true;
        server.clientScript = "console.log('first');";
        EQUALS(server.Start("fw_devtools_undeliverable", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        const auto offered = ServerInspectionTest::Call(server, "delivery.offer")["result"]["resources"];
        EQUALS(offered.size(), size_t {1});
        std::filesystem::remove(server.root / "resources" / "demo" / "client.js");
        const auto refreshed = ServerInspectionTest::Call(server, "delivery.refresh")["result"];
        EQUALS(refreshed["changed"].empty() && refreshed["failed"].size() == 1, true);
        EQUALS(refreshed["failed"].size() == 1 && refreshed["failed"][0]["name"] == "demo" && !refreshed["failed"][0]["error"].get<std::string>().empty(), true);
        // Whoever connects now still gets the last one that could be built.
        const auto kept = ServerInspectionTest::Call(server, "delivery.offer")["result"]["resources"];
        EQUALS(kept.size() == 1 && kept[0]["package"] == offered[0]["package"] && kept[0]["package"].is_object(), true);
        // But not under its old hash once its bytes are others.
        for (const auto &entry : std::filesystem::directory_iterator(server.root / ".packages")) {
            std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "half a package";
        }
        EQUALS(ServerInspectionTest::Call(server, "delivery.refresh")["result"]["failed"].size(), size_t {1});
        const auto damaged = ServerInspectionTest::Call(server, "delivery.offer")["result"]["resources"];
        EQUALS(damaged.size() == 1 && damaged[0]["package"].is_null(), true);
    });

    IT("tells clients nothing of a resource that failed and has no package left to give", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        const auto policy     = std::make_shared<ServerInspectionTest::ModelsPolicy>();
        server.devtools       = true;
        server.assetPakPolicy = policy;
        server.clientScript   = "console.log('first');";
        EQUALS(server.Start("fw_devtools_unsent", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        const auto resource = server.root / "resources" / "demo";
        std::filesystem::create_directories(resource / "models");
        std::ofstream(resource / "models" / "a.bin") << "a model";
        std::filesystem::remove(resource / "client.js");
        for (const auto &entry : std::filesystem::directory_iterator(server.root / ".packages")) {
            std::filesystem::remove(entry.path());
        }
        const auto refreshed = ServerInspectionTest::Call(server, "delivery.refresh")["result"];
        EQUALS(refreshed["changed"].empty() && refreshed["failed"].size() == 1, true);
    });

    IT("does not take asset paks that could not be built for asset paks that are gone", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        const auto policy     = std::make_shared<ServerInspectionTest::ModelsPolicy>();
        server.devtools       = true;
        server.assetPakPolicy = policy;
        EQUALS(server.Start("fw_devtools_broken_paks", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        const auto models = server.root / "resources" / "demo" / "models";
        std::filesystem::create_directories(models);
        std::ofstream(models / "a.bin") << "a model";
        EQUALS(ServerInspectionTest::Call(server, "delivery.refresh")["result"]["changed"].size(), size_t {1});
        for (const auto &entry : std::filesystem::directory_iterator(server.root / ".packages")) {
            std::filesystem::remove(entry.path());
        }
        policy->broken       = true;
        const auto refreshed = ServerInspectionTest::Call(server, "delivery.refresh")["result"];
        EQUALS(refreshed["stopped"].empty() && refreshed["changed"].empty() && refreshed["failed"].size() == 1, true);
    });

    IT("has clients stop a resource that ships nothing any more", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools       = true;
        server.assetPakPolicy = std::make_shared<ServerInspectionTest::ModelsPolicy>();
        const auto pak        = std::filesystem::temp_directory_path() / "fw_devtools_paks" / "resources" / "demo" / "models" / "a.bin";
        EQUALS(server.Start("fw_devtools_paks", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        std::filesystem::create_directories(pak.parent_path());
        std::ofstream(pak) << "a model";
        STREQUALS(ServerInspectionTest::Call(server, "delivery.refresh").dump().c_str(), R"({"ok":true,"result":{"changed":["demo"],"failed":[],"stopped":[]}})");
        std::filesystem::remove(pak);
        STREQUALS(ServerInspectionTest::Call(server, "delivery.refresh").dump().c_str(), R"({"ok":true,"result":{"changed":[],"failed":[],"stopped":["demo"]}})");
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
        const auto resmon = ServerInspectionTest::Call(server, "script.resmon")["result"];
        EQUALS(resmon["runtimes"].empty(), false);
        EQUALS(resmon["limits"]["scriptMs"].get<int>(), 10'000);
        EQUALS(resmon["limits"]["heapBytes"].get<uint64_t>(), uint64_t {1024} * 1024 * 1024);
        EQUALS(resmon["limits"]["workers"].get<int>(), 64);

        EQUALS(ServerInspectionTest::Call(server, "script.stop", {{"name", "demo"}})["result"]["state"] == "stopped", true);
        EQUALS(eval("1")["ok"].get<bool>(), false);
        EQUALS(ServerInspectionTest::Call(server, "script.start", {{"name", "demo"}})["result"]["state"] == "running", true);
        EQUALS(eval("1")["result"]["value"] == 1, true);
    });

    IT("stops an endless script it was given, and runs the next one", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_endless", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        for (const char *code : {"while (true) {}", "Promise.resolve().then(() => { while (true) {} }); 1", "({ toJSON() { while (true) {} } })", "({ toJSON() { process.nextTick(() => { while (true) {} }); return 1; } })"}) {
            const auto stopped = ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", code}});
            EQUALS(stopped["ok"].get<bool>(), false);
            EQUALS(stopped.value("error", std::string()).starts_with("stopped"), true);
        }
        EQUALS(ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", "2 + 2"}})["result"]["value"] == 4, true);
    });

    IT("stops a script that never ends in another resource than the one it was given", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools             = true;
        server.otherScripts["busy"] = "Events.on('spin', () => { while (true) {} });";
        EQUALS(server.Start("fw_devtools_endless_other", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        const auto evaluated = ServerInspectionTest::Call(server, "script.eval", {{"name", "demo"}, {"code", "Events.emit('spin'); 1"}});
        EQUALS(evaluated.value("error", std::string()).starts_with("stopped"), true);
        const auto emitted = ServerInspectionTest::Call(server, "script.emit", {{"name", "spin"}});
        EQUALS(emitted.value("error", std::string()).starts_with("stopped"), true);
        for (const char *resource : {"demo", "busy"}) {
            EQUALS(ServerInspectionTest::Call(server, "script.eval", {{"name", resource}, {"code", "2 + 2"}})["result"]["value"] == 4, true);
        }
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
        EQUALS(server.GetPlayerLimits().RaiseMaxPlayers(9).IsOk(), true);
        EQUALS(call("net.status")["result"].value("maxPlayers", 0), 9);
        const auto interest = call("net.interest.player", {{"player", guid}})["result"];
        EQUALS(interest.value("visibleCount", 0), 1);
        EQUALS(!interest["visible"].empty() && interest["visible"][0] == avatar, true);
        EQUALS(call("net.interest.grid")["result"].value("occupiedCells", 0), 1);
        // The far edge of the world is in the last cell, with what stands just inside it.
        EQUALS(call("ecs.set", {{"networkId", avatar}, {"component", DevtoolsTest::kTransform}, {"value", {{"position", {{"x", 10000.0}}}}}})["ok"].get<bool>(), true);
        nlohmann::json edge;
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            edge = call("net.interest.grid")["result"]["densest"];
            return !edge.empty() && edge[0]["cell"][0] == 199;
        }), true);
        const auto entity = call("net.replication.entity", {{"networkId", avatar}})["result"];
        EQUALS(entity["owner"] == guid && entity["avatarOf"] == guid && entity["visibleTo"].size() == 1, true);
        EQUALS(call("net.replication.stats", {{"player", guid}})["result"]["stats"].value("spawns", 0) > 0, true);
        const auto voices = call("voice.players")["result"]["players"];
        EQUALS(voices.size() == 1 && voices[0]["guid"] == guid && voices[0]["tier"] == "normal", true);
        EQUALS(call("voice.status")["ok"].get<bool>(), true);
        EQUALS(call("voice.status")["result"]["crowds"]["groups"].get<int>(), 0);
        const auto crowds = call("voice.crowds");
        EQUALS(crowds["ok"].get<bool>() && crowds["result"]["groups"].is_array(), true);
        EQUALS(crowds["result"]["groups"].empty(), true);
        EQUALS(call("voice.set", {{"player", guid}, {"tier", "shout"}, {"range", 12.5}, {"muted", true}})["ok"].get<bool>(), true);
        const auto shouting = call("voice.players")["result"]["players"];
        EQUALS(shouting.size() == 1 && shouting[0]["tier"] == "shout" && shouting[0]["muted"] == true && shouting[0]["deaf"] == false, true);
        EQUALS(call("voice.set", {{"player", guid}})["ok"].get<bool>(), false);
        EQUALS(call("voice.set", {{"player", "12"}, {"muted", true}})["ok"].get<bool>(), false);

        EQUALS(call("admission.stats")["result"].value("admitted", 0), 1);
        const auto peers = call("delivery.peers")["result"]["peers"];
        EQUALS(peers.size() == 1 && peers[0]["guid"] == guid && peers[0]["spawned"] == true && peers[0]["queuePosition"].is_null(), true);

        EQUALS(call("chat.broadcast", {{"text", "hello all"}})["result"].value("connections", 0), 1);
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            return client.chat.size() == 1 && client.chat[0] == "hello all";
        }), true);
        client.Say("hi there");
        client.Say("/help");
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            const auto stats = call("chat.status")["result"];
            return stats.value("lines", 0) == 1 && stats.value("commands", 0) == 1;
        }), true);
        const auto said = call("events.query", {{"kinds", {"chat.said"}}})["result"]["events"];
        EQUALS(said.size() == 2 && said[0]["data"]["text"] == "hi there", true);
        EQUALS(call("net.kick", {{"player", "12"}})["ok"].get<bool>(), false);

        // The owner writes its own pose: the server's value is forced on it.
        const auto moved = call("ecs.set", {{"networkId", avatar}, {"component", DevtoolsTest::kTransform}, {"value", {{"position", {{"x", 25.0}}}}}});
        EQUALS(moved["result"].value("forcedOnOwner", false), true);
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&client] {
            const auto own = client.OwnAvatar();
            return own && own.get<Framework::Networking::Replication::Transform>().position.x == 25.0f;
        }), true);

        // Paused, so that no replication pass clears the connection away behind it.
        EQUALS(call("tick.pause")["ok"].get<bool>(), true);
        EQUALS(call("net.kick", {{"player", guid}, {"reason", "bye"}})["ok"].get<bool>(), true);
        EQUALS(ServerPacketThreadTest::Pump(server, {&client}, [&] {
            return client.disconnected && server.disconnects.load() == 1;
        }), true);
        EQUALS(call("net.clients")["result"]["clients"].empty(), true);
        EQUALS(call("voice.players")["result"]["players"].empty(), true);
        const auto log = call("events.query", {{"kinds", {"player."}}, {"player", guid}})["result"]["events"];
        std::string kinds;
        for (const auto &event : log) {
            kinds += event["kind"].get<std::string>() + ' ';
        }
        STREQUALS(kinds.c_str(), "player.join player.ready player.leave ");
    });

    IT("routes voice as it is told, also while the tick is paused", {
        const DevtoolsTest::PrivateDirectory directory;
        ServerInspectionTest::Server server;
        server.devtools = true;
        EQUALS(server.Start("fw_devtools_voice", ServerInspectionTest::kScript), true);
        if (!server.started) {
            break;
        }
        ServerInspectionTest::Client talker;
        ServerInspectionTest::Client listener;
        EQUALS(ServerPacketThreadTest::Join(server, talker) && ServerPacketThreadTest::Join(server, listener), true);
        auto *voice         = Framework::CoreModules::GetVoiceServer();
        const auto origin   = static_cast<uint64_t>(talker.Guid());
        const auto hearing  = static_cast<uint64_t>(listener.Guid());
        const auto heard    = [&] {
            return voice->GetRelayRecipients(origin).size();
        };
        std::vector<unsigned char> frame(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + 1, 0);
        frame[0]                                       = ID_RAKVOICE_RELAY_DATA;
        frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
        std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &origin, sizeof(origin));
        MafiaNet::Packet packet {};
        packet.data   = frame.data();
        packet.length = static_cast<unsigned int>(frame.size());
        packet.guid   = MafiaNet::ToGuid(talker.Guid());
        voice->OnVoiceFrame(&packet);
        EQUALS(ServerPacketThreadTest::Pump(server, {&talker, &listener}, [&] { return heard() == 1; }), true);

        const auto call = [&](const char *name, nlohmann::json params = nlohmann::json::object()) {
            return ServerInspectionTest::Call(server, name, std::move(params), {&talker, &listener});
        };
        EQUALS(call("tick.pause")["ok"].get<bool>(), true);
        EQUALS(call("voice.set", {{"player", Framework::Devtools::GuidText(hearing)}, {"deaf", true}})["ok"].get<bool>(), true);
        EQUALS(heard(), size_t {0});
        EQUALS(call("voice.set", {{"player", Framework::Devtools::GuidText(hearing)}, {"deaf", false}})["ok"].get<bool>(), true);
        EQUALS(heard(), size_t {1});
        EQUALS(call("voice.set", {{"player", Framework::Devtools::GuidText(origin)}, {"muted", true}})["ok"].get<bool>(), true);
        EQUALS(heard(), size_t {0});
        call("tick.resume");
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
