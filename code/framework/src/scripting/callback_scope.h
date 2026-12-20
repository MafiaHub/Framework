/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "isolate_table.h"

#include <v8.h>

#include <cstddef>
#include <memory>

namespace Framework::Scripting {

    // Room for the scope a runtime opens, on the stack of whoever enters it.
    inline constexpr size_t kCallbackScopeStorage = 128;

    /**
     * How to open a scope on a runtime, which the runtime implements: Node's headers stay out of this one, which
     * a bare V8 client shares.
     */
    class CallbackScopeHost {
      public:
        // Constructs the scope in `storage`: kCallbackScopeStorage bytes, aligned for any object.
        virtual void OpenScope(void *storage) = 0;
        // Destroys it, which runs script.
        virtual void CloseScope(void *storage) = 0;

      protected:
        ~CallbackScopeHost() = default;
    };

    namespace detail {
        inline IsolateTable<CallbackScopeHost> &CallbackScopeHosts() {
            static IsolateTable<CallbackScopeHost> hosts;
            return hosts;
        }
    } // namespace detail

    /**
     * The host of an isolate's runtime. The engine registers it before the runtime runs anything on the host's
     * behalf and removes it before the isolate is disposed.
     */
    inline void RegisterCallbackScope(v8::Isolate *isolate, CallbackScopeHost *host) {
        detail::CallbackScopeHosts().Set(isolate, host);
    }

    inline void UnregisterCallbackScope(v8::Isolate *isolate) {
        detail::CallbackScopeHosts().Erase(isolate);
    }

    /**
     * What a call into a runtime from outside its JavaScript runs inside.
     *
     * Node runs a runtime's process.nextTick queue, its microtasks and its unhandled rejections when the outermost
     * scope on it closes, as it does after its own callbacks, so what a call made inside one queues runs as the call
     * returns, before the host does anything else. A scope opened inside another on the same runtime leaves that to
     * the outer one, so the entries that nest (a handler emitting to its own runtime, a builtin entering the engine
     * from inside a script) drain once, when the outermost returns. A bare V8 runtime has no such queue, and no scope:
     * this is empty for an isolate with no host.
     *
     * The caller holds the locker and the isolate, handle and context scopes, and keeps this until it leaves them:
     * closing it runs script.
     */
    class CallbackScopeGuard final {
      public:
        explicit CallbackScopeGuard(v8::Isolate *isolate): _host(detail::CallbackScopeHosts().Find(isolate)) {
            if (_host != nullptr) {
                _host->OpenScope(_storage);
            }
        }

        ~CallbackScopeGuard() {
            if (_host != nullptr) {
                _host->CloseScope(_storage);
            }
        }

        CallbackScopeGuard(const CallbackScopeGuard &)            = delete;
        CallbackScopeGuard &operator=(const CallbackScopeGuard &) = delete;

      private:
        CallbackScopeHost *_host;
        alignas(std::max_align_t) unsigned char _storage[kCallbackScopeStorage];
    };

    // What OpenCallbackScope() gives, under the name it had.
    using CallbackScope = CallbackScopeGuard;

    /**
     * Open the scope of the isolate's runtime, or nothing for a runtime without one, as callers outside the
     * Framework wrote it before CallbackScopeGuard: `const auto scope = OpenCallbackScope(isolate);`. Kept for them;
     * it allocates the guard, which CallbackScopeGuard on the caller's stack does not. Node allocates inside every
     * node::CallbackScope either way.
     */
    inline std::unique_ptr<CallbackScope> OpenCallbackScope(v8::Isolate *isolate) {
        if (detail::CallbackScopeHosts().Find(isolate) == nullptr) {
            return nullptr;
        }
        return std::make_unique<CallbackScopeGuard>(isolate);
    }

} // namespace Framework::Scripting
