/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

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
#include <string>
#include <thread>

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
});
