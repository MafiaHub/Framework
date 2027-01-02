/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "core_modules.h"
#include "integrations/server/connection_gate.h"
#include "integrations/server/scripting/module.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"

#include <filesystem>
#include <cppfs/FileHandle.h>
#include <cppfs/fs.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

// The admission gate against a real Node engine and a real resource: what a playerConnecting
// handler does -- return, reject, throw, await, hang -- and what the gate decides for it. The
// network side is left out (no NetworkServer, so update() sends nothing); the decisions are what
// the instance acts on, and those are what is asserted.
class ConnectionGateTestRig {
  public:
    static std::string ResourcesPath() {
        return (std::filesystem::temp_directory_path() / "framework_gate_test_resources").string();
    }

    static void WriteResource() {
        Cleanup();
        cppfs::fs::open(ResourcesPath()).createDirectory();
        cppfs::fs::open(ResourcesPath() + "/gate").createDirectory();

        std::ofstream(ResourcesPath() + "/gate/package.json") << R"({ "name": "gate", "version": "1.0.0", "mafiahub": { "server": "main.js" } })";
        std::ofstream(ResourcesPath() + "/gate/main.js") << R"(
            const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
            globalThis.__aborted = [];
            Events.on("playerJoinAborted", (connection, reason) => { globalThis.__aborted.push(`${connection.nickname}:${reason}`); globalThis.__abortedId = connection.id; });
            Events.on("playerConnecting", async (connection) => {
                globalThis.__seenId = connection.id;
                globalThis.__seen = `${connection.nickname}|${connection.ticket}|${connection.ip}|${connection.steamId}|${connection.accountId}|${connection.language}`;
                switch (connection.nickname) {
                case "admit": return;
                case "refuse": connection.reject("Not on the whitelist"); return;
                case "refuse-default": connection.reject(); return;
                case "refuse-long": connection.reject("x".repeat(600)); return;
                case "throw": throw new Error("database is down");
                case "async-admit": await sleep(20); return;
                case "async-refuse": await sleep(20); connection.reject("Banned until Friday"); return;
                case "hang": await new Promise(() => {}); return;
                case "keep":
                    globalThis.__kept = connection;
                    await new Promise(() => {});
                    return;
                case "probe":
                    globalThis.__probe = connection;
                    globalThis.__pendingDuring = connection.isPending() ? 1 : 0;
                    return;
                }
            });
        )";
    }

    static void Cleanup() {
        cppfs::FileHandle dir = cppfs::fs::open(ResourcesPath());
        if (dir.exists()) {
            dir.removeDirectoryRec();
        }
    }

    // The handler under test runs in the gate resource's own runtime, so that is where these evaluate.
    static int32_t EvalInt(Framework::Scripting::NodeEngine *engine, const char *source) {
        v8::Isolate *isolate = engine->GetResourceRuntime("gate")->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine->GetContext();
        v8::Context::Scope contextScope(context);
        v8::TryCatch tryCatch(isolate);
        v8::Local<v8::Script> script;
        v8::Local<v8::Value> result;
        if (!v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, source).ToLocalChecked()).ToLocal(&script) || !script->Run(context).ToLocal(&result) || !result->IsNumber()) {
            return -1;
        }
        return result->Int32Value(context).FromMaybe(-1);
    }

    static std::string EvalString(Framework::Scripting::NodeEngine *engine, const char *source) {
        v8::Isolate *isolate = engine->GetResourceRuntime("gate")->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine->GetContext();
        v8::Context::Scope contextScope(context);
        v8::TryCatch tryCatch(isolate);
        v8::Local<v8::Script> script;
        v8::Local<v8::Value> result;
        if (!v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, source).ToLocalChecked()).ToLocal(&script) || !script->Run(context).ToLocal(&result) || !result->IsString()) {
            return {};
        }
        return *v8::String::Utf8Value(isolate, result);
    }

    // Tick the engine the way the server does until the gate settles something, or give up.
    static std::vector<Framework::Integrations::Server::AdmissionDecision> Settle(Framework::Integrations::Server::Scripting::ServerScriptingModule &module, Framework::Integrations::Server::ConnectionGate &gate, int maxMs = 1000) {
        std::vector<Framework::Integrations::Server::AdmissionDecision> out;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
        while (out.empty() && std::chrono::steady_clock::now() < deadline) {
            module.Update();
            gate.Collect(out);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return out;
    }

    static MafiaNet::RakNetGUID Guid(uint64_t value) {
        MafiaNet::RakNetGUID guid;
        guid.g           = value;
        guid.systemIndex = static_cast<MafiaNet::SystemIndex>(value & 0xFF);
        return guid;
    }

    static Framework::Networking::RPC::ClientIdentity Identity(const char *nickname) {
        Framework::Networking::RPC::ClientIdentity identity;
        identity.name    = nickname;
        identity.steamId   = "76561198000000000";
        identity.publicKey = std::string(Framework::Networking::RPC::ClientIdentity::kPublicKeyLength, '\x01');
        identity.ticket  = "one-time-ticket";
        identity.language = "pt-BR";
        return identity;
    }
};

MODULE(connection_gate, {
    using Rig = ConnectionGateTestRig;

    Rig::WriteResource();

    Framework::Integrations::Server::Scripting::ServerScriptingModule module;
    module.SetResourcesPath(Rig::ResourcesPath());
    const bool moduleReady = module.Init() == Framework::Scripting::ScriptingError::SCRIPTING_NONE;

    Framework::Integrations::Server::ConnectionGate gate;
    gate.Init(&module, nullptr, std::chrono::milliseconds(200));
    Framework::CoreModules::SetConnectionGate(&gate);

    IT("brings up a server scripting module", {
        EQUALS(moduleReady, true);
    });

    if (moduleReady) {
        IT("admits at once when nothing listens for playerConnecting", {
            EQUALS(gate.Begin(Rig::Guid(1), 1, Rig::Identity("admit"), "127.0.0.1"), false);
            EQUALS(gate.IsPending(1), false);
        });

        auto *resources         = module.GetResourceManager();
        const size_t discovered = resources->DiscoverResources();
        const bool started      = discovered == 1 && static_cast<bool>(resources->StartResource("gate"));

        IT("starts the resource holding the handler", {
            EQUALS(discovered, 1u);
            EQUALS(started, true);
        });

        IT("admits a connection whose handler returns", {
            EQUALS(gate.Begin(Rig::Guid(2), 2, Rig::Identity("admit"), "10.0.0.2"), true);
            EQUALS(gate.IsPending(2), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].guid.g, 2ull);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Admitted, true);
            EQUALS(gate.IsPending(2), false);
        });

        IT("hands the handler the identity, the ticket and the address", {
            // accountId is the first 128 bits of SHA-256 over the identity's 32 0x01 key bytes.
            STREQUALS(Rig::EvalString(module.GetEngine(), "globalThis.__seen").c_str(), "admit|one-time-ticket|10.0.0.2|76561198000000000|72cd6e8422c407fb6d098690f1130b7d|pt-BR");
        });

        IT("refuses with the script's reason", {
            EQUALS(gate.Begin(Rig::Guid(3), 3, Rig::Identity("refuse"), "10.0.0.3"), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Refused, true);
            STREQUALS(decisions[0].reason.c_str(), "Not on the whitelist");
        });

        IT("refuses with a generic reason when the script gives none", {
            EQUALS(gate.Begin(Rig::Guid(4), 4, Rig::Identity("refuse-default"), "10.0.0.4"), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Refused, true);
            STREQUALS(decisions[0].reason.c_str(), "The server refused the connection.");
        });

        // Every request ends in a join or in playerJoinAborted, never in both, and never twice.
        const auto aborted = [&] {
            return Rig::EvalString(module.GetEngine(), "globalThis.__aborted.splice(0).join()");
        };
        IT("tells the handlers how a request ended that did not become a player", {
            static_cast<void>(aborted());
            EQUALS(gate.Begin(Rig::Guid(20), 20, Rig::Identity("hang"), "10.0.0.20"), true);
            gate.Drop(20);
            STREQUALS(aborted().c_str(), "hang:left");
            // Each event gives the resource a copy of the connection: the id is what ties them together.
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__seenId"), 20);
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__abortedId"), 20);
            gate.Drop(20);
            gate.Abort(20, Framework::Integrations::Server::JoinAbortReason::Refused);
            STREQUALS(aborted().c_str(), "");

            // Decided, and what the instance made of it.
            EQUALS(gate.Begin(Rig::Guid(21), 21, Rig::Identity("async-admit"), "10.0.0.21"), true);
            EQUALS(Rig::Settle(module, gate).size(), 1u);
            STREQUALS(aborted().c_str(), "");
            gate.Abort(21, Framework::Integrations::Server::JoinAbortReason::Full);
            gate.Abort(21, Framework::Integrations::Server::JoinAbortReason::Full);
            STREQUALS(aborted().c_str(), "async-admit:full");

            // Let in and joined: what happens to the player later is no longer the request's.
            EQUALS(gate.Begin(Rig::Guid(22), 22, Rig::Identity("async-admit"), "10.0.0.22"), true);
            EQUALS(Rig::Settle(module, gate).size(), 1u);
            gate.Joined(22);
            gate.Abort(22, Framework::Integrations::Server::JoinAbortReason::Disconnected);
            STREQUALS(aborted().c_str(), "");

            // Let in by the handlers in the moment the player gave up: MafiaNet only says it is gone.
            EQUALS(gate.Begin(Rig::Guid(23), 23, Rig::Identity("async-admit"), "10.0.0.23"), true);
            EQUALS(Rig::Settle(module, gate).size(), 1u);
            gate.Drop(23);
            STREQUALS(aborted().c_str(), "async-admit:left");

            // Nobody was asked about this one.
            gate.Abort(24, Framework::Integrations::Server::JoinAbortReason::Disconnected);
            STREQUALS(aborted().c_str(), "");
        });

        IT("cuts an overlong reason rather than dropping it", {
            EQUALS(gate.Begin(Rig::Guid(5), 5, Rig::Identity("refuse-long"), "10.0.0.5"), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Refused, true);
            EQUALS(decisions[0].reason.size(), Framework::Integrations::Server::ConnectionGate::kMaxReasonLength);
        });

        IT("fails closed when a handler throws", {
            EQUALS(gate.Begin(Rig::Guid(6), 6, Rig::Identity("throw"), "10.0.0.6"), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::HandlerFailed, true);
            // The player is not shown the script's error.
            EQUALS(!decisions[0].reason.contains("database"), true);
        });

        IT("waits for an async handler before admitting", {
            EQUALS(gate.Begin(Rig::Guid(7), 7, Rig::Identity("async-admit"), "10.0.0.7"), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Admitted, true);
        });

        IT("takes a refusal made after an await", {
            EQUALS(gate.Begin(Rig::Guid(8), 8, Rig::Identity("async-refuse"), "10.0.0.8"), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Refused, true);
            STREQUALS(decisions[0].reason.c_str(), "Banned until Friday");
        });

        IT("refuses a connection whose handler never settles once the timeout passes", {
            const auto begun = std::chrono::steady_clock::now();
            EQUALS(gate.Begin(Rig::Guid(9), 9, Rig::Identity("hang"), "10.0.0.9"), true);
            const auto decisions = Rig::Settle(module, gate, 2000);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::TimedOut, true);
            EQUALS(std::chrono::steady_clock::now() - begun >= std::chrono::milliseconds(200), true);
        });

        IT("forgets a player who leaves while waiting", {
            const size_t waiting = gate.WaitingCount();
            EQUALS(gate.Begin(Rig::Guid(10), 10, Rig::Identity("hang"), "10.0.0.10"), true);
            EQUALS(gate.WaitingCount(), waiting + 1);
            EQUALS(gate.List().size(), gate.WaitingCount());
            gate.Drop(10);
            EQUALS(gate.WaitingCount(), waiting);
            EQUALS(gate.IsPending(10), false);
            EQUALS(Rig::Settle(module, gate, 400).empty(), true);
        });

        IT("reports pending while undecided and not after", {
            EQUALS(gate.Begin(Rig::Guid(11), 11, Rig::Identity("probe"), "10.0.0.11"), true);
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__pendingDuring"), 1);
            EQUALS(Rig::Settle(module, gate).size(), 1u);
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__probe.isPending() ? 1 : 0"), 0);
            // A decided connection's calls do nothing rather than throw.
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__probe.reject('late'); 7"), 7);
        });

        // A client keeps its guid for as long as it runs: one that gives up and asks again is a new request
        // under the same guid, and whoever still holds the first one's object must not answer for the second.
        IT("keeps a request's object from answering for the client's next request", {
            EQUALS(gate.Begin(Rig::Guid(12), 12, Rig::Identity("keep"), "10.0.0.12"), true);
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__kept.isPending() ? 1 : 0"), 1);
            gate.Drop(12);
            EQUALS(gate.Begin(Rig::Guid(12), 13, Rig::Identity("async-admit"), "10.0.0.12"), true);
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__kept.isPending() ? 1 : 0"), 0);
            EQUALS(Rig::EvalInt(module.GetEngine(), "globalThis.__kept.update('late'); globalThis.__kept.reject('late'); 7"), 7);
            EQUALS(gate.IsPending(12), true);
            const auto decisions = Rig::Settle(module, gate);
            EQUALS(decisions.size(), 1u);
            EQUALS(decisions[0].outcome == Framework::Integrations::Server::AdmissionOutcome::Admitted, true);
            EQUALS(decisions[0].request, 13ull);
        });

        static_cast<void>(resources->StopAll());
    }

    // Before the module's destructor takes the engine the gate's Promises belong to.
    gate.Shutdown();
    Framework::CoreModules::SetConnectionGate(nullptr);
    Rig::Cleanup();
});
