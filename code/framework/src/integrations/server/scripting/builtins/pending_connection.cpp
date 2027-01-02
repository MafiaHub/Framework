/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "pending_connection.h"

#include "../../connection_gate.h"

#include <core_modules.h>
#include <networking/account_key.h>
#include <scripting/engine_helpers.h>
#include <scripting/scripting_catalog.h>

#include <v8pp/convert.hpp>

namespace Framework::Integrations::Server::Scripting::Builtins {
    namespace {
        // The gate is missing only if the server never brought it up: a state error, not a stale
        // handle, so it throws.
        ConnectionGate *ResolveGate(const v8::FunctionCallbackInfo<v8::Value> &info, const char *fn) {
            ConnectionGate *gate = CoreModules::GetConnectionGate();
            if (!gate) {
                v8::Isolate *isolate = info.GetIsolate();
                isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, std::string(fn) + ": the connection gate is not running")));
            }
            return gate;
        }

        // Which request a method was made for. Kept in the function itself as one BigInt of two words.
        struct Target {
            uint64_t guid    = 0;
            uint64_t request = 0;
        };

        v8::Local<v8::BigInt> PackTarget(v8::Local<v8::Context> context, Target target) {
            const uint64_t words[] = {target.guid, target.request};
            return v8::BigInt::NewFromWords(context, 0, 2, words).ToLocalChecked();
        }

        Target TargetOf(const v8::FunctionCallbackInfo<v8::Value> &info) {
            uint64_t words[2] = {};
            int negative      = 0;
            int count         = 2;
            info.Data().As<v8::BigInt>()->ToWordsArray(&negative, &count, words);
            return {words[0], words[1]};
        }

        void DefineValue(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> target, const char *name, v8::Local<v8::Value> value) {
            const auto attributes = static_cast<v8::PropertyAttribute>(v8::ReadOnly | v8::DontDelete);
            target->DefineOwnProperty(context, v8pp::to_v8(isolate, name), value, attributes).Check();
        }
    } // namespace

    v8::Local<v8::Object> PendingConnection::Create(v8::Isolate *isolate, v8::Local<v8::Context> context, uint64_t guid, uint64_t request, const Framework::Networking::RPC::ClientIdentity &identity, const std::string &address) {
        v8::EscapableHandleScope handleScope(isolate);
        v8::Local<v8::Object> connection = v8::Object::New(isolate);

        // Numbered from 1 up, so far below where a double stops being exact.
        DefineValue(isolate, context, connection, "id", v8::Number::New(isolate, static_cast<double>(request)));
        DefineValue(isolate, context, connection, "nickname", v8pp::to_v8(isolate, identity.name));
        DefineValue(isolate, context, connection, "accountId", v8pp::to_v8(isolate, Framework::Networking::AccountIdOf(identity.publicKey)));
        DefineValue(isolate, context, connection, "steamId", v8pp::to_v8(isolate, identity.steamId));
        DefineValue(isolate, context, connection, "epicId", v8pp::to_v8(isolate, identity.epicId));
        DefineValue(isolate, context, connection, "discordId", v8pp::to_v8(isolate, identity.discordId));
        DefineValue(isolate, context, connection, "discordName", v8pp::to_v8(isolate, identity.discordName));
        DefineValue(isolate, context, connection, "hardwareId", v8pp::to_v8(isolate, identity.hardwareId));
        DefineValue(isolate, context, connection, "ticket", v8pp::to_v8(isolate, identity.ticket));
        DefineValue(isolate, context, connection, "language", v8pp::to_v8(isolate, identity.language));
        DefineValue(isolate, context, connection, "ip", v8pp::to_v8(isolate, address));

        const v8::Local<v8::BigInt> data = PackTarget(context, {guid, request});
        const auto method                = [&](const char *name, v8::FunctionCallback callback) {
            DefineValue(isolate, context, connection, name, v8::Function::New(context, callback, data).ToLocalChecked());
        };
        method("reject", &PendingConnection::JS_Reject);
        method("update", &PendingConnection::JS_Update);
        method("isPending", &PendingConnection::JS_IsPending);

        return handleScope.Escape(connection);
    }

    void PendingConnection::JS_Reject(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        v8::HandleScope hs(isolate);

        if (info.Length() > 0 && !info[0]->IsUndefined() && !info[0]->IsString()) {
            Framework::Scripting::ThrowTypeError(isolate, "PendingConnection.reject: expected a string reason");
            return;
        }
        ConnectionGate *gate = ResolveGate(info, "PendingConnection.reject");
        if (!gate) {
            return;
        }
        const Target target = TargetOf(info);
        gate->Refuse(target.guid, info.Length() > 0 && info[0]->IsString() ? v8pp::from_v8<std::string>(isolate, info[0]) : std::string(), target.request);
    }

    void PendingConnection::JS_Update(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        v8::HandleScope hs(isolate);

        if (info.Length() < 1 || !info[0]->IsString()) {
            Framework::Scripting::ThrowTypeError(isolate, "PendingConnection.update: expected a string message");
            return;
        }
        ConnectionGate *gate = ResolveGate(info, "PendingConnection.update");
        if (!gate) {
            return;
        }
        const Target target = TargetOf(info);
        gate->SendStatus(target.guid, v8pp::from_v8<std::string>(isolate, info[0]), target.request);
    }

    void PendingConnection::JS_IsPending(const v8::FunctionCallbackInfo<v8::Value> &info) {
        ConnectionGate *gate = ResolveGate(info, "PendingConnection.isPending");
        if (!gate) {
            return;
        }
        const Target target = TargetOf(info);
        info.GetReturnValue().Set(gate->IsPending(target.guid, target.request));
    }

    void PendingConnection::Register(v8::Isolate *isolate) {
        auto &catalog = Framework::Scripting::GetScriptingCatalog(isolate);

        catalog.data_type("EventMap")
            .add_property(ConnectionGate::kEventName, "[connection: PendingConnection]",
                "Dispatched when a player asks to join, before the connection exists: they hold no player slot, are not counted as online, and are sent nothing -- no resource list, no download, no body. The request waits until every "
                "handler has returned and every Promise a handler returned has settled, then it is let in if a player slot is free (otherwise it is refused as full). `connection.reject()` turns it away instead, and so does a handler "
                "that throws or rejects, or handlers that have not settled within the server's admission timeout (30 seconds by default, restarted by every `connection.update()`). With no handler at all, every request is let in at once.");

        catalog.data_type("EventMap")
            .add_property(ConnectionGate::kAbortedEventName, "[connection: PendingConnection, reason: \"left\" | \"refused\" | \"failed\" | \"timedOut\" | \"full\" | \"disconnected\"]",
                "Dispatched when a player `playerConnecting` was raised for does not join after all. `connection` describes the same request and has the same `id`, but is not the same object: match them by `id`. While the server runs, every such request ends in this event or in the player joining, so a queue or a whitelist can let go of what it kept for them. `reason` is "
                "`left` (gave up, or the connection dropped, before it was let in), `refused` (`connection.reject()`), `failed` (a handler threw or rejected), `timedOut` (the handlers did not settle in time), `full` (no player slot was free) or "
                "`disconnected` (let in, and gone or kicked while still downloading). Nothing can be done with the connection anymore.");

        auto &type = catalog.data_type("PendingConnection",
            "A player asking to join, handed to `playerConnecting`. `accountId` is proven: the server checked the request was signed with that account's key before raising the event. Every other identifier is reported by the player's own client "
            "and is not verified by the server.");
        type.add_property("id", "number", "The number of this request, never given to another while the server runs. `playerJoinAborted` carries the same one: key what you keep for a request by it, since one account can have several requests open.", true);
        type.add_property("nickname", "string", "The name the player asked to join under.", true);
        type.add_property("accountId", "string", "The account the player proved, as `player.accountId` will read once they are in. Check bans and whitelists against it.", true);
        type.add_property("steamId", "string", "Steam identifier the client reported, or an empty string when it had none.", true);
        type.add_property("epicId", "string", "Epic Games account identifier the client reported, or an empty string when it had none.", true);
        type.add_property("discordId", "string", "Discord identifier the client reported, or an empty string when it had none.", true);
        type.add_property("discordName", "string", "Discord username the client reported, or an empty string when it had none.", true);
        type.add_property("hardwareId", "string", "Framework hardware identifier the client reported, or an empty string when it had none.", true);
        type.add_property("ticket", "string",
            "The string the client was launched with, as the `ticket` of its launch link, or an empty string. The framework passes it through untouched; checking it -- against a one-time join ticket your own launcher or website issued, typically -- is "
            "the script's job.",
            true);
        type.add_property("language", "string",
            "The language the player's game runs in, as a BCP 47 tag such as `en`, `fr` or `pt-BR`, or an empty string when the client sent none or sent something else. Use it to word `update()` and `reject()` for them. Reported by the client, and only its shape is checked: compare it with the languages you have, and check it before you hand it to `Intl`, which throws on a tag it does not accept.",
            true);
        type.add_property("ip", "string", "The remote address the connection comes from, without its port.", true);
        type.record(
            v8pp::metadata::function_of<v8::FunctionCallback>("reject", v8pp::metadata::docs("void", {v8pp::metadata::param("reason", "string", true, "Shown to the player as written, up to 512 bytes. Omitted, they read that the server refused the connection.")},
                                                                            "Turns the player away before they receive anything. Takes effect on the next server tick, whatever other handlers are still doing. Does nothing once the connection is decided or the player has left.")));
        type.record(v8pp::metadata::function_of<v8::FunctionCallback>("update",
            v8pp::metadata::docs("void", {v8pp::metadata::param("message", "string", false, "One line for the player's connecting screen, up to 256 bytes: 'Checking the whitelist', 'You are 4th in the queue'.")},
                "Shows the waiting player a line of status and restarts the admission timeout, so a queue that keeps updating its players is never timed out. Does nothing once the connection is decided or the player has left.")));
        type.record(v8pp::metadata::function_of<v8::FunctionCallback>("isPending",
            v8pp::metadata::docs("boolean", {}, "Checks whether this connection is still waiting on a decision.", "False once it was let in or turned away, or the player gave up and left; a queue drops such entries.")));
    }

} // namespace Framework::Integrations::Server::Scripting::Builtins
