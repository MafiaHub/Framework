/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/safe_win32.h>

#include <core_modules.h>
#include <input/window_input.h>
#include <integrations/client/scripting/builtins/keybinds.h>
#include <scripting/engine_scope.h>
#include <scripting/resource/resource_manager.h>
#include <scripting/v8_engine.h>
#include <utils/package/package.h>
#include <utils/vfs.h>

#include <v8pp/convert.hpp>

#include <initializer_list>
#include <set>

namespace KeybindTests {
    inline std::set<int> heldKeys;

    class FocusedInput final: public Framework::Input::WindowInput {
      protected:
        bool HasFocus() const override {
            return true;
        }
        bool ReadKeyDown(int key) const override {
            return heldKeys.contains(key);
        }
    };

    inline bool gateOpen = true;

    // +1 is a notch up, -1 a notch down.
    inline void Turn(FocusedInput &input, std::initializer_list<int> notches) {
        for (int direction : notches) {
            input.ProcessEvent(nullptr, WM_MOUSEWHEEL, static_cast<WPARAM>(static_cast<uint16_t>(direction * WHEEL_DELTA)) << 16, 0);
        }
    }

    inline const char *kScript = "globalThis.log = [];"
                                 "const rec = (key, state) => log.push(key + ':' + state);"
                                 "globalThis.reset = () => { Key.unbind('wheelup'); Key.unbind('wheeldown'); log.length = 0; };"
                                 "globalThis.expect = want => { if (log.join() !== want) throw Error(log.join() + ' != ' + want); };"
                                 "globalThis.bindBoth = () => { Key.bind('wheelup', 'both', rec); Key.bind('wheeldown', 'both', rec); };"
                                 "globalThis.bindSelfUnbind = () => { const h = (k, s) => { rec(k, s); Key.unbind('wheeldown', h); }; Key.bind('wheeldown', 'both', h); };"
                                 "globalThis.bindRebind = () => { const h = (k, s) => { rec(k, s); Key.unbind('wheeldown', h); Key.bind('wheeldown', h); }; Key.bind('wheeldown', h); };"
                                 "globalThis.bindGate = () => Key.bind('wheelup', (k, s) => { rec(k, s); closeGate(); });"
                                 "globalThis.bindAliases = () => { Key.bind('-', 'both', rec); Key.bind('Minus', 'both', rec); };"
                                 "globalThis.bindDown = key => Key.bind(key, rec);"
                                 "globalThis.bindFromBackspace = () => Key.bind('backspace', (k, s) => { rec(k, s); bindDown('return'); });"
                                 "globalThis.unbindAliases = () => { if (Key.unbind('minus') !== true || Key.unbind('-') !== false) throw Error('unbind missed an alias'); };";
} // namespace KeybindTests

MODULE(keybinds, {
    IT("dispatches wheel notches in order, per edge and behind the gate", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        Framework::Utils::Package::Writer writer;
        writer.Add("package.json", "{\"name\":\"keys\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
        writer.Add("client.js", KeybindTests::kScript);
        std::string blob, zip, error;
        EQUALS(writer.Build(nullptr, blob) && Framework::Utils::Package::Open(blob, nullptr, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "keys.zip", Framework::Utils::Vfs::ResourcePath("keys"), error), true);

        KeybindTests::FocusedInput input;
        Framework::CoreModules::SetInput(&input);
        Framework::Integrations::Client::Scripting::Builtins::Keybinds::SetActiveCallback([] {
            return KeybindTests::gateOpen;
        });
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            {
                Framework::Scripting::EngineScope scope(&engine);
                const auto context = scope.Context();
                Framework::Integrations::Client::Scripting::Builtins::Keybinds::Register(scope.Isolate(), context, context->Global(), &manager);
                const auto closeGate = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value> &) {
                    KeybindTests::gateOpen = false;
                }).ToLocalChecked();
                context->Global()->Set(context, v8pp::to_v8(scope.Isolate(), "closeGate"), closeGate).Check();
            }
            EQUALS(manager.DiscoverResources(), 1u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);

            EQUALS(engine.Execute("bindBoth();"), true);
            KeybindTests::Turn(input, {1, -1, 1});
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('wheelup:down,wheelup:up,wheeldown:down,wheeldown:up,wheelup:down,wheelup:up'); reset();"), true);

            // Unbinding on down drops both that notch's up and the later notches.
            EQUALS(engine.Execute("bindSelfUnbind();"), true);
            KeybindTests::Turn(input, {-1, -1, -1});
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('wheeldown:down'); reset();"), true);

            EQUALS(engine.Execute("bindRebind();"), true);
            KeybindTests::Turn(input, {-1, -1, -1});
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('wheeldown:down,wheeldown:down,wheeldown:down'); reset();"), true);

            // A handler that closes the gate holds back the tick's other notches, also once it reopens.
            EQUALS(engine.Execute("bindGate();"), true);
            KeybindTests::Turn(input, {1, 1, 1});
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            KeybindTests::gateOpen = true;
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('wheelup:down');"), true);

            // No update saw the window unfocused, yet the notch before the focus loss stays dropped.
            KeybindTests::Turn(input, {1});
            input.ProcessEvent(nullptr, WM_KILLFOCUS, 0, 0);
            input.ProcessEvent(nullptr, WM_SETFOCUS, 0, 0);
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('wheelup:down'); reset();"), true);

            // Aliases are one key: each handler hears the name it was bound with, and either name unbinds both.
            EQUALS(engine.Execute("bindAliases();"), true);
            KeybindTests::heldKeys = {FW_KEY_OEM_MINUS};
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            KeybindTests::heldKeys.clear();
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('-:down,minus:down,-:up,minus:up'); unbindAliases(); reset();"), true);

            // A press not yet dispatched belongs to the handlers bound before it; the next one is everybody's.
            EQUALS(engine.Execute("bindDown('-');"), true);
            KeybindTests::heldKeys = {FW_KEY_OEM_MINUS};
            EQUALS(engine.Execute("bindDown('minus');"), true);
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('-:down');"), true);
            KeybindTests::heldKeys.clear();
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            KeybindTests::heldKeys = {FW_KEY_OEM_MINUS};
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('-:down,-:down,minus:down'); unbindAliases(); reset();"), true);
            KeybindTests::heldKeys.clear();

            // Also when the bind comes from another key's handler, with the press already queued.
            EQUALS(engine.Execute("bindDown('enter'); bindFromBackspace();"), true);
            KeybindTests::heldKeys.insert(FW_KEY_BACK);
            KeybindTests::heldKeys.insert(FW_KEY_RETURN);
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('backspace:down,enter:down');"), true);
            KeybindTests::heldKeys.clear();
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            KeybindTests::heldKeys = {FW_KEY_RETURN};
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("expect('backspace:down,enter:down,enter:down,return:down'); Key.unbind('enter'); Key.unbind('backspace'); reset();"), true);
            KeybindTests::heldKeys.clear();

            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Shutdown();
            manager.StopAll();
        }
        Framework::Integrations::Client::Scripting::Builtins::Keybinds::SetActiveCallback(nullptr);
        Framework::CoreModules::SetInput(nullptr);
        engine.Shutdown();
        vfs.Unmount("keys.zip");
    });

    IT("unbinds only the calling resource's handlers", {
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.Init(nullptr), true);
        const auto mount = [&](const std::string &name) {
            Framework::Utils::Package::Writer writer;
            writer.Add("package.json", "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}");
            writer.Add("client.js", "0;");
            std::string blob, zip, error;
            if (!writer.Build(nullptr, blob) || !Framework::Utils::Package::Open(blob, nullptr, zip, error)) {
                return false;
            }
            return vfs.MountMemory(std::move(zip), name + ".zip", Framework::Utils::Vfs::ResourcePath(name), error);
        };
        EQUALS(mount("alpha"), true);
        EQUALS(mount("bravo"), true);

        KeybindTests::FocusedInput input;
        Framework::CoreModules::SetInput(&input);
        Framework::Integrations::Client::Scripting::Builtins::Keybinds::SetActiveCallback(nullptr);
        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
            config.isClient      = true;
            Framework::Scripting::ResourceManager manager(&engine, config);
            {
                Framework::Scripting::EngineScope scope(&engine);
                const auto context = scope.Context();
                Framework::Integrations::Client::Scripting::Builtins::Keybinds::Register(scope.Isolate(), context, context->Global(), &manager);
            }
            EQUALS(manager.DiscoverResources(), 2u);
            EQUALS(static_cast<bool>(manager.StartAll()), true);

            // The script filename is what the caller resolves to, so each call below is made "by" that resource.
            EQUALS(engine.Execute("globalThis.log = []; Key.bind('wheelup', () => log.push('a'));", "/resources/alpha/client.js"), true);
            EQUALS(engine.Execute("Key.bind('wheelup', () => log.push('b'));", "/resources/bravo/client.js"), true);
            EQUALS(engine.Execute("globalThis.first = Key.unbind('wheelup');", "/resources/bravo/client.js"), true);
            EQUALS(engine.Execute("globalThis.second = Key.unbind('wheelup');", "/resources/bravo/client.js"), true);
            EQUALS(engine.Execute("if (first !== true || second !== false) throw Error('unbind returned ' + first + ',' + second);"), true);

            KeybindTests::Turn(input, {1});
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Update();
            EQUALS(engine.Execute("if (log.join() !== 'a') throw Error('ran ' + log.join());"), true);

            EQUALS(engine.Execute("Key.unbind('wheelup');", "/resources/alpha/client.js"), true);
            Framework::Integrations::Client::Scripting::Builtins::Keybinds::Shutdown();
            manager.StopAll();
        }
        Framework::Integrations::Client::Scripting::Builtins::Keybinds::SetActiveCallback(nullptr);
        Framework::CoreModules::SetInput(nullptr);
        engine.Shutdown();
        vfs.Unmount("alpha.zip");
        vfs.Unmount("bravo.zip");
    });
});
