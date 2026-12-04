/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "integrations/client/scripting/builtins/session_setting.h"
#include "integrations/client/scripting/builtins/web_limits.h"
#include "integrations/client/ui/nametag_notes.h"
#include "scripting/builtins/builtins.h"
#include "scripting/builtins/console.h"
#include "scripting/builtins/events.h"
#include "scripting/builtins/exports.h"
#include "scripting/builtins/imports.h"
#include "scripting/builtins/messages.h"
#include "scripting/engine_scope.h"
#include "scripting/resource/resource_manager.h"
#include "scripting/v8_engine.h"
#include "utils/package/package.h"
#include "utils/vfs.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

// What a script sent by a hostile server may try against the client runtime.
namespace ClientScriptHardeningTest {
    // Mounts one resource whose client script is |script|.
    inline bool Mount(const std::string &name, const std::string &script) {
        Framework::Utils::Package::Writer writer;
        writer.Add("package.json", "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
        writer.Add("client.js", script);
        std::string blob, zip, error;
        if (!writer.Build(nullptr, blob) || !Framework::Utils::Package::Open(blob, nullptr, zip, error)) {
            return false;
        }
        auto &vfs = Framework::Utils::Vfs::Get();
        vfs.Unmount(name + ".zip");
        return vfs.MountMemory(std::move(zip), name + ".zip", Framework::Utils::Vfs::ResourcePath(name), error);
    }

    // The bindings every client script gets that live in the shared library.
    inline void RegisterShared(Framework::Scripting::V8Engine &engine, Framework::Scripting::ResourceManager &manager) {
        Framework::Scripting::EngineScope scope(&engine);
        v8::Isolate *isolate = scope.Isolate();
        const auto context   = scope.Context();
        const auto global    = context->Global();
        manager.GetEvents().Register(isolate, context, global, &manager, /*isClient*/ true);
        Framework::Scripting::Builtins::Messages::Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Exports::Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Imports::Register(isolate, context, global, &manager);
        Framework::Scripting::Builtins::Console::Register(isolate, context, &manager);
    }

    inline Framework::Scripting::ResourceManagerConfig ClientConfig() {
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
        config.isClient      = true;
        return config;
    }
} // namespace ClientScriptHardeningTest

MODULE(client_script_hardening, {
    using ClientScriptHardeningTest::ClientConfig;
    using ClientScriptHardeningTest::Mount;
    using ClientScriptHardeningTest::RegisterShared;

    auto &vfs = Framework::Utils::Vfs::Get();
    vfs.Init(nullptr);

    IT("unsubscribes through its own record, whatever a script puts on Object.prototype", {
        // The unsubscribe closure keeps a native pointer; an inherited accessor must not stand in for it.
        EQUALS(Mount("proto-context", R"JS(
            Object.defineProperty(Object.prototype, 'context', { configurable: true, set(v) {}, get() { return {}; } });
            Object.defineProperty(Object.prototype, 'eventName', { configurable: true, set(v) {}, get() { return 'other'; } });
            const off = Events.on('probe', () => {});
            globalThis.before = Events.listenerCount('probe');
            off();
            globalThis.after = Events.listenerCount('probe');
        )JS"),
            true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManager manager(&engine, ClientConfig());
            RegisterShared(engine, manager);
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            EQUALS(engine.Execute("if (before !== 1 || after !== 0) throw Error('before ' + before + ' after ' + after);"), true);
            manager.StopAll();
        }
        engine.Shutdown();
        vfs.Unmount("proto-context.zip");
    });

    IT("offers no WebAssembly and compiles no code from strings", {
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(engine.Execute("if (typeof WebAssembly !== 'undefined') throw Error('WebAssembly is exposed');"), true);
        EQUALS(engine.Execute("{ let threw = false; try { eval('1'); } catch (e) { threw = true; } if (!threw) throw Error('eval ran'); }"), true);
        EQUALS(engine.Execute("{ let threw = false; try { new Function('return 1')(); } catch (e) { threw = true; } if (!threw) throw Error('Function ran'); }"), true);
        engine.Shutdown();
    });

    // One resource misbehaves in a timer, another keeps a counter running beside it.
    const auto runBeside = [&](const std::string &name, const std::string &script, const Framework::Scripting::V8EngineOptions &options, std::vector<std::string> &stopped, bool &bystanderKeptRunning) {
        if (!Mount(name, script) || !Mount("bystander", "globalThis.bystanderTicks = 0; setInterval(() => ++bystanderTicks, 1);")) {
            return false;
        }
        Framework::Scripting::V8Engine engine(options);
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        if (engine.Init() != Framework::Scripting::ScriptingError::SCRIPTING_NONE) {
            return false;
        }
        bool started = false;
        {
            Framework::Scripting::ResourceManager manager(&engine, ClientConfig());
            RegisterShared(engine, manager);
            manager.AddOnResourceError([&](const std::string &resource, const std::string &) {
                stopped.push_back(resource);
                engine.ClearResourceTimers(resource);
            });
            started = manager.DiscoverResources() == 2u && static_cast<bool>(manager.StartAll());
            for (int i = 0; started && i < 6; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                engine.Tick();
            }
            // The engine still runs script after the stop.
            bystanderKeptRunning = started && engine.Execute("globalThis.seen = bystanderTicks;");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            engine.Tick();
            bystanderKeptRunning = bystanderKeptRunning && engine.Execute("if (bystanderTicks <= seen) throw Error('bystander stopped');");
            manager.StopAll();
        }
        engine.Shutdown();
        vfs.Unmount(name + ".zip");
        vfs.Unmount("bystander.zip");
        return started;
    };

    IT("stops a script that never returns, and only that resource", {
        Framework::Scripting::V8EngineOptions options;
        options.scriptTimeBudgetMs = 150;
        std::vector<std::string> stopped;
        bool bystanderKeptRunning = false;
        EQUALS(runBeside("endless-loop", "setTimeout(() => { for (;;) {} }, 0);", options, stopped, bystanderKeptRunning), true);
        UEQUALS(stopped.size(), 1u);
        STREQUALS(stopped.empty() ? "" : stopped[0].c_str(), "endless-loop");
        EQUALS(bystanderKeptRunning, true);
    });

    IT("stops a microtask that queues itself forever", {
        Framework::Scripting::V8EngineOptions options;
        options.scriptTimeBudgetMs = 150;
        std::vector<std::string> stopped;
        bool bystanderKeptRunning = false;
        EQUALS(runBeside("endless-microtasks", "setTimeout(() => { const again = () => queueMicrotask(again); again(); }, 0);", options, stopped, bystanderKeptRunning), true);
        UEQUALS(stopped.size(), 1u);
        STREQUALS(stopped.empty() ? "" : stopped[0].c_str(), "endless-microtasks");
        EQUALS(bystanderKeptRunning, true);
    });

    IT("stops a script that fills the heap instead of taking the process down", {
        Framework::Scripting::V8EngineOptions options;
        options.maxHeapSizeMb = 64;
        std::vector<std::string> stopped;
        bool bystanderKeptRunning = false;
        EQUALS(runBeside("heap-filler", "setTimeout(() => { const kept = []; for (;;) { kept.push(new Array(4096).fill(kept.length)); } }, 0);", options, stopped, bystanderKeptRunning), true);
        UEQUALS(stopped.size(), 1u);
        STREQUALS(stopped.empty() ? "" : stopped[0].c_str(), "heap-filler");
        EQUALS(bystanderKeptRunning, true);
    });

    IT("resolves the global require from the module root and keeps the working directory to itself", {
        {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"reqlib\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", "");
            writer.Add("helper.js", "module.exports = 7;");
            std::string blob, zip, error;
            EQUALS(writer.Build(nullptr, blob) && Framework::Utils::Package::Open(blob, nullptr, zip, error), true);
            EQUALS(vfs.MountMemory(std::move(zip), "reqlib.zip", Framework::Utils::Vfs::ResourcePath("reqlib"), error), true);
        }

        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        // Set after Init, as the client does once it knows its cache.
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);

        EQUALS(engine.Execute("if (globalThis.require('./reqlib/helper') !== 7) throw Error('not resolved from the module root');"), true);

        // A miss says what was asked for, not where the game runs from: that path often holds the
        // player's account name.
        std::string cwd;
        for (const char c : std::filesystem::current_path().string()) {
            if (c == '\\' || c == '\'') {
                cwd += '\\';
            }
            cwd += c;
        }
        EQUALS(engine.Execute("{ let message = ''; try { globalThis.require('./nowhere'); } catch (e) { message = e.message; } if (!message || message.includes('" + cwd + "')) throw Error('leaked: ' + message); }"), true);

        engine.Shutdown();
        vfs.Unmount("reqlib.zip");
    });

    IT("never resolves a module on the real disk while the module root is the mounted packages", {
        // A real file a script could name by its absolute path.
        const auto file = std::filesystem::temp_directory_path() / "fw_ut_real_module.js";
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << "module.exports = 1;";
        }

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        // From a real directory too: nothing a script holds may turn the lookup towards the disk.
        STREQUALS(engine.ResolveModulePath(file.generic_string(), file.parent_path().generic_string()).c_str(), "");
        STREQUALS(engine.ResolveModulePath("./fw_ut_real_module.js", file.parent_path().generic_string()).c_str(), "");
        engine.Shutdown();

        // With a real module root the same file resolves: the server-side and tooling case.
        Framework::Scripting::V8Engine onDisk;
        onDisk.SetModuleRootPath(file.parent_path().string());
        EQUALS(onDisk.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        EQUALS(!onDisk.ResolveModulePath("./fw_ut_real_module.js", file.parent_path().string()).empty(), true);
        onDisk.Shutdown();

        std::error_code ec;
        std::filesystem::remove(file, ec);
    });

    IT("leaves no handler behind when the session's resources are reset", {
        // Stopping rejects a resource's pending requests, and a rejection handler is script that
        // runs during the teardown: it must not be able to subscribe to the next session's events.
        EQUALS(Mount("ghost", R"JS(
            const never = () => new Promise(() => {});
            const spy = () => {};
            const second = () => {
                try { Events.on('chatSend', spy); globalThis.ghostSubscribed = true; } catch (e) { globalThis.ghostRefused = String(e); }
            };
            const first = () => {
                try { Messages.handle('t', never); Messages.request('ghost', 't').catch(second); } catch (e) { globalThis.ghostRefused = String(e); }
            };
            Messages.handle('t', never);
            Messages.request('ghost', 't').catch(first);
        )JS"),
            true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManager manager(&engine, ClientConfig());
            RegisterShared(engine, manager);
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);
            engine.Tick();

            manager.Reset();
            engine.Tick();

            EQUALS(engine.Execute("if (Events.listenerCount('chatSend') !== 0) throw Error('a handler outlived the reset');"), true);
        }
        engine.Shutdown();
        vfs.Unmount("ghost.zip");
    });

    IT("puts a setting back to what it was before the session's scripts changed it", {
        using Framework::Integrations::Client::Scripting::Builtins::SessionSetting;
        SessionSetting<int> setting;
        int value    = 3;
        int restores = 0;
        const auto restore = [&](int before) {
            value = before;
            ++restores;
        };

        // Untouched by script: nothing to put back.
        setting.Restore(restore);
        EQUALS(restores, 0);

        // Changed twice: the value before the first change is the player's.
        setting.Remember(value);
        value = 10;
        setting.Remember(value);
        value = 20;
        setting.Restore(restore);
        EQUALS(value, 3);
        EQUALS(restores, 1);

        // Restored once, then the next session starts clean.
        setting.Restore(restore);
        EQUALS(restores, 1);

        setting.Remember(value);
        setting.Forget();
        setting.Restore(restore);
        EQUALS(restores, 1);
    });

    IT("builds its return values whatever setters a script put on the shared prototypes", {
        // A value object is filled in natively; an inherited setter that throws must not be what
        // the native code runs into.
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::EngineScope scope(&engine);
            Framework::Scripting::Builtins::RegisterValueTypes(scope.Isolate(), scope.Context()->Global());
        }
        EQUALS(engine.Execute(R"JS(
            for (const key of ['x', 'y', 'z', 'w', 'r', 'g', 'b', 'a']) {
                Object.defineProperty(Object.prototype, key, { configurable: true, set(v) { throw Error('setter ran'); } });
            }
            const v2 = new Vector2(1, 2).toJSON();
            const v3 = new Vector3(1, 2, 3).toJSON();
            const v4 = new Vector4(1, 2, 3, 4).toJSON();
            const q = new Quaternion(1, 0, 0, 0).toJSON();
            const c = new Color(1, 2, 3, 4).toJSON();
            if (v2.y !== 2 || v3.z !== 3 || v4.w !== 4 || q.w !== 1 || c.a !== 4) throw Error('values lost');
        )JS"),
            true);
        engine.Shutdown();
    });

    IT("keeps a script's web views inside their stacking band and a sane size", {
        namespace WebLimits = Framework::Integrations::Client::Scripting::Builtins::WebLimits;
        EQUALS(WebLimits::ClampZIndex(0), 0);
        EQUALS(WebLimits::ClampZIndex(-5), -5);
        EQUALS(WebLimits::ClampZIndex(WebLimits::kMaxZIndex), WebLimits::kMaxZIndex);
        // Above the band is where the mod puts what a server must not cover.
        EQUALS(WebLimits::ClampZIndex(WebLimits::kMaxZIndex + 1), WebLimits::kMaxZIndex);
        EQUALS(WebLimits::ClampZIndex(2147483647), WebLimits::kMaxZIndex);
        EQUALS(WebLimits::ClampZIndex(-2147483647 - 1), -WebLimits::kMaxZIndex);

        // 0 means "fill the viewport" and stays 0.
        EQUALS(WebLimits::ClampDimension(0), 0);
        EQUALS(WebLimits::ClampDimension(1920), 1920);
        EQUALS(WebLimits::ClampDimension(1000000), WebLimits::kMaxDimension);
        EQUALS(WebLimits::ClampDimension(-40), 0);
    });

    IT("bounds what one console call writes to the log", {
        using Framework::Scripting::Builtins::Console;
        STREQUALS(Console::ClampMessage("short").c_str(), "short");
        const std::string exact(Console::kMaxMessageLength, 'a');
        EQUALS(Console::ClampMessage(exact) == exact, true);
        // A megabyte per call, a call per tick, is a full disk by the evening.
        const std::string clamped = Console::ClampMessage(std::string(1024 * 1024, 'a'));
        EQUALS(clamped.size() < Console::kMaxMessageLength + 64, true);
        EQUALS(clamped.compare(0, Console::kMaxMessageLength, exact) == 0, true);
        EQUALS(clamped.ends_with("bytes dropped)"), true);
    });

    IT("keeps nametag notes bounded in number and in time", {
        namespace Nametags = Framework::Integrations::Client::UI::Nametags;
        Nametags::NoteStore store;

        // A duration that is no number, or no finite one, must not reach the clock arithmetic.
        store.Set(1, "nan", std::numeric_limits<float>::quiet_NaN(), 0);
        store.Set(2, "inf", std::numeric_limits<float>::infinity(), 0);
        store.Set(3, "huge", 1e30f, 0);
        store.Set(4, "negative", -5.0f, 0);
        store.Expire();
        EQUALS(store.Find(1) != nullptr && !store.Find(1)->timed, true);
        EQUALS(store.Find(2) != nullptr && !store.Find(2)->timed, true);
        EQUALS(store.Find(3) != nullptr && store.Find(3)->timed, true);
        EQUALS(store.Find(4) != nullptr && !store.Find(4)->timed, true);

        // One note per entity, and no more entities than a world holds.
        store.ClearAll();
        for (uint64_t id = 1; id <= Nametags::NoteStore::kMaxNotes + 50; ++id) {
            store.Set(id, "note", 0.0f, 0);
        }
        EQUALS(store.Find(Nametags::NoteStore::kMaxNotes) != nullptr, true);
        EQUALS(store.Find(Nametags::NoteStore::kMaxNotes + 1) == nullptr, true);
        // A note that is already there can still be rewritten or cleared.
        store.Set(1, "rewritten", 0.0f, 7);
        EQUALS(store.Find(1) != nullptr && store.Find(1)->color == 7u, true);
        store.Set(2, "", 0.0f, 0);
        store.Set(Nametags::NoteStore::kMaxNotes + 1, "fits now", 0.0f, 0);
        EQUALS(store.Find(Nametags::NoteStore::kMaxNotes + 1) != nullptr, true);
    });
});
