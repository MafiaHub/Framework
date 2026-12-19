/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "components.h"

#include <mafianet/bit_stream.h>

#include <flecs.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Framework::Networking::Replication {
    // One value in a state bag. Scalars stay native so C++ reads them without parsing; the scripting
    // layer serializes anything structured to JSON and stores it as Json, so the wire format never
    // needs to know a game's shapes.
    struct StateValue {
        enum class Type : uint8_t {
            Null = 0,
            Boolean,
            Number,
            String,
            Json,
        };

        Type type     = Type::Null;
        bool boolean  = false;
        double number = 0.0;
        std::string text; // String payload, or the JSON document when type is Json.

        bool operator==(const StateValue &) const = default;

        void Write(MafiaNet::BitStream &bs) const;
        // False on a malformed stream.
        bool Read(MafiaNet::BitStream &bs);

        // Only the text varies; the tag and scalars are fixed width.
        size_t ByteSize() const {
            return text.size();
        }
    };

    // Who a key reaches.
    enum class StateScope : uint8_t {
        Broadcast = 0, // every client that sees the entity (the default)
        Owner,         // only the entity's owning client
        Server,        // never leaves the server; script-side storage at zero wire cost
    };

    // Which changes a subscription wants. A zero entity matches any entity, an empty key any key.
    struct StateChangeFilter {
        EntityId entity = 0;
        std::string key;
    };

    struct StateChange {
        // The entity whose bag changed (its EntityId, the network id both peers share).
        EntityId entity = 0;
        std::string key;
        StateValue value;
        StateValue previous;
        // Null is a value a script may store, so "was null" and "was not set" cannot be told apart
        // from `previous` alone.
        bool hadPrevious = false;
        bool removed     = false;
    };

    // The replicated projections of a bag: the server rebuilds them from StateBag on every write,
    // and MafiaNet replicates them as components (PublicState to every client that sees the entity,
    // OwnerState with ecs::Audience::Owner), so a key inherits interest, visibility and ownership
    // with nothing of its own. Read StateBag instead; these are the wire.
    struct PublicState {
        std::map<std::string, StateValue> values;
    };
    struct OwnerState {
        std::map<std::string, StateValue> values;
    };

    // An entity's arbitrary key/value state. A component on every replicated entity: on the server
    // the authoritative bag with scopes; on a client what it was sent of it (every key reads as
    // Broadcast there).
    class StateBag final {
      public:
        struct Entry {
            StateValue value;
            StateScope scope = StateScope::Broadcast;
        };

        // Every write crosses the network to every viewer of the entity, so an unbounded bag is a
        // denial of service one careless resource away. Raising a limit later is safe; lowering one
        // breaks live gamemodes.
        static constexpr size_t kMaxKeyLength  = 64;
        static constexpr size_t kMaxValueBytes = 4096;
        static constexpr size_t kMaxKeys       = 128;

        enum class WriteResult : uint8_t {
            Applied = 0,
            Unchanged, // Same value and scope already stored; nothing sent, nothing notified.
            KeyTooLong,
            ValueTooLarge,
            TooManyKeys,
            NotServer, // Written on a client, which only receives bags.
        };

        static const char *WriteResultToString(WriteResult result);

        const StateValue *Get(const std::string &key) const;
        bool Has(const std::string &key) const {
            return Get(key) != nullptr;
        }
        StateScope ScopeOf(const std::string &key) const;
        // Sorted: scripts enumerate this.
        std::vector<std::string> Keys() const;
        size_t Size() const {
            return _entries.size();
        }
        bool Empty() const {
            return _entries.empty();
        }

        // Server: writes a key of `entity`'s bag, updates the replicated projections and raises the
        // change notification at once, so a script observes its own write in the tick it made it.
        // The caller holds the entity for writing (World::Write).
        static WriteResult Set(flecs::entity entity, const std::string &key, const StateValue &value, StateScope scope = StateScope::Broadcast);
        static bool Remove(flecs::entity entity, const std::string &key);

      private:
        friend struct StateBagAccess;
        std::map<std::string, Entry> _entries;
    };

    // World singleton: where bag changes are reported (ReplicationManager sets it). The server
    // reports on write, a client on apply.
    struct StateChangeSink {
        std::function<void(const StateChange &)> notify;
    };

    // Registers the bag's components, codecs and (on clients) the observers that turn received
    // projections into StateBag changes. Called by FrameworkProtocol.
    void RegisterStateBag(flecs::world &world);
} // namespace Framework::Networking::Replication
