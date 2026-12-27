/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "engine.h"

#include "callback_scope.h"
#include "engine_helpers.h"
#include "script_gate.h"

#include <logging/logger.h>

namespace Framework::Scripting {

    bool Engine::Execute(std::string_view code, std::string_view filename) {
        if (!_initialized) {
            _lastError = "Engine not initialized";
            return false;
        }

        const RuntimeEntry entry;
        v8::Isolate *isolate = GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = GetContext();
        v8::Context::Scope contextScope(context);

        // The script is a call from the host: what it queues runs as it returns. Opened outside the try/catch so a
        // throwing nextTick callback is the runtime's uncaught error, not this script's failure.
        const Framework::Scripting::CallbackScopeGuard callbackScope(isolate);

        v8::TryCatch tryCatch(isolate);

        v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate, code.data(), v8::NewStringType::kNormal, static_cast<int>(code.size())).ToLocalChecked();
        v8::ScriptOrigin origin(v8::String::NewFromUtf8(isolate, filename.data(), v8::NewStringType::kNormal, static_cast<int>(filename.size())).ToLocalChecked(), 0, 0, false, -1, {}, false, false, false, _compiledMark.Get(isolate));

        v8::Local<v8::Script> script;
        if (!v8::Script::Compile(context, source, &origin).ToLocal(&script)) {
            if (tryCatch.HasCaught()) {
                _lastError = FormatV8Exception(isolate, tryCatch, "Script compilation error");
            }
            else {
                _lastError = "Failed to compile script";
            }
            return false;
        }

        v8::Local<v8::Value> result;
        if (!script->Run(context).ToLocal(&result)) {
            if (tryCatch.HasCaught()) {
                _lastError = FormatV8Exception(isolate, tryCatch, "Runtime error");
            }
            else {
                _lastError = "Unknown execution error";
            }
            return false;
        }

        return true;
    }

    bool Engine::CompiledRunningScript() const {
        v8::Isolate *isolate = GetIsolate();
        v8::Local<v8::Data> options;
        return isolate->GetCurrentHostDefinedOptions().ToLocal(&options) && options == _compiledMark.Get(isolate);
    }

    bool Engine::CompiledScriptOf(v8::Local<v8::Function> function) const {
        // A function of V8's own is in no script and has no options, and an engine that marks none has no mark.
        const v8::Local<v8::Data> options = function->GetScriptOrigin().GetHostDefinedOptions();
        return !options.IsEmpty() && options == _compiledMark.Get(GetIsolate());
    }

    bool Engine::InitFrameworkSDK() {
        if (_sdkRegisterCallback) {
            _sdkRegisterCallback(this);
        }
        return true;
    }

} // namespace Framework::Scripting
