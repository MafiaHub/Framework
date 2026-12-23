/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <v8.h>

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Framework::Scripting {
    class ResourceManager;
} // namespace Framework::Scripting

namespace Framework::Integrations::Client::Scripting::Builtins {

    // Client-side keybinding API, exposed as the global Key. See docs/scripting_keybindings.md.
    // Polled once per frame via Update(); the host mod supplies the input gate through
    // SetActiveCallback so binds stay quiet while UI owns input.
    class Keybinds final {
      public:
        static void Register(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> target, Framework::Scripting::ResourceManager *resourceManager);

        // Poll physical keys, detect edges, dispatch matching handlers into JS.
        static void Update();

        // Predicate returning whether binds may fire this frame (input not captured).
        static void SetActiveCallback(std::function<bool()> callback);

        static void CleanupResource(const std::string &resourceName);

        // Must run before the isolate is disposed.
        static void Shutdown();

      private:
        enum class State : uint8_t {
            Down,
            Up,
            Both
        };

        struct Handler {
            v8::Global<v8::Function> callback;
            std::string keyName; // as bound, lowercased: what the handler is called with
            std::string resourceName;
            State state;
            uint32_t boundNotch = 0;     // wheel notches up to this one predate the bind
            bool boundHeld      = false; // so does the press in progress, which the bucket has yet to see
        };

        struct Bucket {
            bool prevDown = false;
            std::vector<Handler> handlers;
        };

        static void BindCallback(const v8::FunctionCallbackInfo<v8::Value> &args);
        static void UnbindCallback(const v8::FunctionCallbackInfo<v8::Value> &args);
        static void IsDownCallback(const v8::FunctionCallbackInfo<v8::Value> &args);
        static void GetLabelCallback(const v8::FunctionCallbackInfo<v8::Value> &args);

        static bool ParseState(const std::string &s, State &out);
        static bool GateAllowed();

        // virtual key -> its poll bucket, so aliases ("-", "minus") share one
        static std::map<int, Bucket> _buckets;
        static std::mutex _mutex;

        // Update() only.
        static bool _sourceWasUnavailable;
        static uint32_t _wheelCursor; // last wheel notch read
        // While dispatching, the last notch handed out, so a handler bound mid-tick gets the rest.
        static std::optional<uint32_t> _dispatchNotch;

        static std::function<bool()> _activeCallback;

        static Framework::Scripting::ResourceManager *_resourceManager;
    };

} // namespace Framework::Integrations::Client::Scripting::Builtins
