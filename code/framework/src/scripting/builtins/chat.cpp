/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "chat.h"

#include "../engine_helpers.h"
#include "../scripting_catalog.h"
#include "color.h"
#include "entity.h"

#include <core_modules.h>
#include <networking/network_peer.h>
#include <networking/rpc/chat_message.h>

#include <v8pp/class.hpp>
#include <v8pp/convert.hpp>

#include <mafianet/packet_priority.h>
#include <mafianet/types.h>

#include <cstdint>
#include <string>

namespace Framework::Scripting::Builtins {
    namespace {
        // Pull the optional { author, color } out of an options object argument. False when it threw: a Color with
        // a component that is no number.
        bool ReadOptions(v8::Isolate *isolate, v8::Local<v8::Value> value, std::string &author, uint32_t &color) {
            if (value.IsEmpty() || !value->IsObject()) {
                return true;
            }
            auto ctx                   = isolate->GetCurrentContext();
            v8::Local<v8::Object> opts = value.As<v8::Object>();
            v8::Local<v8::Value> a;
            if (opts->Get(ctx, v8pp::to_v8(isolate, "author")).ToLocal(&a) && a->IsString()) {
                author = v8pp::from_v8<std::string>(isolate, a);
            }
            v8::Local<v8::Value> c;
            if (opts->Get(ctx, v8pp::to_v8(isolate, "color")).ToLocal(&c)) {
                if (c->IsNumber()) {
                    color = c->Uint32Value(ctx).FromMaybe(0u);
                }
                else if (ValueClasses::IsInstance(isolate, c, ValueClasses::Kind::Color)) {
                    double components[ValueClasses::kMaxComponents];
                    if (!ValueClasses::Read(isolate, c, ValueClasses::Kind::Color, components)) {
                        return false;
                    }
                    // Pack a Color into Chat's 0xRRGGBBAA layout.
                    color = Color::FromComponents(components).toRGBA();
                }
            }
            return true;
        }

        // Returns false when the network peer is unavailable so the caller can throw a state error.
        bool Send(const std::string &text, const std::string &author, uint32_t color, MafiaNet::RakNetGUID target, bool broadcast) {
            auto *net = CoreModules::GetNetworkPeer();
            if (!net) {
                return false;
            }
            Networking::RPC::ChatMessage payload;
            payload.text   = text;
            payload.author = author;
            payload.color  = color;
            if (broadcast) {
                net->BroadcastRPC(payload);
            }
            else {
                net->SendRPC(payload, target);
            }
            return true;
        }
    } // namespace

    void Chat::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        if (!isolate || global.IsEmpty()) {
            return;
        }
        auto ctx = isolate->GetCurrentContext();

        v8::Local<v8::Object> chatObj = v8::Object::New(isolate);
        const auto attach             = [&](const char *name, v8::FunctionCallback cb) {
            chatObj->Set(ctx, v8pp::to_v8(isolate, name), v8::Function::New(ctx, cb).ToLocalChecked()).Check();
        };
        attach("sendToAll", &Chat::JS_SendToAll);
        attach("sendToPlayer", &Chat::JS_SendToPlayer);
        global->Set(ctx, v8pp::to_v8(isolate, "Chat"), chatObj).Check();

        auto &metadata = GetScriptingCatalog(isolate).global_object("Chat", "Server-side delivery of structured chat messages to connected clients.");
        metadata.record(v8pp::metadata::function_of<v8::FunctionCallback>("sendToAll", v8pp::metadata::docs("void",
                                                                                           {
                                                                                               v8pp::metadata::param("text", "string", false, "Message body broadcast to every connected client."),
                                                                                               v8pp::metadata::param("options", "{ author?: string; color?: number | Color }", true, "Optional author label and color: a Color or a packed 0xRRGGBBAA integer."),
                                                                                           },
                                                                                           "Broadcasts a structured chat message to all clients.")));
        metadata.record(v8pp::metadata::function_of<v8::FunctionCallback>("sendToPlayer", v8pp::metadata::docs("void",
                                                                                              {
                                                                                                  v8pp::metadata::param("player", "Entity", false, "Player-owned entity identifying the destination connection."),
                                                                                                  v8pp::metadata::param("text", "string", false, "Message body sent to the player."),
                                                                                                  v8pp::metadata::param("options", "{ author?: string; color?: number | Color }", true, "Optional author label and color: a Color or a packed 0xRRGGBBAA integer."),
                                                                                              },
                                                                                              "Sends a structured chat message to one player's owning connection.")));
    }

    void Chat::JS_SendToAll(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        v8::HandleScope hs(isolate);
        if (info.Length() < 1 || !info[0]->IsString()) {
            ThrowTypeError(isolate, "Chat.sendToAll: expected (text, opts?)");
            return;
        }
        std::string author;
        uint32_t color = 0;
        if (info.Length() >= 2) {
            if (!ReadOptions(isolate, info[1], author, color)) {
                return;
            }
        }
        if (!Send(v8pp::from_v8<std::string>(isolate, info[0]), author, color, MafiaNet::UNASSIGNED_RAKNET_GUID, true)) {
            isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "Chat.sendToAll: network peer unavailable")));
        }
    }

    void Chat::JS_SendToPlayer(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        v8::HandleScope hs(isolate);
        if (info.Length() < 2 || !info[1]->IsString()) {
            ThrowTypeError(isolate, "Chat.sendToPlayer: expected (player, text, opts?)");
            return;
        }
        // Bad argument (not a player) is the caller's bug — throw, mirroring Entity.setVisibleTo.
        auto *entity = v8pp::class_<Entity>::unwrap_object(isolate, info[0]);
        if (!entity) {
            ThrowTypeError(isolate, "Chat.sendToPlayer: expected a Player");
            return;
        }
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!entity->ResolveOwner(owner)) {
            isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "Chat.sendToPlayer: player has no owning connection")));
            return;
        }
        std::string author;
        uint32_t color = 0;
        if (info.Length() >= 3) {
            if (!ReadOptions(isolate, info[2], author, color)) {
                return;
            }
        }
        if (!Send(v8pp::from_v8<std::string>(isolate, info[1]), author, color, MafiaNet::ToGuid(owner), false)) {
            isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "Chat.sendToPlayer: network peer unavailable")));
        }
    }
} // namespace Framework::Scripting::Builtins
