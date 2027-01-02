/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "entity.h"

#include <networking/replication/nametag_state.h>

#include <v8.h>
#include <v8pp/class.hpp>
#include <v8pp/convert.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace Framework::Networking::RPC {
    struct ClientIdentity;
} // namespace Framework::Networking::RPC

namespace Framework::Scripting::Builtins {
    // A connection's player entity. Connection-level ops (kick, ...) live here, not on Entity, so
    // they stay off non-player entities. Mods derive via inherit<Player>().
    class Player: public Entity {
      public:
        Player(uint64_t networkId): Entity(networkId) {}

        // Server-only; a no-op on the client (see NetworkPeer::KickPlayer).
        void Kick(const std::string &reason);

        // Send a named event to this player's client, received there as Events.on(name, data).
        // Server-only; payloadJson is JSON.parsed on the client (pass JSON text, empty = no data).
        void Emit(const std::string &eventName, const std::string &payloadJson);

        // The account the player proved when they connected (networking/account_key.h): the one
        // identifier a script may key ownership or permissions on. Server-only; empty when gone.
        std::string GetAccountId() const;

        // Client-announced identity (RPC::ClientIdentity). Server-only, unverified; empty when absent.
        std::string GetSteamId() const;
        std::string GetEpicId() const;
        std::string GetDiscordId() const;
        std::string GetDiscordName() const;
        std::string GetHardwareId() const;
        std::string GetLanguage() const;

        // Connection's average round-trip time in ms. Server-only; -1 when unavailable.
        int GetPing() const;

        // Connection's remote IP address (no port). Server-only; empty when unavailable.
        std::string GetAddress() const;

        // Nametag over this player's avatar (games whose entity carries a NametagState). The setters
        // are server-only and write the server's copy, which every other client replicates.
        void SetNametagVisible(bool visible);
        bool IsNametagVisible() const;
        void SetNametagHealthVisible(bool visible);
        bool IsNametagHealthVisible() const;

        // Empty restores the game's own label.
        void SetNametagText(const std::string &text);
        std::string GetNametagText() const;

        // Packed 0xAARRGGBB.
        void SetNametagColor(uint32_t color);
        uint32_t GetNametagColor() const;

        std::string ToString() const override;

        static v8pp::class_<Player> &GetClass(v8::Isolate *isolate);

        // The player's one object in the isolate, for a player object something else makes (a game's
        // WrapScriptPlayer): the cached one when `make` made it, or would make one of its class (asked once,
        // for an object another wrap cached, such as a collection's); what `make` returns otherwise, in its
        // place. A game with two script classes for one player (what `make` makes, and what a collection or
        // Entity::Wrap<T> makes) has the two replace each other's object each time one follows the other, so a
        // script sees a new object and loses what it set on the last: wrap a player as one class everywhere.
        static v8::Local<v8::Value> WrapPlayer(v8::Isolate *isolate, uint64_t networkId, fu2::function_view<v8::Local<v8::Value>()> make);

        // Publish the Player constructor on a target object, like Entity::Register /
        // TextLabel::Register. Games opt in; the framework itself exposes Player lazily
        // through GetClass (see integrations/server/instance.cpp).
        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);

        static void UnregisterIsolate(v8::Isolate *isolate);

      protected:
        // A copy: the connection it describes may close while the caller reads it.
        std::optional<Networking::RPC::ClientIdentity> ResolveIdentity() const;

        // The connection the player stands for: the avatar's player (Avatar), else the entity's
        // owner. False when the handle is stale.
        bool ResolveConnection(MafiaNet::PeerGuid &guid) const;

        // A copy of the entity's nametag, nullopt when the handle is stale or it carries none.
        std::optional<Networking::Replication::NametagState> ReadNametag() const;
        // Server-only: edits the nametag in place and marks it changed so it replicates. Nothing
        // when the entity carries none.
        template <typename Fn>
        void EditNametag(Fn &&fn);
        void SetNametagComponent(Networking::Replication::NametagComponent component, bool enabled);
        bool HasNametagComponent(Networking::Replication::NametagComponent component) const;

        inline static ClassCache<Player> _classes;
    };
} // namespace Framework::Scripting::Builtins
