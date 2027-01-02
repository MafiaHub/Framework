/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "server.h"

#include "../../player_limits.h"

#include <core_modules.h>
#include <scripting/engine_helpers.h>
#include <scripting/scripting_catalog.h>

#include <v8pp/convert.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace Framework::Integrations::Server::Scripting::Builtins {
    namespace {
        void RaiseLimit(const v8::FunctionCallbackInfo<v8::Value> &info, const char *fn, Utils::Result<int32_t, Error> (PlayerLimits::*raise)(int32_t)) {
            v8::Isolate *isolate = info.GetIsolate();
            v8::HandleScope hs(isolate);

            const double total = info.Length() > 0 && info[0]->IsNumber() ? info[0].As<v8::Number>()->Value() : 0.0;
            if (!std::isfinite(total) || total < 1.0 || std::trunc(total) != total) {
                Framework::Scripting::ThrowTypeError(isolate, (std::string(fn) + ": expected the new total, a whole number of at least 1").c_str());
                return;
            }
            PlayerLimits *limits = CoreModules::GetPlayerLimits();
            if (limits == nullptr) {
                Framework::Scripting::ThrowError(isolate, (std::string(fn) + ": the server is not running").c_str());
                return;
            }
            const auto raised = (limits->*raise)(static_cast<int32_t>(std::min<double>(total, std::numeric_limits<int32_t>::max())));
            if (!raised) {
                Framework::Scripting::ThrowError(isolate, (std::string(fn) + ": " + raised.GetError().message).c_str());
                return;
            }
            info.GetReturnValue().Set(raised.GetValue());
        }
    } // namespace

    void Server::JS_RaiseMaxPlayers(const v8::FunctionCallbackInfo<v8::Value> &info) {
        RaiseLimit(info, "Server.raiseMaxPlayers", &PlayerLimits::RaiseMaxPlayers);
    }

    void Server::JS_RaiseMaxPendingConnections(const v8::FunctionCallbackInfo<v8::Value> &info) {
        RaiseLimit(info, "Server.raiseMaxPendingConnections", &PlayerLimits::RaiseMaxPendingConnections);
    }

    void Server::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        if (!isolate || global.IsEmpty()) {
            return;
        }
        auto ctx = isolate->GetCurrentContext();

        v8::Local<v8::Object> server = v8::Object::New(isolate);
        const auto attach            = [&](const char *name, v8::FunctionCallback cb) {
            server->Set(ctx, v8pp::to_v8(isolate, name), v8::Function::New(ctx, cb).ToLocalChecked()).Check();
        };
        attach("raiseMaxPlayers", &Server::JS_RaiseMaxPlayers);
        attach("raiseMaxPendingConnections", &Server::JS_RaiseMaxPendingConnections);
        global->Set(ctx, v8pp::to_v8(isolate, "Server"), server).Check();

        auto &metadata = Framework::Scripting::GetScriptingCatalog(isolate).global_object("Server", "The running server's own limits. What it changes lasts until the server stops; server.json is never written.");
        metadata.record(v8pp::metadata::function_of<v8::FunctionCallback>("raiseMaxPlayers",
            v8pp::metadata::docs("number", {v8pp::metadata::param("total", "number", false, "The new number of player slots, not the number to add.")},
                "Raises how many players the server takes, without disconnecting anybody. It cannot be lowered: a total that is not above the current one changes nothing. Restarting the server goes back to `maxplayers`. Throws when the "
                "total is over what this build or the network allows, or there is not enough memory; nothing is changed then.",
                "The player slots now in force, as `ExecutionEnvironment.maxPlayers` reads.")));
        metadata.record(v8pp::metadata::function_of<v8::FunctionCallback>("raiseMaxPendingConnections",
            v8pp::metadata::docs("number", {v8pp::metadata::param("total", "number", false, "The new number of places, not the number to add.")},
                "Raises how many connections may wait for `playerConnecting` at once, a queue's players included. How many of them one IP address may hold stays `pending-connections-per-address`. It cannot be lowered: a total that is not "
                "above the current one changes nothing. Restarting the server goes back to `pending-connections`. Throws when the total is over what the network allows, or there is not enough memory; nothing is changed then.",
                "The places now in force.")));
    }

} // namespace Framework::Integrations::Server::Scripting::Builtins
