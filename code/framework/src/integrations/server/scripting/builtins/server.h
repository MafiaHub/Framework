/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <v8.h>

namespace Framework::Integrations::Server::Scripting::Builtins {

    // The running server's own settings, exposed as the global Server. What it changes lasts until the
    // server stops; the config file is never written.
    class Server final {
      public:
        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);

      private:
        static void JS_RaiseMaxPlayers(const v8::FunctionCallbackInfo<v8::Value> &info);
        static void JS_RaiseMaxPendingConnections(const v8::FunctionCallbackInfo<v8::Value> &info);
    };

} // namespace Framework::Integrations::Server::Scripting::Builtins
