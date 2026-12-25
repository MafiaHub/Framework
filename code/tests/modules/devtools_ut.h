/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"

#include "devtools/commands.h"
#include "devtools/dev_server.h"
#include "devtools/event_log.h"
#include "devtools/instance_file.h"
#include "devtools/registry.h"
#include "devtools/sample_window.h"
#include "devtools/script_errors.h"
#include "devtools/text.h"
#include "devtools/world_probe.h"
#include "integrations/server/devtools/tick_control.h"
#include "logging/logger.h"
#include "utils/owner_only_file.h"

#include <httplib.h>
#ifdef _WIN32
#include <aclapi.h>
#endif
#include <mafianet/ecs.h>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <thread>

namespace DevtoolsTest {
    // Instance files written while it lives go to a directory of the test's own.
    class PrivateDirectory final {
      public:
        PrivateDirectory(): _root(std::filesystem::temp_directory_path() / ("fw_devtools_ut_" + std::to_string(Framework::Devtools::ProcessId()))) {
            std::filesystem::remove_all(_root);
            std::filesystem::create_directories(_root);
            Set(_root.string());
        }
        ~PrivateDirectory() {
            Set("");
            std::error_code error;
            std::filesystem::remove_all(_root, error);
        }

      private:
        static void Set(const std::string &value) {
#ifdef _WIN32
            _putenv_s("FW_DEV_DIR", value.c_str());
#else
            setenv("FW_DEV_DIR", value.c_str(), 1);
#endif
        }
        std::filesystem::path _root;
    };

    // On Windows: rules of its own, inherited from nowhere, for this user and the system.
    inline bool ClosedToOthers(const std::filesystem::path &path) {
#ifdef _WIN32
        std::wstring name               = path.wstring();
        PACL rules                      = nullptr;
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (::GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &rules, nullptr, &descriptor) != ERROR_SUCCESS) {
            return false;
        }
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision                      = 0;
        alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        HANDLE token = nullptr;
        DWORD size   = 0;
        bool closed  = ::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) != 0;
        if (closed) {
            closed = ::GetTokenInformation(token, TokenUser, user, sizeof(user), &size) != 0;
            ::CloseHandle(token);
        }
        closed = closed && ::GetSecurityDescriptorControl(descriptor, &control, &revision) && (control & SE_DACL_PROTECTED) != 0 && rules != nullptr;
        for (DWORD i = 0; closed && i < rules->AceCount; ++i) {
            void *entry = nullptr;
            closed      = ::GetAce(rules, i, &entry) != 0 && static_cast<const ACE_HEADER *>(entry)->AceType == ACCESS_ALLOWED_ACE_TYPE;
            if (closed) {
                PSID who = &static_cast<ACCESS_ALLOWED_ACE *>(entry)->SidStart;
                closed   = ::IsWellKnownSid(who, WinLocalSystemSid) || ::EqualSid(who, reinterpret_cast<const TOKEN_USER *>(user)->User.Sid);
            }
        }
        ::LocalFree(descriptor);
        return closed;
#else
        return (std::filesystem::status(path).permissions() & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) == std::filesystem::perms::none;
#endif
    }

    inline Framework::Devtools::Command Echo(const char *name, Framework::Devtools::Affinity affinity) {
        return {name, "Answers its parameters.", Framework::Devtools::ObjectSchema({{"n", {{"type", "integer"}}}}, {"n"}), affinity, Framework::Devtools::Effect::Reads, [](const nlohmann::json &params) {
                    return params;
                }};
    }

    // A server's world with the commands that read it, run on this thread.
    struct Rig {
        TestWorld::Server server;
        std::shared_ptr<Framework::Devtools::EventLog> events = std::make_shared<Framework::Devtools::EventLog>();
        Framework::Devtools::WorldProbe probe {events};
        Framework::Devtools::Registry registry;

        Rig() {
            const auto source = [this] {
                return server.manager;
            };
            Framework::Devtools::RegisterEventCommands(registry, events);
            Framework::Devtools::RegisterEcsCommands(registry, source);
            Framework::Devtools::RegisterTimingCommands(registry, source, probe);
            Framework::Devtools::RegisterReplicationCommands(registry, source);
            (void)server.world;
            probe.Sample(*server.manager);
        }

        nlohmann::json Call(const std::string &name, nlohmann::json params = nlohmann::json::object()) {
            auto ticket = registry.Submit(name, std::move(params));
            registry.Service(Framework::Devtools::Affinity::Tick);
            return ticket.result.get();
        }
        // As the ownership observer writes it once the owner's connection reached the world.
        void Own(uint64_t id, uint64_t guid) {
            server.world.WithFlecs([&](flecs::world &) {
                server.Entity(id).set<Framework::Networking::Replication::Ownership>({static_cast<MafiaNet::PeerGuid>(guid)});
            });
        }
        nlohmann::json Events(const std::string &kind) {
            return Call("events.query", {{"kinds", {kind}}})["result"]["events"];
        }
    };

    inline constexpr const char *kTransform = "Framework.Networking.Replication.FrameworkProtocol.Transform";
} // namespace DevtoolsTest

MODULE(devtools, {
    IT("runs a command on the thread it belongs to, and only there", {
        Framework::Devtools::Registry registry;
        registry.Add(DevtoolsTest::Echo("test.any", Framework::Devtools::Affinity::Any));
        registry.Add(DevtoolsTest::Echo("test.tick", Framework::Devtools::Affinity::Tick));
        registry.Add(DevtoolsTest::Echo("test.script", Framework::Devtools::Affinity::Script));

        EQUALS(registry.Submit("test.any", {{"n", 1}}).result.get()["result"]["n"].get<int>(), 1);
        auto tick   = registry.Submit("test.tick", {{"n", 2}});
        auto script = registry.Submit("test.script", {{"n", 3}});
        registry.Service(Framework::Devtools::Affinity::Tick);
        EQUALS(tick.result.get()["result"]["n"].get<int>(), 2);
        EQUALS(script.result.wait_for(std::chrono::seconds(0)) == std::future_status::timeout, true);
        registry.Service(Framework::Devtools::Affinity::Script);
        EQUALS(script.result.get()["result"]["n"].get<int>(), 3);
    });

    IT("refuses what is unknown, badly formed, or asked for after it closed", {
        Framework::Devtools::Registry registry;
        registry.Add(DevtoolsTest::Echo("test.tick", Framework::Devtools::Affinity::Tick));
        EQUALS(registry.Submit("test.none", nlohmann::json::object()).result.get()["ok"].get<bool>(), false);
        EQUALS(registry.Submit("test.tick", {{"n", "text"}}).result.get()["ok"].get<bool>(), false);
        EQUALS(registry.Submit("test.tick", {{"n", 1}, {"other", 1}}).result.get()["ok"].get<bool>(), false);
        bool threw = false;
        try {
            registry.Add(DevtoolsTest::Echo("test.tick", Framework::Devtools::Affinity::Any));
        }
        catch (const std::invalid_argument &) {
            threw = true;
        }
        EQUALS(threw, true);

        auto waiting   = registry.Submit("test.tick", {{"n", 1}});
        auto cancelled = registry.Submit("test.tick", {{"n", 1}});
        EQUALS(cancelled.Cancel(), true);
        registry.Add(DevtoolsTest::Echo("test.any", Framework::Devtools::Affinity::Any));
        registry.Close();
        EQUALS(registry.Submit("test.any", {{"n", 1}}).result.get()["ok"].get<bool>(), false);
        EQUALS(waiting.result.get()["ok"].get<bool>(), false);
        EQUALS(registry.Submit("test.tick", {{"n", 1}}).result.get()["ok"].get<bool>(), false);
    });

    IT("bounds what waits for a thread that does not come", {
        Framework::Devtools::Registry registry;
        registry.Add(DevtoolsTest::Echo("test.tick", Framework::Devtools::Affinity::Tick));
        std::vector<Framework::Devtools::Ticket> tickets;
        for (size_t i = 0; i < Framework::Devtools::Registry::kMaxPending; ++i) {
            tickets.push_back(registry.Submit("test.tick", {{"n", 1}}));
        }
        EQUALS(registry.Submit("test.tick", {{"n", 1}}).result.get()["ok"].get<bool>(), false);
    });

    IT("answers over HTTP to whoever has the token of the instance file", {
        const DevtoolsTest::PrivateDirectory directory;
        Framework::Devtools::Registry registry;
        registry.Add(DevtoolsTest::Echo("test.any", Framework::Devtools::Affinity::Any));
        registry.Add(DevtoolsTest::Echo("test.tick", Framework::Devtools::Affinity::Tick));
        Framework::Devtools::DevServer server(registry, "server", "unit");
        server.SetCallTimeout(std::chrono::milliseconds(50));
        EQUALS(server.Start(), true);
        const std::filesystem::path path = server.InstancePath();
        const auto file                  = nlohmann::json::parse(std::ifstream(path), nullptr, false);
        EQUALS(file.is_object(), true);
        EQUALS(file.value("name", std::string()) == "unit" && file.value("port", 0) == server.Port(), true);
        EQUALS(DevtoolsTest::ClosedToOthers(path), true);
        EQUALS(DevtoolsTest::ClosedToOthers(path.parent_path()), true);

        httplib::Client client("127.0.0.1", server.Port());
        auto refused = client.Get("/commands");
        EQUALS(refused && refused->status == 401, true);
        const httplib::Headers wrong {{"X-Fw-Token", std::string(file.value("token", std::string()).size(), '0')}};
        auto alsoRefused = client.Post("/call", wrong, R"({"name":"test.any","params":{"n":4}})", "application/json");
        EQUALS(alsoRefused && alsoRefused->status == 401, true);

        const httplib::Headers headers {{"X-Fw-Token", file.value("token", std::string())}};
        auto commands = client.Get("/commands", headers);
        EQUALS(commands && commands->status == 200 && nlohmann::json::parse(commands->body).size() == 2, true);
        auto called = client.Post("/call", headers, R"({"name":"test.any","params":{"n":4}})", "application/json");
        EQUALS(called && nlohmann::json::parse(called->body)["result"]["n"].get<int>() == 4, true);
        auto huge = client.Post("/call", headers, std::string(2'000'000, ' '), "application/json");
        EQUALS(huge && huge->status == 413, true);
        // Nobody services the tick here.
        auto late = client.Post("/call", headers, R"({"name":"test.tick","params":{"n":4}})", "application/json");
        EQUALS(late && nlohmann::json::parse(late->body)["error"].get<std::string>().starts_with("timeout"), true);

        registry.Close();
        server.Stop();
        EQUALS(std::filesystem::exists(path), false);
    });

    IT("writes a file its owner alone can open, and never over another", {
        const DevtoolsTest::PrivateDirectory directory;
        const auto path = std::filesystem::path(std::getenv("FW_DEV_DIR")) / "secret";
        EQUALS(Framework::Utils::WriteOwnerOnlyFile(path, "first"), true);
        EQUALS(DevtoolsTest::ClosedToOthers(path), true);
        EQUALS(Framework::Utils::WriteOwnerOnlyFile(path, "second"), false);
        std::string text;
        std::getline(std::ifstream(path) >> std::ws, text);
        STREQUALS(text.c_str(), "first");
    });

    IT("closes no directory through a link to it", {
        const DevtoolsTest::PrivateDirectory directory;
        const auto root = std::filesystem::path(std::getenv("FW_DEV_DIR"));
        std::filesystem::create_directory(root / "real");
        EQUALS(!Framework::Utils::MakeDirectoryOwnerOnly(root / "real") && DevtoolsTest::ClosedToOthers(root / "real"), true);
        std::error_code unsupported; // Windows lets few accounts make one
        std::filesystem::create_directory_symlink(root / "real", root / "link", unsupported);
        if (!unsupported) {
            EQUALS(Framework::Utils::MakeDirectoryOwnerOnly(root / "link") == std::errc::not_a_directory, true);
        }
    });

    IT("pages the event log by kind and sequence", {
        Framework::Devtools::EventLog log;
        for (int i = 0; i < 10; ++i) {
            log.SetTick(static_cast<uint64_t>(i));
            log.Record({.kind = i % 2 == 0 ? "player.join" : "script.error", .player = 7});
        }
        Framework::Devtools::EventLog::Filter filter;
        filter.kinds = {"player."};
        filter.limit = 3;
        auto page    = log.Query(filter);
        EQUALS(page.events.size(), size_t {3});
        EQUALS(page.truncated, true);
        EQUALS(page.events.front().sequence, uint64_t {5});
        filter.beforeSequence = 5;
        page                  = log.Query(filter);
        EQUALS(page.events.size(), size_t {2});
        EQUALS(page.truncated, false);
        // A kind without the dot is a whole kind.
        filter.kinds = {"player"};
        EQUALS(log.Query(filter).events.empty(), true);
    });

    IT("gives a failing script a bounded share of the event log", {
        const auto log = std::make_shared<Framework::Devtools::EventLog>();
        Framework::Devtools::ScriptErrors errors(log);
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; ++i) {
            errors.Add("loud", std::to_string(i), start);
        }
        errors.Add("quiet", "once", start);
        const auto loud = errors.Query("loud", 200);
        EQUALS(loud.errors.size(), Framework::Devtools::ScriptErrors::kKeptPerResource);
        EQUALS(loud.total, uint64_t {100});
        EQUALS(loud.eventsDropped, uint64_t {100 - Framework::Devtools::ScriptErrors::kMaxEventsPerSecond});
        STREQUALS(loud.errors.back().message.c_str(), "99");
        STREQUALS(errors.Query("", 1).errors.front().resource.c_str(), "quiet");
        // The event is only a sign: script.errors has the text.
        errors.Add("long", std::string(5000, 'x'), start);
        const auto longest = log->Query({}).events.back().data["message"].get<std::string>();
        EQUALS(longest.size(), Framework::Devtools::ScriptErrors::kMaxEventMessageBytes);
        EQUALS(errors.Query("long", 1).errors.front().message.size(), size_t {5000});

        // By time, not by tick: scripts run on while the tick is paused.
        const uint64_t before = log->Query({}).lastSequence;
        errors.Add("loud", "again", start + std::chrono::seconds(1));
        EQUALS(log->Query({}).lastSequence, before + 1);
    });

    IT("keeps logged lines as records once asked to", {
        auto *logging  = Framework::Logging::GetInstance();
        bool truncated = false;
        const auto all = [](const Framework::Logging::LogRecord &record) {
            return record.logger == "DevtoolsTest";
        };
        // While logging is paused, as it is in the suite, every logger is one that drops its lines.
        logging->PauseLogging(false);
        auto logger = Framework::Logging::GetLogger("DevtoolsTest");
        logger->info("before");
        logger->flush();
        logging->RecordLines(2);
        for (const std::string &line : {std::string("one"), "two" + std::string(100'000, '.'), std::string("three")}) {
            logger->info(line);
        }
        std::vector<Framework::Logging::LogRecord> records;
        // The sinks run on the logging thread.
        for (int i = 0; i < 500 && (records.empty() || records.back().message != "three"); ++i) {
            logger->flush();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            records = logging->GetRecords(10, all, truncated);
        }
        logging->PauseLogging(true);
        EQUALS(records.size(), size_t {2});
        // Lines have no limit of their own, and what is kept does.
        const std::string first = records.empty() ? std::string() : records.front().message;
        EQUALS(first.starts_with("two.") && first.size() <= Framework::Logging::Logger::kMaxRecordBytes, true);
        logging->RecordLines(0);
        EQUALS(logging->GetRecords(10, all, truncated).empty(), true);
    });

    IT("holds ticks back while paused, but for those stepped", {
        Framework::Integrations::Server::TickControl ticks;
        EQUALS(ticks.Take(), true);
        ticks.SetPaused(true);
        EQUALS(ticks.Take(), false);
        ticks.Step(2);
        // Somebody else pausing again takes nothing from whoever asked for the steps.
        ticks.SetPaused(true);
        EQUALS(ticks.StepsLeft(), uint32_t {2});
        EQUALS(ticks.Take() && ticks.Take(), true);
        EQUALS(ticks.Take(), false);
        ticks.SetPaused(false);
        EQUALS(ticks.Take(), true);
        EQUALS(ticks.Count(), uint64_t {4});
    });

    IT("leaves the protocol two peers compare unchanged", {
        TestWorld::Server plain;
        TestWorld::Server inspected;
        (void)plain.world;
        (void)inspected.world;
        Framework::Devtools::WorldProbe probe(std::make_shared<Framework::Devtools::EventLog>());
        probe.Sample(*inspected.manager);
        const auto hash = [](TestWorld::Server &server) {
            uint64_t value = 0;
            server.manager->GetWorld().WithFlecs([&value](flecs::world &world) {
                value = MafiaNet::ecs::ProtocolHash(world);
            });
            return value;
        };
        EQUALS(hash(plain), hash(inspected));

        // Nor when the world is inspected before replication starts.
        TestWorld::Server early(false);
        (void)early.world;
        Framework::Devtools::WorldProbe earlyProbe(std::make_shared<Framework::Devtools::EventLog>());
        earlyProbe.Sample(*early.manager);
        early.manager->Start();
        EQUALS(hash(plain), hash(early));
    });

    IT("records an entity's life, each step once", {
        DevtoolsTest::Rig rig;
        const uint64_t id = rig.server.Make();
        auto spawned      = rig.Events("entity.spawn");
        EQUALS(spawned.size(), size_t {1});
        EQUALS(!spawned.empty() && spawned[0]["entity"] == id, true);
        STREQUALS((spawned.empty() ? std::string() : spawned[0]["data"].value("type", std::string())).c_str(), TestWorld::Plain::kTypeName);

        rig.Own(id, 18446744073709551557ull);
        const auto owned = rig.Events("entity.owner");
        EQUALS(owned.size(), size_t {1});

        rig.server.world.Destroy(id);
        const auto gone = rig.Events("entity.despawn");
        EQUALS(gone.size(), size_t {1});
        EQUALS(!gone.empty() && gone[0]["entity"] == id, true);
    });

    IT("queries, reads and writes entities by the id scripts use", {
        DevtoolsTest::Rig rig;
        const uint64_t near_ = rig.server.Make();
        const uint64_t far_  = rig.server.Make();
        const auto written   = rig.Call("ecs.set", {{"networkId", far_}, {"component", DevtoolsTest::kTransform}, {"value", {{"position", {{"x", 50.0}, {"y", 0.0}, {"z", 0.0}}}}}});
        EQUALS(written["ok"].get<bool>(), true);
        {
            const auto entity = rig.server.world.Read<TestWorld::Plain>(far_);
            EQUALS(entity.Get<Framework::Networking::Replication::Transform>()->position.x, 50.0f);
        }
        const auto read = rig.Call("ecs.get", {{"networkId", far_}, {"component", "Transform"}});
        EQUALS(read["ok"].get<bool>() && read["result"]["position"]["x"] == 50.0, true);

        const auto all = rig.Call("ecs.query", {{"expr", DevtoolsTest::kTransform}, {"limit", 1}})["result"];
        EQUALS(all["total"].get<int>(), 2);
        EQUALS(all["results"].size(), size_t {1});
        EQUALS(all["truncated"].get<bool>(), true);
        const auto close = rig.Call("ecs.query", {{"expr", DevtoolsTest::kTransform}, {"near", {{"component", "Transform"}, {"at", {0, 0, 0}}, {"radius", 10}}}})["result"];
        EQUALS(close["total"].get<int>(), 1);
        EQUALS(!close["results"].empty() && close["results"][0]["networkId"] == near_, true);
    });

    IT("names an entity by its whole id, once its index was used before", {
        DevtoolsTest::Rig rig;
        rig.server.world.Destroy(rig.server.Make());
        const uint64_t id    = rig.server.Make();
        const uint64_t whole = rig.server.Entity(id).id();
        EQUALS(whole > 0xffffffffull, true);
        const auto found = rig.Call("ecs.query", {{"expr", DevtoolsTest::kTransform}})["result"]["results"];
        EQUALS(found.size() == 1 && found[0]["id"] == whole && found[0]["networkId"] == id, true);
        EQUALS(rig.Call("ecs.entity", {{"networkId", id}})["result"]["id"] == whole, true);
    });

    IT("describes components, entities, types and state bags", {
        DevtoolsTest::Rig rig;
        const uint64_t id = rig.server.Make();
        const auto page   = rig.Call("ecs.components", {{"limit", 2}})["result"];
        EQUALS(page["components"].size(), size_t {2});
        EQUALS(page["truncated"].get<bool>() && page["total"].get<int>() > 2, true);
        const auto next = rig.Call("ecs.components", {{"limit", 2}, {"offset", 2}})["result"]["components"];
        EQUALS(next.size() == 2 && next[0]["name"] != page["components"][0]["name"], true);
        const auto transform = rig.Call("ecs.components", {{"contains", DevtoolsTest::kTransform}})["result"]["components"];
        EQUALS(transform.size() == 1 && transform[0]["replicatedFrom"] == "owner" && transform[0]["reflection"] == true && !transform[0]["members"].empty(), true);

        const auto entity = rig.Call("ecs.entity", {{"networkId", id}})["result"];
        EQUALS(entity["networkId"] == id && entity["components"].dump().find("Transform") != std::string::npos, true);
        const auto types = rig.Call("ecs.types")["result"];
        EQUALS(types["total"] == 1 && types["types"].size() == 1 && types["types"][0]["name"] == TestWorld::Plain::kTypeName, true);
        EQUALS(rig.Call("ecs.state", {{"networkId", id}})["result"]["state"].empty(), true);
    });

    IT("refuses what it cannot do and changes nothing", {
        DevtoolsTest::Rig rig;
        const uint64_t id = rig.server.Make();
        const auto fails  = [&rig](const char *name, nlohmann::json params) {
            const auto answer = rig.Call(name, std::move(params));
            return !answer["ok"].get<bool>() && !answer["error"].get<std::string>().empty();
        };
        EQUALS(fails("ecs.query", {{"expr", "No.Such.Component"}}), true);
        EQUALS(fails("ecs.query", {{"expr", "((("}}), true);
        EQUALS(fails("ecs.get", {{"networkId", id + 1000}, {"component", "Transform"}}), true);
        EQUALS(fails("ecs.set", {{"networkId", id}, {"component", "Transform"}, {"value", {{"position", {{"x", 9.0}}}, {"nonsense", 1}}}}), true);
        // What the replication manager keeps in step with something else.
        EQUALS(fails("ecs.set", {{"networkId", id}, {"component", "Ownership"}, {"value", {{"owner", 7}}}}), true);
        EQUALS(fails("ecs.set", {{"networkId", id}, {"component", "Avatar"}, {"value", {{"player", 7}}}}), true);
        EQUALS(fails("ecs.set", {{"networkId", id}, {"component", "EntityType"}, {"value", {{"id", 7}}}}), true);
        const auto entity = rig.server.world.Read<TestWorld::Plain>(id);
        EQUALS(entity.Get<Framework::Networking::Replication::Ownership>()->owner == MafiaNet::UNASSIGNED_PEER_GUID, true);
        EQUALS(entity.Get<Framework::Networking::Replication::Transform>()->position.x, 0.0f);
    });

    IT("writes an owner's guid without losing digits", {
        DevtoolsTest::Rig rig;
        const uint64_t id   = rig.server.Make();
        const uint64_t guid = 18446744073709551557ull; // past what a JavaScript number holds
        rig.Own(id, guid);
        const auto entity = rig.Call("net.replication.entity", {{"networkId", id}});
        EQUALS(entity["ok"].get<bool>(), true);
        STREQUALS((entity["result"].value("owner", std::string())).c_str(), "18446744073709551557");
        const auto component = rig.Call("ecs.get", {{"networkId", id}, {"component", "Ownership"}});
        EQUALS(component["ok"].get<bool>(), true);
        STREQUALS(component["result"].dump().c_str(), R"({"owner":"18446744073709551557"})");
    });
})
