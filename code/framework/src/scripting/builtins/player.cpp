/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "player.h"
#include "../isolate_private.h"
#include "../scripting_catalog.h"

#include <core_modules.h>
#include <fmt/format.h>
#include <integrations/shared/rpc/emit_script_event.h>
#include <networking/account_key.h>
#include <networking/network_peer.h>
#include <networking/replication/nametag_state.h>
#include <networking/rpc/client_identity.h>
#include <utils/string_utils.h>

#include <sstream>
#include <stdexcept>

namespace Framework::Scripting::Builtins {
    void Player::Kick(const std::string &reason) {
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!ResolveConnection(owner)) {
            return;
        }
        auto *peer = CoreModules::GetNetworkPeer();
        if (!peer) {
            return;
        }
        peer->KickPlayer(MafiaNet::ToGuid(owner), reason.empty() ? Networking::DisconnectionReason::KICKED : Networking::DisconnectionReason::KICKED_CUSTOM, reason);
    }

    void Player::Emit(const std::string &eventName, const std::string &payloadJson) {
        if (eventName.empty()) {
            return;
        }
        using EmitScriptEvent = Framework::Integrations::Shared::RPC::EmitScriptEvent;
        if (!EmitScriptEvent::Fits(eventName, payloadJson)) {
            throw std::length_error(fmt::format("Player.emit: event '{}' is too large to send ({} byte name, {} byte payload; the limits are {} and {})", eventName.substr(0, 64), eventName.size(), payloadJson.size(), EmitScriptEvent::kMaxNameBytes, EmitScriptEvent::kMaxPayloadBytes));
        }
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!ResolveConnection(owner)) {
            return;
        }
        auto *peer = CoreModules::GetNetworkPeer();
        if (!peer) {
            return;
        }
        Framework::Integrations::Shared::RPC::EmitScriptEvent ev;
        ev.FromParameters(eventName, payloadJson);
        peer->SendRPC(ev, MafiaNet::ToGuid(owner));
    }

    std::string Player::GetAccountId() const {
        const auto identity = ResolveIdentity();
        return identity ? Networking::AccountIdOf(identity->publicKey) : "";
    }

    std::string Player::GetSteamId() const {
        const auto identity = ResolveIdentity();
        return identity ? identity->steamId : "";
    }

    std::string Player::GetEpicId() const {
        const auto identity = ResolveIdentity();
        return identity ? identity->epicId : "";
    }

    std::string Player::GetDiscordId() const {
        const auto identity = ResolveIdentity();
        return identity ? identity->discordId : "";
    }

    std::string Player::GetDiscordName() const {
        const auto identity = ResolveIdentity();
        return identity ? identity->discordName : "";
    }

    std::string Player::GetHardwareId() const {
        const auto identity = ResolveIdentity();
        return identity ? identity->hardwareId : "";
    }

    std::string Player::GetLanguage() const {
        const auto identity = ResolveIdentity();
        return identity ? identity->language : "";
    }

    int Player::GetPing() const {
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!ResolveConnection(owner)) {
            return -1;
        }
        auto *peer = CoreModules::GetNetworkPeer();
        return peer ? peer->GetPing(MafiaNet::ToGuid(owner)) : -1;
    }

    std::string Player::GetAddress() const {
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!ResolveConnection(owner)) {
            return "";
        }
        auto *peer = CoreModules::GetNetworkPeer();
        return peer ? peer->GetAddress(MafiaNet::ToGuid(owner)) : "";
    }

    bool Player::ResolveConnection(MafiaNet::PeerGuid &guid) const {
        const auto e = Resolve();
        if (!e) {
            return false;
        }
        if (const auto *avatar = e.Get<Networking::Replication::Avatar>()) {
            guid = avatar->player;
            return true;
        }
        const auto *ownership = e.Get<Networking::Replication::Ownership>();
        guid                  = ownership != nullptr ? ownership->owner : MafiaNet::UNASSIGNED_PEER_GUID;
        return true;
    }

    std::optional<Networking::Replication::NametagState> Player::ReadNametag() const {
        const auto e = Resolve();
        const auto *state = e ? e.Get<Networking::Replication::NametagState>() : nullptr;
        return state != nullptr ? std::optional<Networking::Replication::NametagState>(*state) : std::nullopt;
    }

    template <typename Fn>
    void Player::EditNametag(Fn &&fn) {
        // Server-only, like Kick: the component is server-written, so a client write would never leave it.
        if (CoreModules::GetClientInstance()) {
            return;
        }
        auto e = Resolve();
        if (e && e.Has<Networking::Replication::NametagState>()) {
            e.Modify<Networking::Replication::NametagState>(std::forward<Fn>(fn));
        }
    }

    void Player::SetNametagComponent(Networking::Replication::NametagComponent component, bool enabled) {
        EditNametag([&](Networking::Replication::NametagState &state) {
            state.Set(component, enabled);
        });
    }

    bool Player::HasNametagComponent(Networking::Replication::NametagComponent component) const {
        const auto state = ReadNametag();
        return state && state->Has(component);
    }

    void Player::SetNametagVisible(bool visible) {
        SetNametagComponent(Networking::Replication::NametagComponent::Name, visible);
    }

    bool Player::IsNametagVisible() const {
        return HasNametagComponent(Networking::Replication::NametagComponent::Name);
    }

    void Player::SetNametagHealthVisible(bool visible) {
        SetNametagComponent(Networking::Replication::NametagComponent::Health, visible);
    }

    bool Player::IsNametagHealthVisible() const {
        return HasNametagComponent(Networking::Replication::NametagComponent::Health);
    }

    void Player::SetNametagText(const std::string &text) {
        EditNametag([&](Networking::Replication::NametagState &state) {
            state.text = text;
            Utils::StringUtils::TruncateUtf8(state.text, Networking::Replication::NametagState::kMaxTextBytes);
        });
    }

    std::string Player::GetNametagText() const {
        const auto state = ReadNametag();
        return state ? state->text : "";
    }

    void Player::SetNametagColor(uint32_t color) {
        EditNametag([&](Networking::Replication::NametagState &state) {
            state.color = color;
        });
    }

    uint32_t Player::GetNametagColor() const {
        const auto state = ReadNametag();
        return state ? state->color : 0xFFFFFFFF;
    }

    std::string Player::ToString() const {
        std::ostringstream ss;
        ss << "Player{ id: " << _id << " }";
        return ss.str();
    }

    v8::Local<v8::Value> Player::WrapPlayer(v8::Isolate *isolate, uint64_t networkId, fu2::function_view<v8::Local<v8::Value>()> make) {
        std::optional<uint64_t> incarnation;
        if (!NamesEntity(networkId, incarnation)) {
            return make();
        }
        // What `make` made, or was found to make, carries this: an Entity handle of the player without it may be
        // of another class (the plain Entity an entityStateChange was given).
        static const IsolatePrivate madeAsPlayerKey("fw::ScriptPlayer");
        const v8::Local<v8::Private> madeAsPlayer = madeAsPlayerKey.Get(isolate);
        const v8::Local<v8::Context> context      = isolate->GetCurrentContext();
        // The player of this id as it is now, which the cache gives again without asking while that is what it
        // last gave. An object that could not be marked is asked about again, so it is not remembered as one.
        static char asPlayer = 0;
        WrapperCache::Request request {&asPlayer, incarnation};
        const auto mark = [&](v8::Local<v8::Value> player) {
            if (!player.IsEmpty() && player->IsObject() && !player.As<v8::Object>()->SetPrivate(context, madeAsPlayer, v8::True(isolate)).FromMaybe(false)) {
                request.as = nullptr;
            }
        };
        bool asked = false;
        v8::Local<v8::Value> answer;
        return GetCached(
            isolate, WrapperCache::Family::Entity, networkId, request,
            [&](v8::Local<v8::Object> cached) {
                if (!IsWrapperOf(isolate, cached, networkId, incarnation)) {
                    return false;
                }
                if (cached->HasPrivate(context, madeAsPlayer).FromMaybe(false)) {
                    return true;
                }
                asked  = true;
                answer = make();
                if (answer.IsEmpty() || !answer->IsObject() || !answer.As<v8::Object>()->GetPrototypeV2()->StrictEquals(cached->GetPrototypeV2())) {
                    return false;
                }
                mark(cached);
                return true;
            },
            [&]() {
                const v8::Local<v8::Value> player = asked ? answer : make();
                mark(player);
                return player;
            });
    }

    v8pp::class_<Player> &Player::GetClass(v8::Isolate *isolate) {
        return _classes.Get(isolate, [isolate]() {
            // v8pp inherit<Entity> requires Entity registered first.
            Entity::GetClass(isolate);

            auto cls = std::make_unique<v8pp::class_<Player>>(isolate, GetScriptingCatalog(isolate), "Player", "Framework-owned base handle for a connected player, extended by each game or mod.");
            cls->auto_wrap_objects(true);
            cls->inherit<Entity>()
                .ctor<uint64_t>(v8pp::metadata::docs("void", {v8pp::metadata::param("id", "number", false, "Network entity identifier.")}, "Creates a wrapper for an existing connected player with this ID; it does not connect or spawn a player."),
                    &Entity::ConstructFromScript<Player>)
                .function("toString", &Player::ToString, v8pp::metadata::docs("string", {}, "Formats this player handle for logging and debugging.", "Text containing the player's network entity ID."))
                .function("isNametagVisible", &Player::IsNametagVisible, v8pp::metadata::docs("boolean", {}, "Checks whether this player's nametag is shown to other players.", "True unless the nametag was hidden; false also when this game has no nametags."))
                .function("isNametagHealthVisible", &Player::IsNametagHealthVisible, v8pp::metadata::docs("boolean", {}, "Checks whether the health bar under this player's nametag is shown.", "True unless the health bar was hidden; false also when this game has no nametags."))
                .function("getNametagText", &Player::GetNametagText, v8pp::metadata::docs("string", {}, "Reads this player's nametag text override.", "The override, or an empty string when the player's own name is drawn."))
                .function("getNametagColor", &Player::GetNametagColor, v8pp::metadata::docs("number", {}, "Reads this player's nametag color.", "Packed 0xAARRGGBB color; opaque white when untinted."));

            // Connection-level surface; NetworkPeer implements it only in NetworkServer. The getters above
            // stay on both sides, they read the replica.
            if (!IsClientScripting(isolate)) {
                cls->function("kick", &Player::Kick, v8pp::metadata::docs("void", {v8pp::metadata::param("reason", "string", true, "Optional reason shown to the disconnected player; omitting it uses the generic kicked reason.")}, "Disconnects this player from the server."));
                cls->function("emit", &Player::Emit,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("eventName", "string", false, "Client event name."), v8pp::metadata::param("payloadJson", "string", true, "Optional JSON payload forwarded verbatim to the owning client, at most 1 MiB.")},
                        "Emits a named script event to this player's client connection. Throws when the name is over 1 KiB or the payload over 1 MiB."));
                cls->function("getIP", &Player::GetAddress, v8pp::metadata::docs("string", {}, "Returns this player's current remote network address.", "Address string, or an empty string when the player or peer is unavailable."));
                cls->function("setNametagVisible", &Player::SetNametagVisible,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("visible", "boolean", false, "True to show this player's nametag to everyone, false to hide it.")},
                        "Shows or hides the name over this player's head for every other player. The health bar has its own switch, and each player can still hide all nametags locally."));
                cls->function("setNametagHealthVisible", &Player::SetNametagHealthVisible,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("visible", "boolean", false, "True to show the health bar under this player's name, false to hide it.")}, "Shows or hides the health bar under this player's nametag, leaving the name itself alone."));
                cls->function("setNametagText", &Player::SetNametagText,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("text", "string", true, "Text to show instead of the player's name, cut to 64 bytes; empty or omitted restores the name.")}, "Overrides the text drawn on this player's nametag."));
                cls->function("setNametagColor", &Player::SetNametagColor, v8pp::metadata::docs("void", {v8pp::metadata::param("color", "number", false, "Packed 0xAARRGGBB color.")}, "Tints the text on this player's nametag."));
                cls->property("accountId", &Player::GetAccountId,
                    v8pp::metadata::property_docs("string", "The account this player proved when they connected: 32 hex characters, the same on every server and in every session, that no other client can claim. Key saved data, ownership, bans and permissions on it. "
                                                            "It stands for a key the player's client keeps on their computer, so a player who loses that file starts a new account. Empty once the player has left."));
                cls->property("steamId", &Player::GetSteamId,
                    v8pp::metadata::property_docs("string",
                        "Steam identifier, or an empty string when unavailable. Reported by the player's client and not verified: a modified client can send anyone's. Show it or log it; never key ownership, bans or permissions on it, which is what `accountId` is for."));
                cls->property("epicId", &Player::GetEpicId,
                    v8pp::metadata::property_docs("string",
                        "Epic Games account identifier, or an empty string when unavailable. Reported by the player's client and not verified: a modified client can send anyone's. Show it or log it; never key ownership, bans or permissions on it, which is what `accountId` is for."));
                cls->property("discordId", &Player::GetDiscordId,
                    v8pp::metadata::property_docs("string",
                        "Discord identifier, or an empty string when unavailable. Reported by the player's client and not verified: a modified client can send anyone's. Show it or log it; never key ownership, bans or permissions on it, which is what `accountId` is for. Discord ids are public."));
                cls->property("discordName", &Player::GetDiscordName,
                    v8pp::metadata::property_docs("string",
                        "Discord username, or an empty string when unavailable. Reported by the player's client and not verified: a modified client can send anyone's. Show it or log it; never key ownership, bans or permissions on it, which is what `accountId` is for."));
                cls->property("hardwareId", &Player::GetHardwareId,
                    v8pp::metadata::property_docs("string",
                        "Framework hardware identifier, or an empty string when unavailable. Reported by the player's client and not verified: a modified client can send anyone's. Show it or log it; never key ownership, bans or permissions on it, which is what `accountId` is for."));
                cls->property("language", &Player::GetLanguage,
                    v8pp::metadata::property_docs("string",
                        "The language this player's game runs in, as a BCP 47 tag such as `en`, `fr` or `pt-BR`, or an empty string when unavailable. Reported by the player's client as they connected, so it does not change while they play. Only its shape is checked: compare it with the languages you have, and check it before you hand it to `Intl`, which throws on a tag it does not accept."));
                cls->property("ping", &Player::GetPing, v8pp::metadata::property_docs("number", "Current round-trip latency in milliseconds, or -1 when unavailable."));
                cls->property("ip", &Player::GetAddress, v8pp::metadata::property_docs("string", "Current remote network address, or an empty string when unavailable."));
            }

            return cls;
        });
    }

    std::optional<Networking::RPC::ClientIdentity> Player::ResolveIdentity() const {
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!ResolveConnection(owner)) {
            return std::nullopt;
        }
        auto *peer = CoreModules::GetNetworkPeer();
        return peer ? peer->GetPeerIdentity(MafiaNet::ToGuid(owner)) : std::nullopt;
    }

    void Player::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        v8pp::class_<Player> &cls = GetClass(isolate);
        auto ctx                  = isolate->GetCurrentContext();
        global->Set(ctx, v8pp::to_v8(isolate, "Player"), cls.js_function_template()->GetFunction(ctx).ToLocalChecked()).Check();
    }

    void Player::UnregisterIsolate(v8::Isolate *isolate) {
        _classes.Unregister(isolate);
    }
} // namespace Framework::Scripting::Builtins
