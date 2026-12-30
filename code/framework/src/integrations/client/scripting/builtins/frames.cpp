/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "frames.h"

#include <scripting/scripting_catalog.h>

#include <v8pp/convert.hpp>

#include <chrono>

namespace Framework::Integrations::Client::Scripting::Builtins {
    void Frames::GetStatsCallback(const v8::FunctionCallbackInfo<v8::Value> &args) {
        v8::Isolate *isolate = args.GetIsolate();
        v8::HandleScope hs(isolate);
        const v8::Local<v8::Context> context = isolate->GetCurrentContext();
        const auto summary                   = _stats.Read();

        const v8::Local<v8::Object> result = v8::Object::New(isolate);
        result->CreateDataProperty(context, v8::String::NewFromUtf8Literal(isolate, "fps"), v8::Number::New(isolate, summary.fps)).Check();
        result->CreateDataProperty(context, v8::String::NewFromUtf8Literal(isolate, "longestMs"), v8::Number::New(isolate, summary.longestMs)).Check();
        result->CreateDataProperty(context, v8::String::NewFromUtf8Literal(isolate, "slowFrames"), v8::Integer::NewFromUnsigned(isolate, summary.slowFrames)).Check();
        args.GetReturnValue().Set(result);
    }

    void Frames::Update() {
        _stats.Sample(std::chrono::steady_clock::now());
    }

    void Frames::Shutdown() {
        _stats.Reset();
    }

    void Frames::Register(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> target) {
        if (!isolate || context.IsEmpty() || target.IsEmpty()) {
            return;
        }
        // Frames from before the session (a menu, a loading screen) are not the server's.
        _stats.Reset();

        const v8::Local<v8::Object> framesObj = v8::Object::New(isolate);
        framesObj->Set(context, v8pp::to_v8(isolate, "getStats"), v8::FunctionTemplate::New(isolate, &Frames::GetStatsCallback)->GetFunction(context).ToLocalChecked()).Check();
        target->Set(context, v8pp::to_v8(isolate, "Frames"), framesObj).Check();

        auto &metadata = Framework::Scripting::GetScriptingCatalog(isolate).global_object("Frames", "Client-only: how well the game runs for the local player, exposed as the global Frames.");
        metadata.record(v8pp::metadata::function_of<v8::FunctionCallback>("getStats",
            v8pp::metadata::docs("{ fps: number; longestMs: number; slowFrames: number }", {}, "Measures the game's frames over the last 5 seconds. Time the game spends without updating the client, such as a loading screen in some games, counts as one long frame.",
                "The average frames per second, the longest frame in milliseconds, and how many frames took longer than 50 ms. All 0 until the first frame of the session has passed.")));
    }

} // namespace Framework::Integrations::Client::Scripting::Builtins
