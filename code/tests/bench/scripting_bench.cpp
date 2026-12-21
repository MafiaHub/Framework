/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// What the scripting layer's hot paths cost: starting a resource's runtime, an event and an export
// call within a resource and across two or three, and the vector and entity bindings a gamemode calls
// every tick. The rows a server's script thread prices differently are printed a second time with a
// ScriptGate installed as the server installs one: V8 then reports every call the API makes into
// script to the gate, which reads the script's stack to tell a nested call from an outermost one.
//
// Three resources run from disk, each in its own runtime with the bindings a server gives one. It is
// not a server: everything runs on the main thread, with no script thread, no tick and, but for the
// gated rows, no gate. The loops are script, written against the public API; only what a mod would
// bind itself (a native returning or taking a vector, one wrapping an entity) is bound here, on
// `Bench`. The entity is a real one, in a server world with no network and no connection behind it:
// wrapping it asks that world what a server asks its own, and nothing replicates. Build it in
// RelWithDebInfo or Release; a Debug number says little.
//
// Beside each time is the number of instructions the process ran per iteration, where the system counts
// them (macOS): every thread's, so V8's helpers are in it, but it repeats to about half a percent on a
// machine whose clock does not.
//
// `FrameworkScriptingBench overrun <tick work in ms> [seconds] [resources]` is a server instead: a whole
// Instance with its script thread, whose every tick spends that long in PostUpdate, and resources that each
// run setInterval(fn, 10) and await a promise and an immediate in it. It prints what the scripts got done
// beside such ticks, and what the ticks waited for them. Past 16.7 ms every tick overruns its interval.
//
// `FrameworkScriptingBench send <send work in ms> [seconds] [resources] [entity]` is the same server with one client on
// loopback and an entity whose encoding takes that long: the work is in the send that ends the replication
// pass instead of in the game's part of the tick.
//
// `FrameworkScriptingBench post [seconds] [busy]` is that server with ticks that do nothing: how long a task posted to
// the script thread from another thread waits before it runs, and what processor time the whole process uses
// while nothing is posted at all.

#include "../free_port.h"
#include "../replication_test_world.h"
#include "core_modules.h"
#include "integrations/server/instance.h"
#include "integrations/server/scripting/builtins/pending_connection.h"
#include "integrations/server/scripting/builtins/voice.h"
#include "logging/logger.h"
#include "networking/account_key.h"
#include "networking/network_client.h"
#include "networking/replication/entity_registry.h"
#include "networking/rpc/client_identity.h"
#include "networking/rpc/client_join.h"
#include "networking/rpc/client_spawn_ready.h"
#include "networking/rpc/server_resources.h"
#include "networking/rpc/server_spawn_ready.h"
#include "scripting/builtins/builtins.h"
#include "scripting/builtins/chat.h"
#include "scripting/builtins/console.h"
#include "scripting/builtins/entity.h"
#include "scripting/builtins/execution_environment.h"
#include "scripting/builtins/exports.h"
#include "scripting/builtins/imports.h"
#include "scripting/builtins/messages.h"
#include "scripting/builtins/player.h"
#include "scripting/builtins/state_bag.h"
#include "scripting/event_metadata.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"
#include "scripting/script_gate.h"
#include "scripting/scripting_catalog.h"
#include "scripting/timer_metadata.h"

#include <v8pp/function.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <atomic>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <libproc.h>
#include <unistd.h>
#endif
#ifndef _WIN32
#include <sys/resource.h>
#endif

// Named: a protocol type needs a name that is the same on both peers.
namespace ScriptingBench {
    // How long one encoding of a Laden takes, in microseconds.
    std::atomic<int64_t> gEncodeWorkUs {0};

    struct Laden {
        uint32_t value = 0;
    };
    // An entity whose encoding is the send's work, and the client's avatar, so that it is in view.
    struct LadenProp final {
        static constexpr const char *kTypeName = "Bench::LadenProp";
        static void RegisterComponents(flecs::world &world) {
            world.component<Laden>().set(MafiaNet::ecs::Replicate {}).set(MafiaNet::ecs::Codec::Of<Laden>(
                [](const Laden &laden, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                    out.Write(laden.value);
                    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(gEncodeWorkUs.load());
                    while (std::chrono::steady_clock::now() < until) {}
                },
                [](Laden &laden, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                    return in.Read(laden.value);
                },
                "bench-laden"));
        }
        static void Init(flecs::entity entity) {
            entity.set<Laden>({});
        }
    };
} // namespace ScriptingBench

namespace {
    using Clock = std::chrono::steady_clock;

    // Thrown once the reason is printed: main stops the resources, shuts the engine down and removes what it wrote.
    struct Failed {};

    constexpr int kWarmupRounds   = 10;
    constexpr int kTimedRounds    = 15;
    constexpr int kRuntimePairs   = 20;
    constexpr int kCrossingLoop   = 100000;
    constexpr int kBindingLoop    = 1000000;
    constexpr const char *kCaller = "bench-caller";
    constexpr const char *kCallee = "bench-callee";
    constexpr const char *kThird  = "bench-third";

    // `expected` is what the row's function returns after `n` iterations; `counter`, when set, names a
    // function whose result the round must have advanced by `n`. A row that got faster by no longer
    // doing its work fails instead of printing.
    struct Row {
        const char *name;
        const char *function;
        int iterations;
        double (*expected)(double n);
        const char *counter = nullptr;
        // Printed again with a gate installed.
        bool gated = false;
    };

    const Row kRows[] = {
        {"event, handler in same resource", "emitSame", kCrossingLoop, [](double n) { return n; }, "handledSame", true},
        {"event, handler in other resource", "emitOther", kCrossingLoop, [](double n) { return n; }, "handledOther", true},
        {"event, two other resources in turn", "emitAlternating", kCrossingLoop, [](double n) { return n; }, "handledAlternating", true},
        {"export call, 2 numbers", "exportNumbers", kCrossingLoop, [](double n) { return n * (n - 1) / 2 + 2 * n; }, nullptr, true},
        {"export call, small record", "exportRecord", kCrossingLoop, [](double n) { return 100 * n; }, nullptr, true},
        {"export call, Vector3", "exportVector", kCrossingLoop, [](double n) { return 0.25 * n; }, nullptr, true},
        {"export call, function", "exportFunction", kCrossingLoop, [](double n) { return n; }},
        {"export call, object with a method", "exportMethod", kCrossingLoop, [](double n) { return n; }},
        {"new Vector3(1,2,3)", "construct", kBindingLoop, [](double) { return 6.0; }},
        {"a.add(b)", "add", kBindingLoop, [](double n) { return 1 + 0.5 * n; }},
        {"v.x read", "readX", kBindingLoop, [](double n) { return 0.5 * n; }},
        {"native returning Vector3", "nativeReturning", kBindingLoop, [](double) { return 2.0; }, nullptr, true},
        {"native taking Vector3", "nativeTaking", kBindingLoop, [](double n) { return 0.25 * n; }},
        {"same entity wrapped again", "wrapEntity", kBindingLoop, [](double) { return 1.0; }},
    };

    const char *kCalleeScript = R"(
        let handled = 0;
        Events.on('benchOther', () => { ++handled; });
        Exports.register('handled', () => handled);
        Exports.register('sum', (a, b) => a + b);
        Exports.register('health', (record) => record.health);
        Exports.register('height', (vector) => vector.y);
        Exports.register('take', (callback) => typeof callback === 'function' ? 1 : 0);
        Exports.register('takeMethod', (target) => typeof target.run === 'function' ? 1 : 0);
    )";

    const char *kThirdScript = R"(
        let handled = 0;
        Events.on('benchThird', () => { ++handled; });
        Exports.register('handled', () => handled);
    )";

    const char *kCallerScript = R"(
        const callee = Imports.get('bench-callee');
        const third = Imports.get('bench-third');
        let handled = 0;
        Events.on('benchSame', () => { ++handled; });
        const a = new Vector3(1, 2, 3);
        const b = new Vector3(0.5, 0.25, 0.125);
        const record = { id: 7, name: 'player7', health: 100 };
        const callback = () => 1;
        const target = { run() { return 1; } };
        globalThis.__bench = {
            handledSame() { return handled; },
            handledOther() { return callee.handled(); },
            handledAlternating() { return callee.handled() + third.handled(); },
            emitSame(n) { for (let i = 0; i < n; ++i) Events.emit('benchSame', i); return n; },
            emitOther(n) { for (let i = 0; i < n; ++i) Events.emit('benchOther', i); return n; },
            emitAlternating(n) { for (let i = 0; i < n; ++i) Events.emit((i & 1) ? 'benchThird' : 'benchOther', i); return n; },
            exportVector(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += callee.height(b); return sum; },
            exportFunction(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += callee.take(callback); return sum; },
            exportMethod(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += callee.takeMethod(target); return sum; },
            exportNumbers(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += callee.sum(i, 2); return sum; },
            exportRecord(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += callee.health(record); return sum; },
            construct(n) { let last; for (let i = 0; i < n; ++i) last = new Vector3(1, 2, 3); return last.x + last.y + last.z; },
            add(n) { a.set(1, 2, 3); for (let i = 0; i < n; ++i) a.add(b); return a.x; },
            readX(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += b.x; return sum; },
            nativeReturning(n) { let last; for (let i = 0; i < n; ++i) last = Bench.position(); return last.y; },
            nativeTaking(n) { let sum = 0; for (let i = 0; i < n; ++i) sum += Bench.height(b); return sum; },
            wrapEntity(n) { let last; for (let i = 0; i < n; ++i) last = Bench.entity(); return last.id === Bench.entityId ? 1 : 0; },
        };
    )";

    Framework::Scripting::Builtins::Vector3 Position() {
        return Framework::Scripting::Builtins::Vector3(1.0f, 2.0f, 3.0f);
    }

    float Height(const Framework::Scripting::Builtins::Vector3 &position) {
        return position.getY();
    }

    uint64_t gEntity = 0;

    v8::Local<v8::Value> WrapEntity(v8::Isolate *isolate) {
        return Framework::Scripting::Builtins::Entity::Wrap<Framework::Scripting::Builtins::Entity>(isolate, gEntity);
    }

    void WriteResource(const std::filesystem::path &root, const std::string &name, const std::string &mafiahub, const char *script) {
        std::filesystem::create_directories(root / name);
        std::ofstream(root / name / "package.json") << "{\"name\":\"" << name << "\",\"version\":\"1.0.0\",\"mafiahub\":{\"server\":\"main.js\"," << mafiahub << "}}";
        std::ofstream(root / name / "main.js") << script;
    }

    // A gate for a process whose only thread is the script thread: nothing ever waits for a safe point, so what
    // is left is what the gate costs a script thread that nobody interrupts.
    class BenchGate final: public Framework::Scripting::ScriptGate {
      public:
        bool OnScriptThread() const override {
            return true;
        }
        void EnterFromOutside() override {}
        void LeaveFromOutside() override {}
        void Post(fu2::unique_function<void()> task) override {
            task();
        }
        void Run(fu2::unique_function<void()> task) override {
            task();
        }
        bool SafePointWanted() const override {
            return false;
        }
        void OnSafePoint() override {}
    };

    // The bindings a server gives every runtime (ServerScriptingModule::RegisterFrameworkBindings), and `Bench`.
    void InstallBindings(Framework::Scripting::Engine *engine, Framework::Scripting::ResourceManager &manager) {
        v8::Isolate *isolate = engine->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine->GetContext();
        v8::Context::Scope contextScope(context);
        v8::Local<v8::Object> global = context->Global();

        Framework::Scripting::SetScriptingCatalog(isolate, "framework-server");
        Framework::Scripting::SetScriptingEnvironment(isolate, /*isClient*/ false);
        Framework::Scripting::RegisterEventMetadata(Framework::Scripting::GetScriptingCatalog(isolate));
        Framework::Scripting::RegisterTimerMetadata(Framework::Scripting::GetScriptingCatalog(isolate), /*isClient*/ false);

        Framework::Scripting::Builtins::RegisterValueTypes(isolate, global);
        manager.GetEvents().Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Messages::Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Imports::Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Exports::Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Console::Register(isolate, context, &manager);
        Framework::Scripting::Builtins::ExecutionEnvironment::Register(isolate, context, global, false, "bench");
        Framework::Scripting::Builtins::Chat::Register(isolate, global);
        Framework::Integrations::Server::Scripting::Builtins::Voice::Register(isolate, global);
        Framework::Integrations::Server::Scripting::Builtins::PendingConnection::Register(isolate);
        Framework::Scripting::Builtins::Entity::GetClass(isolate);
        Framework::Scripting::Builtins::Player::GetClass(isolate);
        Framework::Scripting::Builtins::StateBag::GetClass(isolate);

        v8::Local<v8::Object> bench = v8::Object::New(isolate);
        bench->Set(context, v8::String::NewFromUtf8Literal(isolate, "position"), v8pp::wrap_function(isolate, "position", &Position)).Check();
        bench->Set(context, v8::String::NewFromUtf8Literal(isolate, "height"), v8pp::wrap_function(isolate, "height", &Height)).Check();
        bench->Set(context, v8::String::NewFromUtf8Literal(isolate, "entity"), v8pp::wrap_function(isolate, "entity", &WrapEntity)).Check();
        bench->Set(context, v8::String::NewFromUtf8Literal(isolate, "entityId"), v8::Number::New(isolate, static_cast<double>(gEntity))).Check();
        global->Set(context, v8::String::NewFromUtf8Literal(isolate, "Bench"), bench).Check();
    }

    // Instructions the process has run so far, or 0 where the system does not say.
    uint64_t Instructions() {
#ifdef __APPLE__
        rusage_info_v4 usage {};
        if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>(&usage)) == 0) {
            return usage.ri_instructions;
        }
#endif
        return 0;
    }

    void Print(const char *name, double value, const char *unit, double instructions = 0) {
        if (instructions > 0) {
            std::printf("%-44s %10.2f %s %12.0f instructions\n", name, value, unit, instructions);
        }
        else {
            std::printf("%-44s %10.2f %s\n", name, value, unit);
        }
        std::fflush(stdout);
    }

    // Time the setup callback took since it was last read, in milliseconds.
    double gSetupMs = 0;

    // A round is kRuntimePairs pairs; each column is its best round's mean. Create waits for the spare runtime
    // the engine prepares on another thread, which here is still being made when the next is asked for.
    void MeasureRuntime(Framework::Scripting::NodeEngine &engine) {
        double bestCreate  = std::numeric_limits<double>::max();
        double bestSetup   = std::numeric_limits<double>::max();
        double bestDestroy = std::numeric_limits<double>::max();
        for (int round = 0; round < kWarmupRounds + kTimedRounds; ++round) {
            double create  = 0;
            double destroy = 0;
            gSetupMs       = 0;
            for (int i = 0; i < kRuntimePairs; ++i) {
                const auto start = Clock::now();
                if (!engine.CreateResourceRuntime("bench-spare")) {
                    std::fprintf(stderr, "runtime create failed: %s\n", engine.GetLastError().c_str());
                    throw Failed {};
                }
                const auto created = Clock::now();
                engine.DestroyResourceRuntime("bench-spare");
                create  += std::chrono::duration<double, std::milli>(created - start).count();
                destroy += std::chrono::duration<double, std::milli>(Clock::now() - created).count();
            }
            if (round >= kWarmupRounds) {
                bestCreate  = std::min(bestCreate, create);
                bestSetup   = std::min(bestSetup, gSetupMs);
                bestDestroy = std::min(bestDestroy, destroy);
            }
        }
        Print("runtime create", bestCreate / kRuntimePairs, "ms");
        Print("  of which the bindings (setup callback)", bestSetup / kRuntimePairs, "ms");
        Print("runtime destroy", bestDestroy / kRuntimePairs, "ms");
    }

    // Calls one of the caller's `__bench` functions; the caller's scopes are open.
    double CallBench(v8::Isolate *isolate, v8::Local<v8::Context> context, const Row &row, const char *function, int argument, double *elapsedNs = nullptr, uint64_t *instructions = nullptr) {
        v8::TryCatch tryCatch(isolate);
        v8::Local<v8::Value> table;
        v8::Local<v8::Value> member;
        if (!context->Global()->Get(context, v8::String::NewFromUtf8Literal(isolate, "__bench")).ToLocal(&table) || !table->IsObject() || !table.As<v8::Object>()->Get(context, v8::String::NewFromUtf8(isolate, function).ToLocalChecked()).ToLocal(&member) || !member->IsFunction()) {
            std::fprintf(stderr, "%s: the caller's script left no __bench.%s\n", row.name, function);
            throw Failed {};
        }
        v8::Local<v8::Object> bench  = table.As<v8::Object>();
        v8::Local<v8::Function> call = member.As<v8::Function>();
        v8::Local<v8::Value> value   = v8::Integer::New(isolate, argument);

        const uint64_t ranBefore          = instructions != nullptr ? Instructions() : 0;
        const auto start                  = Clock::now();
        v8::MaybeLocal<v8::Value> outcome = call->Call(context, bench, 1, &value);
        const auto end                    = Clock::now();
        if (instructions != nullptr) {
            *instructions = Instructions() - ranBefore;
        }
        v8::Local<v8::Value> result;
        if (!outcome.ToLocal(&result)) {
            v8::String::Utf8Value message(isolate, tryCatch.Exception());
            std::fprintf(stderr, "%s: %s threw: %s\n", row.name, function, *message ? *message : "?");
            throw Failed {};
        }
        if (elapsedNs != nullptr) {
            *elapsedNs = std::chrono::duration<double, std::nano>(end - start).count();
        }
        return result->NumberValue(context).FromMaybe(std::numeric_limits<double>::quiet_NaN());
    }

    // One round of a row: the caller's loop, entered the way the engine enters a resource. Nanoseconds.
    double RunRound(Framework::Scripting::NodeEngine &engine, const Row &row, uint64_t &instructions) {
        v8::Isolate *isolate = engine.GetResourceRuntime(kCaller)->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine.GetContext();
        v8::Context::Scope contextScope(context);

        // The counter is read around the timed call, not inside it.
        const double before = row.counter != nullptr ? CallBench(isolate, context, row, row.counter, 0) : 0;
        double elapsed      = 0;
        const double result = CallBench(isolate, context, row, row.function, row.iterations, &elapsed, &instructions);
        const double after  = row.counter != nullptr ? CallBench(isolate, context, row, row.counter, 0) : row.iterations;

        const double expected = row.expected(row.iterations);
        if (result != expected) {
            std::fprintf(stderr, "%s: returned %.17g, expected %.17g\n", row.name, result, expected);
            throw Failed {};
        }
        if (after - before != row.iterations) {
            std::fprintf(stderr, "%s: %.17g handlers ran, expected %d\n", row.name, after - before, row.iterations);
            throw Failed {};
        }
        return elapsed;
    }

    void Measure(Framework::Scripting::NodeEngine &engine, const Row &row, const char *suffix = "") {
        double best              = std::numeric_limits<double>::max();
        uint64_t fewest          = std::numeric_limits<uint64_t>::max();
        for (int round = 0; round < kWarmupRounds + kTimedRounds; ++round) {
            uint64_t instructions = 0;
            const double elapsed  = RunRound(engine, row, instructions);
            if (round >= kWarmupRounds) {
                best   = std::min(best, elapsed);
                fewest = std::min(fewest, instructions);
            }
            // Outside the timing, as between two server ticks: what the round left queued runs here.
            engine.Tick();
        }
        Print((std::string(row.name) + suffix).c_str(), best / row.iterations, "ns", static_cast<double>(fewest) / row.iterations);
    }

    // The server of the `overrun` mode: its tick is a busy wait, and its scripts report to it.
    struct OverrunServer final: Framework::Integrations::Server::Instance {
        std::chrono::microseconds tickWork {0};
        // The entity changed every tick, once a client is in.
        std::atomic<uint64_t> laden {0};
        std::atomic<bool> clientReady {false};
        int32_t port = 0;
        // When each resource's timer ran, and how many of them got past their awaits. Written by the script
        // thread, read once it is gone.
        std::mutex mutex;
        std::vector<std::vector<Clock::time_point>> timers;
        uint64_t awaited = 0;
        // Tick starts, and what each tick waited for the world.
        std::vector<Clock::time_point> ticks;
        std::vector<double> waitedMs;
        double scriptsWaitedMs = 0;

        void PostUpdate() override {
            const auto start = Clock::now();
            ticks.push_back(start);
            // The tick before this one: the breakdown is stored when a tick ends.
            waitedMs.push_back(GetLastTickBreakdown().scriptsMs);
            scriptsWaitedMs = std::max(scriptsWaitedMs, GetLastTickBreakdown().scriptsWaitedMs);
            while (Clock::now() - start < tickWork) {}
            if (const uint64_t id = laden.load()) {
                if (auto prop = GetNetworkingEngine()->GetNetworkServer()->GetReplicationManager()->GetWorld().Write<ScriptingBench::LadenProp>(id)) {
                    prop.Modify<ScriptingBench::Laden>([](ScriptingBench::Laden &value) {
                        ++value.value;
                    });
                }
            }
        }

        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &data, Framework::Networking::Replication::World &world) override {
            auto *replication = GetNetworkingEngine()->GetNetworkServer()->GetReplicationManager();
            const auto prop   = world.Create<ScriptingBench::LadenProp>();
            replication->SetViewer(data.guid, prop.Id());
            laden = prop.Id();
        }

        void OnPlayerReady(MafiaNet::PeerGuid, Framework::Networking::Replication::World &) override {
            clientReady = true;
        }

        void ModuleRegister(Framework::Scripting::Engine *engine) override {
            v8::Isolate *isolate = engine->GetIsolate();
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = isolate->GetCurrentContext();
            if (context.IsEmpty()) {
                return;
            }
            v8::Local<v8::External> self = v8::External::New(isolate, this);
            v8::Local<v8::Function> timer = v8::Function::New(
                                                context,
                                                [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                                                    auto *server       = static_cast<OverrunServer *>(info.Data().As<v8::External>()->Value());
                                                    const size_t index = info[0]->Uint32Value(info.GetIsolate()->GetCurrentContext()).FromMaybe(0);
                                                    std::lock_guard lock(server->mutex);
                                                    if (index < server->timers.size()) {
                                                        server->timers[index].push_back(Clock::now());
                                                    }
                                                },
                                                self)
                                                .ToLocalChecked();
            v8::Local<v8::Function> done = v8::Function::New(
                                               context,
                                               [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                                                   auto *server = static_cast<OverrunServer *>(info.Data().As<v8::External>()->Value());
                                                   std::lock_guard lock(server->mutex);
                                                   ++server->awaited;
                                               },
                                               self)
                                               .ToLocalChecked();
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "benchTimer"), timer).Check();
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "benchAwaited"), done).Check();
            // The id of the entity the tick changes, 0 until a client is in; and the builtin a script reaches it with.
            v8::Local<v8::Function> entity = v8::Function::New(
                                                 context,
                                                 [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                                                     auto *server = static_cast<OverrunServer *>(info.Data().As<v8::External>()->Value());
                                                     info.GetReturnValue().Set(static_cast<double>(server->laden.load()));
                                                 },
                                                 self)
                                                 .ToLocalChecked();
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "benchEntityId"), entity).Check();
            Framework::Scripting::Builtins::Entity::Register(isolate, context->Global());
        }
    };

    // Processor time the process has used so far, every thread's, in milliseconds; 0 where it is not read.
    double ProcessCpuMs() {
#ifndef _WIN32
        rusage usage {};
        if (getrusage(RUSAGE_SELF, &usage) == 0) {
            return (static_cast<double>(usage.ru_utime.tv_sec) + static_cast<double>(usage.ru_stime.tv_sec)) * 1000.0 + (static_cast<double>(usage.ru_utime.tv_usec) + static_cast<double>(usage.ru_stime.tv_usec)) / 1000.0;
        }
#endif
        return 0;
    }

    // Writes the resources and starts the server on them. False, with the reason printed, when it did not start.
    // A framework client as far as the network goes: joins, and says its world is in.
    struct LoopbackClient final {
        Framework::Networking::NetworkClient net {"127.0.0.1"};
        MafiaNet::RakNetGUID server = MafiaNet::UNASSIGNED_RAKNET_GUID;
        bool joined                 = false;
        bool readySignalled         = false;

        bool Connect(int32_t port) {
            net.SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
            net.SetOnPlayerConnectedCallback([this](MafiaNet::Packet *packet) {
                server = packet->guid;
            });
            net.RegisterRPC<Framework::Networking::RPC::ServerSpawnReady>([](const Framework::Networking::RPC::ServerSpawnReady &, MafiaNet::Packet *) {});
            net.RegisterRPC<Framework::Networking::RPC::ServerResources>([this](const Framework::Networking::RPC::ServerResources &, MafiaNet::Packet *packet) {
                Framework::Networking::RPC::ClientJoin join;
                net.SendRPC(join, packet->guid);
                joined = true;
            });
            Framework::Networking::RPC::ClientIdentity identity;
            identity.buildToken = net.GetBuildToken();
            identity.name       = "bench";
            Framework::Utils::Crypto::SigningSeed seed {};
            seed.fill(7);
            const auto key = Framework::Networking::AccountKey::FromSeed(seed);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            if (!key || !key->Sign(identity, static_cast<uint64_t>(now))) {
                return false;
            }
            return static_cast<bool>(net.Connect("127.0.0.1", port, "", identity.Encode()));
        }

        void Update() {
            net.Update();
            if (joined && !readySignalled && net.IsInitialReplicationDownloadComplete()) {
                readySignalled = true;
                Framework::Networking::RPC::ClientSpawnReady spawnReady;
                net.SendRPC(spawnReady, server);
            }
        }
    };

    bool StartOverrunServer(OverrunServer &server, const std::filesystem::path &root, int resources, int intervalMs = 10, bool touchEntity = false) {
        Framework::Networking::Replication::EntityRegistry::Get().Register<ScriptingBench::LadenProp>();
        std::filesystem::remove_all(root);
        for (int i = 0; i < resources; ++i) {
            const std::string name = "overrun-" + std::to_string(i);
            // With touchEntity, each timer reads and writes the tick's entity as a game mode would.
            const std::string touch  = touchEntity ? "const id = benchEntityId(); if (id) { const entity = new Entity(id); entity.position = entity.position; } " : "";
            const std::string script = "setInterval(async () => { " + touch + "benchTimer(" + std::to_string(i) + "); await Promise.resolve(); await new Promise((resolve) => setImmediate(resolve)); benchAwaited(); }, " + std::to_string(intervalMs) + ");";
            WriteResource(root / "resources", name, "\"exports\":[]", script.c_str());
        }

        static char arg0[]  = "bench";
        static char *argv[] = {arg0, nullptr};
        Framework::Integrations::Server::InstanceOptions opts;
        opts.modSlug            = "scripting_bench";
        opts.modName            = "Scripting bench";
        opts.modVersion         = "1.0.0";
        opts.gameName           = "bench";
        opts.gameVersion        = "1";
        opts.bindHost           = "127.0.0.1";
        opts.bindPort           = TestNetwork::FreePort();
        opts.maxPlayers         = 8;
        opts.bindPublicServer   = false;
        opts.enableSignals      = false;
        opts.verifyBuildToken   = false;
        opts.modConfigFile      = (root / "server.json").string();
        opts.resourcesPath      = (root / "resources").string();
        opts.replicationThreads = 0;
        opts.backgroundThreads  = 1;
        opts.slowScriptWarnMs   = 0;
        opts.argc               = 1;
        opts.argv               = argv;

        server.port = opts.bindPort;
        server.timers.resize(static_cast<size_t>(resources));
        if (auto result = server.Init(opts); !result) {
            std::fprintf(stderr, "server init failed: %s\n", result.GetError().message.c_str());
            server.Shutdown();
            std::filesystem::remove_all(root);
            return false;
        }
        return true;
    }

    int RunOverrun(double tickWorkMs, double seconds, int resources, bool inSend = false, bool touchEntity = false) {
        const std::filesystem::path root = std::filesystem::path(FW_SCRIPTING_BENCH_RESOURCES).parent_path() / "scripting_bench_overrun";
        OverrunServer server;
        if (!StartOverrunServer(server, root, resources, 10, touchEntity)) {
            return 1;
        }
        // The resources start and settle beside ticks that keep their interval; then the measured ones.
        const auto tickFor = [&](double duration) {
            const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(duration));
            while (Clock::now() < deadline) {
                server.Update();
            }
        };
        tickFor(0.5);
        // The client runs on a thread of its own, as on another machine.
        LoopbackClient client;
        std::atomic<bool> clientStop {false};
        std::thread clientThread;
        if (inSend) {
            if (!client.Connect(server.port)) {
                std::fprintf(stderr, "client could not connect\n");
                return 1;
            }
            clientThread = std::thread([&] {
                while (!clientStop) {
                    client.Update();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            });
            const auto deadline = Clock::now() + std::chrono::seconds(10);
            while (!server.clientReady && Clock::now() < deadline) {
                server.Update();
            }
            if (!server.clientReady) {
                std::fprintf(stderr, "client did not join (connected %d, joined %d, world in %d)\n", client.server != MafiaNet::UNASSIGNED_RAKNET_GUID, client.joined, client.readySignalled);
                clientStop = true;
                clientThread.join();
                server.Shutdown();
                return 1;
            }
            ScriptingBench::gEncodeWorkUs = static_cast<int64_t>(tickWorkMs * 1000.0);
        }
        else {
            server.tickWork = std::chrono::microseconds(static_cast<int64_t>(tickWorkMs * 1000.0));
        }
        tickFor(0.25);
        {
            std::lock_guard lock(server.mutex);
            for (auto &times : server.timers) {
                times.clear();
            }
            server.awaited = 0;
        }
        server.ticks.clear();
        server.waitedMs.clear();
        server.scriptsWaitedMs = 0;
        const auto start       = Clock::now();
        tickFor(seconds);
        const auto end = Clock::now();
        ScriptingBench::gEncodeWorkUs  = 0;
        if (clientThread.joinable()) {
            clientStop = true;
            clientThread.join();
            (void)client.net.Disconnect();
        }
        server.Shutdown();
        std::filesystem::remove_all(root);

        // The worst-served resource is the one that tells: timers a second, and the longest it went without one,
        // the stretches before its first and after its last included.
        const double measured = std::chrono::duration<double>(end - start).count();
        double fewest         = std::numeric_limits<double>::max();
        double total          = 0;
        double worstGapMs     = 0;
        for (const auto &times : server.timers) {
            fewest       = std::min(fewest, static_cast<double>(times.size()) / measured);
            total       += static_cast<double>(times.size()) / measured;
            auto last    = start;
            for (const auto at : times) {
                if (at < start || at > end) {
                    continue;
                }
                worstGapMs = std::max(worstGapMs, std::chrono::duration<double, std::milli>(at - last).count());
                last       = at;
            }
            worstGapMs = std::max(worstGapMs, std::chrono::duration<double, std::milli>(end - last).count());
        }
        double waitMean = 0;
        double waitMax  = 0;
        for (const double waited : server.waitedMs) {
            waitMean += waited;
            waitMax   = std::max(waitMax, waited);
        }
        waitMean                = server.waitedMs.empty() ? 0 : waitMean / static_cast<double>(server.waitedMs.size());
        const double tickPeriod = server.ticks.size() > 1 ? std::chrono::duration<double, std::milli>(server.ticks.back() - server.ticks.front()).count() / static_cast<double>(server.ticks.size() - 1) : 0;
        std::printf("%s %.1f ms, %d resource(s)%s, %.0f s\n", inSend ? "send work" : "tick work", tickWorkMs, resources, touchEntity ? " whose timers read and write an entity" : "", measured);
        Print("  timers run, all resources", total, "/s");
        Print("  timers run, worst-served resource", fewest, "/s");
        Print("  awaits completed", static_cast<double>(server.awaited) / measured, "/s");
        Print("  longest a resource went without a timer", worstGapMs, "ms");
        Print("  tick period", tickPeriod, "ms");
        Print("  tick's wait for the world, mean", waitMean, "ms");
        Print("  tick's wait for the world, longest", waitMax, "ms");
        Print("  scripts' wait for the world, longest", server.scriptsWaitedMs, "ms");
        return 0;
    }

    // With `busy`, a resource has a 1 ms timer and tasks are posted without a pause: what a stream of posts
    // leaves the resource's loop.
    int RunPost(double seconds, bool busy = false) {
        const std::filesystem::path root = std::filesystem::path(FW_SCRIPTING_BENCH_RESOURCES).parent_path() / "scripting_bench_post";
        OverrunServer server;
        if (!StartOverrunServer(server, root, busy ? 1 : 0, 1)) {
            return 1;
        }
        std::atomic<bool> stop {false};
        std::thread ticking([&] {
            while (!stop) {
                server.Update();
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        // Nothing posted, no resource running: what the server's threads use just to be there.
        const double cpuBefore = ProcessCpuMs();
        const auto idleStart   = Clock::now();
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
        const double idleCpu = (ProcessCpuMs() - cpuBefore) / std::chrono::duration<double>(Clock::now() - idleStart).count();

        // One task every 5 ms or so, never in step with the tick or with anything the script thread waits on.
        std::mutex mutex;
        std::vector<double> waitedMs;
        std::mt19937 random(12345);
        const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
        size_t posted       = 0;
        if (busy) {
            std::lock_guard lock(server.mutex);
            server.timers[0].clear();
        }
        const auto postStart = Clock::now();
        while (Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::microseconds(busy ? 100 : 3000 + random() % 4000));
            ++posted;
            server.PostToScripts([&mutex, &waitedMs, busy, at = Clock::now()] {
                const double waited = std::chrono::duration<double, std::milli>(Clock::now() - at).count();
                // Long enough that the next task is posted while this one runs, most of the time.
                while (busy && Clock::now() - at < std::chrono::duration<double, std::milli>(waited + 0.12)) {}
                std::lock_guard lock(mutex);
                waitedMs.push_back(waited);
            });
        }
        const double postedFor = std::chrono::duration<double>(Clock::now() - postStart).count();
        size_t timersRun       = 0;
        if (busy) {
            std::lock_guard lock(server.mutex);
            timersRun = server.timers[0].size();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        stop = true;
        ticking.join();
        server.Shutdown();
        std::filesystem::remove_all(root);

        std::lock_guard lock(mutex);
        if (waitedMs.empty()) {
            std::fprintf(stderr, "no posted task ran\n");
            return 1;
        }
        std::sort(waitedMs.begin(), waitedMs.end());
        double sum = 0;
        for (const double waited : waitedMs) {
            sum += waited;
        }
        std::printf("%zu of %zu posted tasks ran\n", waitedMs.size(), posted);
        Print("  posted task waited, mean", sum / static_cast<double>(waitedMs.size()), "ms");
        Print("  posted task waited, median", waitedMs[waitedMs.size() / 2], "ms");
        Print("  posted task waited, 99th percentile", waitedMs[waitedMs.size() * 99 / 100], "ms");
        Print("  posted task waited, longest", waitedMs.back(), "ms");
        Print("  processor time of an idle server", idleCpu, "ms/s");
        if (busy) {
            Print("  tasks posted", static_cast<double>(posted) / postedFor, "/s");
            Print("  1 ms timer run while they were", static_cast<double>(timersRun) / postedFor, "/s");
        }
        return 0;
    }
} // namespace

int main(int argc, char **argv) {
    Framework::Logging::GetInstance()->PauseLogging(true);

    if (argc > 1 && std::string(argv[1]) == "post") {
        return RunPost(argc > 2 ? std::atof(argv[2]) : 10.0, argc > 3 && std::string(argv[3]) == "busy");
    }
    if (argc > 1 && (std::string(argv[1]) == "overrun" || std::string(argv[1]) == "send")) {
        return RunOverrun(argc > 2 ? std::atof(argv[2]) : 20.0, argc > 3 ? std::atof(argv[3]) : 10.0, argc > 4 ? std::max(1, std::atoi(argv[4])) : 1, std::string(argv[1]) == "send", argc > 5 && std::string(argv[5]) == "entity");
    }

    // In the build tree, wherever the bench is started from and however it was found.
    const std::filesystem::path resources = FW_SCRIPTING_BENCH_RESOURCES;
    std::filesystem::remove_all(resources);
    WriteResource(resources, kCallee, "\"exports\":[\"handled\",\"sum\",\"health\",\"height\",\"take\",\"takeMethod\"]", kCalleeScript);
    WriteResource(resources, kThird, "\"exports\":[\"handled\"]", kThirdScript);
    WriteResource(resources, kCaller, "\"resourceDependencies\":[{\"name\":\"bench-callee\"},{\"name\":\"bench-third\"}]", kCallerScript);

    Framework::Scripting::NodeEngine engine;
    if (engine.Init() != Framework::Scripting::ScriptingError::SCRIPTING_NONE) {
        std::fprintf(stderr, "engine init failed: %s\n", engine.GetLastError().c_str());
        std::filesystem::remove_all(resources);
        return 1;
    }
    Framework::Scripting::Builtins::RegisterTransferTypes();
    bool failed = false;
    {
        TestWorld::Server world;
        Framework::CoreModules::SetReplication(world.manager);
        gEntity = world.Make();

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = resources.generic_string();
        Framework::Scripting::ResourceManager manager(&engine, config);
        InstallBindings(&engine, manager);
        engine.SetRuntimeSetupCallback([&manager](Framework::Scripting::Engine *target) {
            const auto start = Clock::now();
            InstallBindings(target, manager);
            gSetupMs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        });

        manager.DiscoverResources();
        // As ScriptThread::Start installs it: once installed, the gate is told of every call into script.
        BenchGate gate;
        try {
            if (!manager.StartResource(kCaller)) {
                std::fprintf(stderr, "the bench resources did not start\n");
                throw Failed {};
            }

            MeasureRuntime(engine);
            for (const Row &row : kRows) {
                Measure(engine, row);
            }

            Framework::Scripting::ScriptGate::Install(&gate);
            for (const Row &row : kRows) {
                if (row.gated) {
                    Measure(engine, row, ", gate");
                }
            }
        }
        catch (const Failed &) {
            failed = true;
        }
        Framework::Scripting::ScriptGate::Install(nullptr);
        manager.StopAll();
        Framework::CoreModules::SetReplication(nullptr);
    }
    engine.Shutdown();
    std::filesystem::remove_all(resources);
    return failed ? 1 : 0;
}
