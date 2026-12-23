/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "scripting/node_engine.h"
#include "scripting/node_runtime.h"
#include "scripting/node_setup.h"

#include "node_test_helpers.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace Framework::Scripting {
    // The script a runtime that does not own the process state starts with when it comes from the snapshot
    // (node_runtime.cpp). Declared here: no header offers it.
    std::string_view NoProcessStateSwitch();
} // namespace Framework::Scripting

namespace NodeRuntimeTest {
    // Whether environments start from Node's built-in snapshot: everywhere but on Windows, where libnode.dll does
    // not export it. Asked out here: a directive inside MODULE's argument is undefined behaviour, and MSVC rejects
    // it.
    static bool StartsFromSnapshot() {
#ifdef _WIN32
        return false;
#else
        return true;
#endif
    }

    // What the taker of the stopped-spare test shares with the test, which may give up on it.
    struct StoppedSpareTake {
        std::atomic<bool> asked {false};
        std::unique_ptr<node::CommonEnvironmentSetup> setup;
        std::promise<void> done;
        std::promise<void> stopped;
    };

    // Ticks the runtime until `condition` holds or `timeoutMs` passes.
    template <typename Condition>
    static bool TickUntil(Framework::Scripting::NodeRuntime &runtime, Condition &&condition, int timeoutMs = 5000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            runtime.Tick();
            if (condition()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    static std::uintmax_t FileSize(const std::filesystem::path &path) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        return ec ? 0 : size;
    }

    // Enters the runtime passed as data from inside another runtime's call and evaluates its first argument there.
    static void EvalInOther(const v8::FunctionCallbackInfo<v8::Value> &info) {
        auto *other = static_cast<Framework::Scripting::NodeRuntime *>(info.Data().As<v8::External>()->Value());
        v8::String::Utf8Value source(info.GetIsolate(), info[0]);
        const std::string result = NodeTest::Eval(*other, *source);
        info.GetReturnValue().Set(v8::String::NewFromUtf8(info.GetIsolate(), result.c_str()).ToLocalChecked());
    }

    // Calls a global function straight through V8, with no callback scope, as a call past the framework's entries does.
    static std::string CallGlobal(Framework::Scripting::NodeRuntime &runtime, const char *name) {
        v8::Isolate *isolate = runtime.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = runtime.GetContext();
        v8::Context::Scope contextScope(context);

        v8::Local<v8::Value> fn = context->Global()->Get(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked()).ToLocalChecked();
        v8::Local<v8::Value> result;
        if (!fn->IsFunction() || !fn.As<v8::Function>()->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocal(&result)) {
            return "<failed>";
        }
        v8::String::Utf8Value text(isolate, result);
        return *text ? *text : "";
    }

    // Runs `source` in the engine's own runtime and returns the result as a string, or "<threw> " and the exception.
    static std::string EvalInEngine(Framework::Scripting::NodeEngine &engine, const std::string &source) {
        v8::Isolate *isolate = engine.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine.GetContext();
        v8::Context::Scope contextScope(context);
        v8::TryCatch tryCatch(isolate);

        v8::Local<v8::Script> script;
        v8::Local<v8::Value> result;
        if (!v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, source.c_str()).ToLocalChecked()).ToLocal(&script) || !script->Run(context).ToLocal(&result)) {
            v8::String::Utf8Value text(isolate, tryCatch.Exception());
            return std::string("<threw> ") + (*text ? *text : "");
        }
        v8::String::Utf8Value text(isolate, result);
        return *text ? *text : "";
    }
} // namespace NodeRuntimeTest

MODULE(node_runtime, {
    IT("sizes libuv's thread pool from the machine's threads, between 8 and 64", {
        EQUALS(Framework::Scripting::NodeEngine::IoThreadsFor(0), 8);
        EQUALS(Framework::Scripting::NodeEngine::IoThreadsFor(2), 8);
        EQUALS(Framework::Scripting::NodeEngine::IoThreadsFor(8), 16);
        EQUALS(Framework::Scripting::NodeEngine::IoThreadsFor(18), 36);
        EQUALS(Framework::Scripting::NodeEngine::IoThreadsFor(64), 64);
    });

    IT("starts its environments from Node's built-in snapshot, off Windows", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        EQUALS(engine.GetSetupSource().UsesSnapshot(), NodeRuntimeTest::StartsFromSnapshot());

        engine.Shutdown();
    });

    IT("gives a runtime from the setup source a working Node", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto runtime = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);

        STREQUALS(NodeTest::Eval(*runtime, "require('node:os').platform().length > 0").c_str(), "true");
        STREQUALS(NodeTest::Eval(*runtime, "typeof process.version").c_str(), "string");

        NodeTest::Eval(*runtime, "globalThis.fired = false; setTimeout(() => { globalThis.fired = true; }, 5);");
        STREQUALS(NodeTest::Eval(*runtime, "String(globalThis.fired)").c_str(), "false");
        EQUALS(NodeRuntimeTest::TickUntil(*runtime, [&] { return NodeTest::Eval(*runtime, "String(globalThis.fired)") == "true"; }), true);

        runtime.reset();
        engine.Shutdown();
    });

    IT("gives the second resource the environment made ahead, and it works on the thread that took it", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto first = engine.CreateRuntime(error);
        NEQUALS(first.get(), nullptr);
        // The count is the process's, as the source is: only what the second creation adds is this engine's.
        const size_t takenBefore = engine.GetSetupSource().SparesTaken();
        auto runtime             = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);
        EQUALS(engine.GetSetupSource().SparesTaken() - takenBefore >= 1u, true);

        NodeTest::Eval(*runtime, "globalThis.fired = false; setTimeout(() => { globalThis.fired = true; }, 5);");
        EQUALS(NodeRuntimeTest::TickUntil(*runtime, [&] { return NodeTest::Eval(*runtime, "String(globalThis.fired)") == "true"; }), true);

        // A file read goes through the loop's thread pool and comes back on the loop the taker runs. Named from the
        // working directory, so nothing of the checkout.s path is spliced into the script.
        const auto original = std::filesystem::current_path();
        const auto file     = (std::filesystem::is_directory(original / "build") ? original / "build" : original) / "fw_node_runtime_spare_read.txt";
        {
            std::ofstream out(file);
            out << "made ahead";
        }
        NodeTest::Eval(*runtime, "globalThis.read = '';"
                                        "(async () => { globalThis.read = await require('node:fs').promises.readFile('" + file.lexically_relative(original).generic_string() + "', 'utf8'); })()"
                                        ".catch((e) => { globalThis.read = 'failed: ' + e.message; });");
        EQUALS(NodeRuntimeTest::TickUntil(*runtime, [&] { return !NodeTest::Eval(*runtime, "globalThis.read").empty(); }), true);
        STREQUALS(NodeTest::Eval(*runtime, "globalThis.read").c_str(), "made ahead");
        std::filesystem::remove(file);

        // The stack limit is this thread's, not that of the thread the environment was made on.
        STREQUALS(NodeTest::Eval(*runtime, "try { (function f(){ f(); })(); 'returned' } catch (e) { e.name }").c_str(), "RangeError");
        STREQUALS(NodeTest::Eval(*runtime, "1 + 1").c_str(), "2");

        // And its heap is collected on this thread.
        NodeTest::Eval(*runtime, "globalThis.kept = Array.from({length: 1000}, (_, i) => ({i})); for (let i = 0; i < 1e5; ++i) { ({i}); }");
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            const v8::Locker locker(isolate);
            const v8::Isolate::Scope isolateScope(isolate);
            isolate->LowMemoryNotification();
        }
        STREQUALS(NodeTest::Eval(*runtime, "String(globalThis.kept[999].i)").c_str(), "999");

        runtime.reset();
        first.reset();
        engine.Shutdown();
    });

    IT("gives a working runtime to every one of twenty creations in a row", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        const size_t takenBefore = engine.GetSetupSource().SparesTaken();

        // Each creation finds the thread making the next environment, or about to.
        int working = 0;
        for (int i = 0; i < 20; ++i) {
            std::string error;
            auto runtime = engine.CreateRuntime(error);
            if (runtime && NodeTest::Eval(*runtime, "require('node:path').basename('/a/b')") == "b") {
                ++working;
            }
        }
        EQUALS(working, 20);
        EQUALS(engine.GetSetupSource().SparesTaken() - takenBefore, 19u);

        engine.Shutdown();
    });

    IT("shuts down while the next environment is being made, and makes one ahead again afterwards", {
        size_t takenBefore = 0;
        {
            Framework::Scripting::NodeEngine engine({});
            EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
            takenBefore = engine.GetSetupSource().SparesTaken();

            std::string error;
            auto runtime = engine.CreateRuntime(error);
            NEQUALS(runtime.get(), nullptr);
            runtime.reset();
            // The thread was asked for the next one a moment ago.
        }

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        std::string error;
        auto first  = engine.CreateRuntime(error);
        auto second = engine.CreateRuntime(error);
        NEQUALS(first.get(), nullptr);
        NEQUALS(second.get(), nullptr);
        // The first engine's untaken one went with it.
        EQUALS(engine.GetSetupSource().SparesTaken() - takenBefore, 1u);
        STREQUALS(NodeTest::Eval(*second, "typeof process.version").c_str(), "string");

        first.reset();
        second.reset();
        engine.Shutdown();
    });

    IT("gives an environment to a thread that waits for the spare while the spare is stopped", {
        auto engine = std::make_unique<Framework::Scripting::NodeEngine>(Framework::Scripting::NodeEngineOptions {});
        EQUALS(engine->Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::NodeSetupSource &source = engine->GetSetupSource();
        const auto flags                              = static_cast<node::EnvironmentFlags::Flags>(node::EnvironmentFlags::kNoCreateInspector | node::EnvironmentFlags::kTrackUnmanagedFds);

        // The stop lands just after the thread was asked for a spare, which it may not have begun: the other thread's
        // Take, waiting for that spare, must come back whichever of the two the thread saw first.
        int given    = 0;
        bool stalled = false;
        for (int i = 0; i < 200 && !stalled; ++i) {
            source.KeepSpare(flags);
            auto take = std::make_shared<NodeRuntimeTest::StoppedSpareTake>();
            std::thread taker([take, &source, flags] {
                while (!take->asked.load(std::memory_order_acquire)) {
                }
                std::string takerError;
                take->setup = source.Take(flags, takerError);
                take->done.set_value();
            });
            std::string error;
            auto first = source.Take(flags, error);
            take->asked.store(true, std::memory_order_release);
            // Long enough, in some rounds, for the other thread to be waiting and the spare's not to have started.
            for (int spin = 0; spin < (i % 50) * 40; ++spin) {
                take->asked.load(std::memory_order_acquire);
            }
            // On a thread of its own: a stop that never comes back would otherwise hold the run for good.
            std::thread stopper([take, &source] {
                source.StopSpare();
                take->stopped.set_value();
            });
            const bool stopped = take->stopped.get_future().wait_for(std::chrono::seconds(60)) == std::future_status::ready;
            if (!stopped || take->done.get_future().wait_for(std::chrono::seconds(60)) != std::future_status::ready) {
                // A stop or a Take that never comes back: the threads are left to it rather than the run to a join
                // without end.
                stopper.detach();
                taker.detach();
                stalled = true;
                continue;
            }
            stopper.join();
            taker.join();
            if (first && take->setup) {
                ++given;
            }
        }
        if (stalled) {
            // Shutting the engine down would stop the spare again, with that thread still inside the source.
            engine.release();
        }
        EQUALS(stalled, false);
        EQUALS(given, 200);

        engine->Shutdown();
    });

    IT("refuses with Node's code where Node's errors no longer carry kIsNodeError, and says so", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto runtime = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);

        // The switch as a later Node would see it, whose symbol has another name.
        std::string script(Framework::Scripting::NoProcessStateSwitch());
        const std::string symbol = "'kIsNodeError'";
        const size_t at          = script.find(symbol);
        NEQUALS(at, std::string::npos);
        script.replace(at, symbol.size(), "'kNoSuchSymbol'");

        NodeTest::Eval(*runtime, "globalThis.missing = 0; process._frameworkNodeErrorSymbolMissing = () => { ++globalThis.missing; };");
        NodeTest::Eval(*runtime, script);
        STREQUALS(NodeTest::Eval(*runtime, "String(globalThis.missing) + ',' + typeof process._frameworkNodeErrorSymbolMissing").c_str(), "1,undefined");
        STREQUALS(NodeTest::Eval(*runtime, "try { process.chdir('/'); 'changed' } catch (e) { [e.name, e.code, e.message, 'undefined' in e].join('|') }").c_str(), "TypeError|ERR_WORKER_UNSUPPORTED_OPERATION|process.chdir() is not supported in workers|false");
        STREQUALS(NodeTest::Eval(*runtime, "try { process.umask(0); 'set' } catch (e) { e.code }").c_str(), "ERR_WORKER_UNSUPPORTED_OPERATION");

        runtime.reset();
        engine.Shutdown();
    });

    IT("gives every runtime its own globals", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto first  = engine.CreateRuntime(error);
        auto second = engine.CreateRuntime(error);
        NEQUALS(first.get(), nullptr);
        NEQUALS(second.get(), nullptr);
        NEQUALS(first->GetIsolate(), second->GetIsolate());

        STREQUALS(NodeTest::Eval(*first, "globalThis.owner = 'first'; owner").c_str(), "first");
        STREQUALS(NodeTest::Eval(*second, "typeof globalThis.owner").c_str(), "undefined");
        STREQUALS(NodeTest::Eval(*second, "typeof require('node:worker_threads').Worker").c_str(), "function");

        first.reset();
        second.reset();
        engine.Shutdown();
    });

    IT("leaves process state to the engine's own environment", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto runtime = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);

        STREQUALS(NodeTest::Eval(*runtime, "try { process.chdir(process.cwd()); 'changed' } catch (e) { e.code }").c_str(), "ERR_WORKER_UNSUPPORTED_OPERATION");

        // The engine's own keeps what an owner has.
        STREQUALS(NodeRuntimeTest::EvalInEngine(engine, "try { process.chdir(process.cwd()); 'changed' } catch (e) { e.code }").c_str(), "changed");
        STREQUALS(NodeRuntimeTest::EvalInEngine(engine, "typeof process.abort.disabled").c_str(), "undefined");

        // What Node's bootstrap gives an environment that owns no process state, whichever way it started.
        NodeTest::Eval(*runtime, "globalThis.refusal = (call) => {"
                                 "  try { call(); return 'returned'; }"
                                 "  catch (e) { return [e.name, e.code, e.message, e.stack.split('\\n')[0]].join('|'); }"
                                 "};");
        const auto refusal = [](const std::string &what) {
            return "TypeError|ERR_WORKER_UNSUPPORTED_OPERATION|" + what + " is not supported in workers|TypeError [ERR_WORKER_UNSUPPORTED_OPERATION]: " + what + " is not supported in workers";
        };
        STREQUALS(NodeTest::Eval(*runtime, "refusal(() => process.chdir('/'))").c_str(), refusal("process.chdir()").c_str());
        STREQUALS(NodeTest::Eval(*runtime, "refusal(() => process.abort())").c_str(), refusal("process.abort()").c_str());
        STREQUALS(NodeTest::Eval(*runtime, "refusal(() => process.umask(0))").c_str(), refusal("Setting process.umask()").c_str());
        STREQUALS(NodeTest::Eval(*runtime, "typeof process.umask()").c_str(), "number");
        STREQUALS(NodeTest::Eval(*runtime, "typeof process.setuid !== 'function' || refusal(() => process.setuid(0)) === refusal(() => process.chdir('/')).replaceAll('chdir', 'setuid')").c_str(), "true");
        STREQUALS(NodeTest::Eval(*runtime, "process.abort.name + ',' + process.abort.disabled + ',' + process.umask.name + ',' + process.cwd.name").c_str(), "unavailableInWorker,true,wrappedUmask,cwd");

        // The working directory is the process's, read each time: a change the host makes shows at once.
        const auto original = std::filesystem::current_path();
        const auto other    = std::filesystem::is_directory(original / "build") ? original / "build" : original.parent_path();
        STREQUALS(NodeTest::Eval(*runtime, "process.cwd()").c_str(), original.string().c_str());
        std::filesystem::current_path(other);
        const std::string seen     = NodeTest::Eval(*runtime, "process.cwd()");
        const std::string resolved = NodeTest::Eval(*runtime, "require('node:path').resolve('.')");
        std::filesystem::current_path(original);
        STREQUALS(seen.c_str(), other.string().c_str());
        STREQUALS(resolved.c_str(), other.string().c_str());
        STREQUALS(NodeTest::Eval(*runtime, "process.cwd()").c_str(), original.string().c_str());

        runtime.reset();
        engine.Shutdown();
    });

    IT("lets one runtime call into another on the same thread", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto caller = engine.CreateRuntime(error);
        auto callee = engine.CreateRuntime(error);
        NEQUALS(caller.get(), nullptr);
        NEQUALS(callee.get(), nullptr);

        NodeTest::Eval(*callee, "globalThis.base = 40");
        {
            v8::Isolate *isolate = caller->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = caller->GetContext();
            v8::Context::Scope contextScope(context);
            auto fn = v8::FunctionTemplate::New(isolate, NodeRuntimeTest::EvalInOther, v8::External::New(isolate, callee.get()))->GetFunction(context).ToLocalChecked();
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "evalInOther"), fn).Check();
        }

        STREQUALS(NodeTest::Eval(*caller, "evalInOther('base + 2') + ':' + typeof globalThis.base").c_str(), "42:undefined");

        caller.reset();
        callee.reset();
        engine.Shutdown();
    });

    IT("runs on its next tick the nextTick callbacks a call from outside Node queues", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto runtime = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);

        NodeTest::Eval(*runtime, "globalThis.order = [];"
                                 "globalThis.queue = () => {"
                                 "  process.nextTick(() => order.push('tick'));"
                                 "  new Promise((resolve) => process.nextTick(resolve)).then(() => order.push('then'));"
                                 "};"
                                 "globalThis.take = () => order.splice(0).join();");
        // Compile everything once and give the platform tasks that posts time to run: the platform runs each in a
        // callback scope, which drains the queue by accident. Twenty rounds then leave such a task no room to pass the
        // test alone.
        NodeRuntimeTest::CallGlobal(*runtime, "queue");
        for (int i = 0; i < 100; ++i) {
            runtime->Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        NodeRuntimeTest::CallGlobal(*runtime, "take");

        // The loop has nothing pending, so only the tick itself can run the callbacks. Each round's transcript is
        // kept so a failure shows which rounds drained, and what ran when one did not.
        std::string rounds;
        std::string expected;
        for (int round = 0; round < 20; ++round) {
            NodeRuntimeTest::CallGlobal(*runtime, "queue");
            runtime->Tick();
            rounds += NodeRuntimeTest::CallGlobal(*runtime, "take") + ";";
            expected += "tick,then;";
        }
        STREQUALS(rounds.c_str(), expected.c_str());

        runtime.reset();
        engine.Shutdown();
    });

    IT("opens through OpenCallbackScope the scope CallbackScopeGuard opens, and nothing where there is none", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        std::string error;
        auto runtime = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);

        NodeTest::Eval(*runtime, "globalThis.order = [];"
                                 "globalThis.queue = () => {"
                                 "  process.nextTick(() => order.push('tick'));"
                                 "  new Promise((resolve) => process.nextTick(resolve)).then(() => order.push('then'));"
                                 "};"
                                 "globalThis.take = () => order.splice(0).join();");
        NodeRuntimeTest::CallGlobal(*runtime, "queue");
        runtime->Tick();
        NodeRuntimeTest::CallGlobal(*runtime, "take");

        // No tick between the call and the reading: only the scope closing can have run the queue.
        std::string withShim;
        std::string withGuard;
        bool opened        = false;
        bool openedWithout = true;
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Context::Scope contextScope(runtime->GetContext());
            {
                const auto scope = Framework::Scripting::OpenCallbackScope(isolate);
                opened           = scope != nullptr;
                NodeRuntimeTest::CallGlobal(*runtime, "queue");
            }
            withShim = NodeRuntimeTest::CallGlobal(*runtime, "take");
            {
                const Framework::Scripting::CallbackScopeGuard scope(isolate);
                NodeRuntimeTest::CallGlobal(*runtime, "queue");
            }
            withGuard = NodeRuntimeTest::CallGlobal(*runtime, "take");
            // An isolate with no runtime behind it has no scope to open. Asked of this one while it lives, with
            // its runtime taken from it as the runtime's end does: asking reads the isolate, and one that was
            // freed is not there to read.
            Framework::Scripting::UnregisterCallbackScope(isolate);
            openedWithout = Framework::Scripting::OpenCallbackScope(isolate) != nullptr;
        }
        EQUALS(opened, true);
        STREQUALS(withShim.c_str(), "tick,then");
        STREQUALS(withGuard.c_str(), withShim.c_str());
        EQUALS(openedWithout, false);

        runtime.reset();
        engine.Shutdown();
    });

    IT("stops a running worker thread when its runtime is destroyed", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        const auto heartbeat = std::filesystem::temp_directory_path() / "fw_node_runtime_worker_heartbeat.txt";
        std::filesystem::remove(heartbeat);

        std::string error;
        auto runtime = engine.CreateRuntime(error);
        NEQUALS(runtime.get(), nullptr);

        // The worker appends to the file every few milliseconds for as long as its thread lives.
        const std::string path = heartbeat.generic_string();
        NodeTest::Eval(*runtime, "const { Worker } = require('node:worker_threads');"
                                        "globalThis.worker = new Worker(\"const fs = require('node:fs'); setInterval(() => fs.appendFileSync('" + path + "', '.'), 5);\", { eval: true });");

        EQUALS(NodeRuntimeTest::TickUntil(*runtime, [&] { return NodeRuntimeTest::FileSize(heartbeat) > 5; }), true);

        runtime.reset();

        // Allow a write that was already in flight to land, then the file must stop growing.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto sizeAfterDestroy = NodeRuntimeTest::FileSize(heartbeat);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        EQUALS(NodeRuntimeTest::FileSize(heartbeat), sizeAfterDestroy);

        std::filesystem::remove(heartbeat);
        engine.Shutdown();
    });
});
