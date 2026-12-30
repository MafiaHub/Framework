/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "integrations/client/frame_stats.h"

#include <v8.h>

namespace Framework::Integrations::Client::Scripting::Builtins {

    // How well the game runs for the local player, exposed as the global Frames.
    class Frames final {
      public:
        static void Register(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> target);

        // Once per game frame, on the thread the scripts run on.
        static void Update();

        // The session is over: the next one starts with no frames.
        static void Shutdown();

      private:
        static void GetStatsCallback(const v8::FunctionCallbackInfo<v8::Value> &args);

        inline static Framework::Integrations::Client::FrameStats _stats;
    };

} // namespace Framework::Integrations::Client::Scripting::Builtins
