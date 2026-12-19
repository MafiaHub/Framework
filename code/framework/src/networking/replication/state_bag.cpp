/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "state_bag.h"

#include "world.h"

#include <tuple>
#include <utility>

namespace Framework::Networking::Replication {

    void StateValue::Write(MafiaNet::BitStream &bs) const {
        bs.Write(static_cast<uint8_t>(type));
        switch (type) {
        case Type::Boolean: bs.Write(boolean); break;
        case Type::Number: bs.Write(number); break;
        case Type::String:
        case Type::Json: bs.WriteString(text); break;
        case Type::Null: break;
        }
    }

    bool StateValue::Read(MafiaNet::BitStream &bs) {
        uint8_t tag = 0;
        if (!bs.Read(tag)) {
            return false;
        }
        // An unknown tag degrades to Null instead of aliasing some other case.
        type = tag <= std::to_underlying(Type::Json) ? static_cast<Type>(tag) : Type::Null;
        switch (type) {
        case Type::Boolean: return bs.Read(boolean);
        case Type::Number: return bs.Read(number);
        case Type::String:
        case Type::Json: return bs.ReadString(text, StateBag::kMaxValueBytes);
        case Type::Null: break;
        }
        return true;
    }

    struct StateBagAccess {
        static std::map<std::string, StateBag::Entry> &Entries(StateBag &bag) {
            return bag._entries;
        }
        static const std::map<std::string, StateBag::Entry> &Entries(const StateBag &bag) {
            return bag._entries;
        }
    };

    namespace {
        void WriteValues(const std::map<std::string, StateValue> &values, MafiaNet::BitStream &out) {
            out.WriteCompressed(static_cast<uint16_t>(values.size()));
            for (const auto &[key, value] : values) {
                out.WriteString(key);
                value.Write(out);
            }
        }

        bool ReadValues(std::map<std::string, StateValue> &values, MafiaNet::BitStream &in) {
            uint16_t count = 0;
            if (!in.ReadCompressed(count) || count > StateBag::kMaxKeys) {
                return false;
            }
            for (uint16_t i = 0; i < count; ++i) {
                std::string key;
                StateValue value;
                if (!in.ReadString(key, StateBag::kMaxKeyLength) || key.empty() || !value.Read(in)) {
                    return false;
                }
                values.emplace(std::move(key), std::move(value));
            }
            return true;
        }

        template <typename T>
        MafiaNet::ecs::Codec ValuesCodec(const char *id) {
            return MafiaNet::ecs::Codec::Of<T>(
                [](const T &bag, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                    WriteValues(bag.values, out);
                },
                [](T &bag, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                    return ReadValues(bag.values, in);
                },
                id);
        }

        void Notify(flecs::entity entity, const std::string &key, const StateValue &value, const StateValue &previous, bool hadPrevious, bool removed) {
            const StateChangeSink *sink = entity.world().try_get<StateChangeSink>();
            if (sink == nullptr || !sink->notify) {
                return;
            }
            StateChange change;
            change.entity      = IdOf(entity);
            change.key         = key;
            change.value       = value;
            change.previous    = previous;
            change.hadPrevious = hadPrevious;
            change.removed     = removed;
            // Server writes come from game code; a client's come from the observers below, while flecs
            // holds the tables locked, so the handlers run once the world is let go of.
            if (entity.world().has<MafiaNet::ecs::Client>()) {
                World::WhenNoneHeld([notify = sink->notify, change = std::move(change)] {
                    notify(change);
                });
                return;
            }
            sink->notify(change);
        }

        // Server: rebuilds the projections whose audience the change touched. set<> on a projection
        // is what MafiaNet detects and replicates.
        void Project(flecs::entity entity, const StateBag &bag, StateScope touched) {
            if (touched == StateScope::Server) {
                return;
            }
            std::map<std::string, StateValue> values;
            for (const auto &[key, entry] : StateBagAccess::Entries(bag)) {
                if (entry.scope == touched) {
                    values.emplace(key, entry.value);
                }
            }
            if (touched == StateScope::Broadcast) {
                entity.set<PublicState>({std::move(values)});
            }
            else {
                entity.set<OwnerState>({std::move(values)});
            }
        }

        // Client: brings the bag in line with what the two projections now hold, reporting each
        // difference.
        void Reconcile(flecs::entity entity) {
            std::map<std::string, StateValue> received;
            if (const PublicState *pub = entity.try_get<PublicState>()) {
                received = pub->values;
            }
            if (const OwnerState *own = entity.try_get<OwnerState>()) {
                for (const auto &[key, value] : own->values) {
                    received.insert_or_assign(key, value);
                }
            }

            StateBag &bag = entity.ensure<StateBag>();
            auto &entries = StateBagAccess::Entries(bag);

            std::vector<std::pair<std::string, StateValue>> gone;
            for (auto it = entries.begin(); it != entries.end();) {
                if (!received.contains(it->first)) {
                    gone.emplace_back(it->first, it->second.value);
                    it = entries.erase(it);
                }
                else {
                    ++it;
                }
            }
            std::vector<std::tuple<std::string, StateValue, StateValue, bool>> changed;
            for (auto &[key, value] : received) {
                const auto it = entries.find(key);
                if (it == entries.end()) {
                    changed.emplace_back(key, value, StateValue {}, false);
                    entries.emplace(key, StateBag::Entry {value, StateScope::Broadcast});
                }
                else if (!(it->second.value == value)) {
                    changed.emplace_back(key, value, it->second.value, true);
                    it->second.value = value;
                }
            }

            for (const auto &[key, previous] : gone) {
                Notify(entity, key, StateValue {}, previous, true, true);
            }
            for (const auto &[key, value, previous, hadPrevious] : changed) {
                Notify(entity, key, value, previous, hadPrevious, false);
            }
        }
    } // namespace

    const char *StateBag::WriteResultToString(WriteResult result) {
        switch (result) {
        case WriteResult::Applied: return "applied";
        case WriteResult::Unchanged: return "unchanged";
        case WriteResult::KeyTooLong: return "key is longer than 64 characters";
        case WriteResult::ValueTooLarge: return "value is larger than 4096 bytes";
        case WriteResult::TooManyKeys: return "bag already holds 128 keys";
        case WriteResult::NotServer: return "state bags are written by the server";
        }
        return "unknown";
    }

    const StateValue *StateBag::Get(const std::string &key) const {
        const auto it = _entries.find(key);
        return it != _entries.end() ? &it->second.value : nullptr;
    }

    StateScope StateBag::ScopeOf(const std::string &key) const {
        const auto it = _entries.find(key);
        return it != _entries.end() ? it->second.scope : StateScope::Broadcast;
    }

    std::vector<std::string> StateBag::Keys() const {
        std::vector<std::string> keys;
        keys.reserve(_entries.size());
        for (const auto &[key, entry] : _entries) {
            keys.push_back(key);
        }
        return keys;
    }

    StateBag::WriteResult StateBag::Set(flecs::entity entity, const std::string &key, const StateValue &value, StateScope scope) {
        if (!entity.world().has<MafiaNet::ecs::Server>()) {
            return WriteResult::NotServer;
        }
        if (key.empty() || key.size() > kMaxKeyLength) {
            return WriteResult::KeyTooLong;
        }
        if (value.ByteSize() > kMaxValueBytes) {
            return WriteResult::ValueTooLarge;
        }

        StateBag &bag = entity.ensure<StateBag>();
        const auto it = bag._entries.find(key);
        if (it == bag._entries.end() && bag._entries.size() >= kMaxKeys) {
            return WriteResult::TooManyKeys;
        }

        StateValue previous;
        const bool hadPrevious   = it != bag._entries.end();
        StateScope previousScope = scope;
        if (hadPrevious) {
            if (it->second.value == value && it->second.scope == scope) {
                return WriteResult::Unchanged;
            }
            previous      = it->second.value;
            previousScope = it->second.scope;
        }

        bag._entries.insert_or_assign(key, Entry {value, scope});
        entity.modified<StateBag>();

        // A key that moved between audiences leaves the one it was in: rebuilding both drops it there.
        Project(entity, bag, scope);
        if (previousScope != scope) {
            Project(entity, bag, previousScope);
        }
        Notify(entity, key, value, previous, hadPrevious, false);
        return WriteResult::Applied;
    }

    bool StateBag::Remove(flecs::entity entity, const std::string &key) {
        if (!entity.world().has<MafiaNet::ecs::Server>()) {
            return false;
        }
        StateBag *bag = entity.try_get_mut<StateBag>();
        if (bag == nullptr) {
            return false;
        }
        const auto it = bag->_entries.find(key);
        if (it == bag->_entries.end()) {
            return false;
        }
        const StateValue previous = it->second.value;
        const StateScope scope    = it->second.scope;
        bag->_entries.erase(it);
        entity.modified<StateBag>();

        Project(entity, *bag, scope);
        Notify(entity, key, StateValue {}, previous, true, true);
        return true;
    }

    void RegisterStateBag(flecs::world &world) {
        world.component<StateChangeSink>().add(flecs::Singleton);
        // A projection brings the bag with it in the same move, so the observers below only assign to
        // a bag that exists rather than adding one while flecs holds the table locked.
        const flecs::entity bagComponent = world.component<StateBag>();
        world.component<PublicState>().set(MafiaNet::ecs::Replicate {}).set(ValuesCodec<PublicState>("fw.state.public")).add(flecs::With, bagComponent);
        world.component<OwnerState>().set(MafiaNet::ecs::Replicate {MafiaNet::ecs::Audience::Owner}).set(ValuesCodec<OwnerState>("fw.state.owner")).add(flecs::With, bagComponent);

        // Client: what the server sent becomes the bag. The server writes the bag itself.
        world.observer<const PublicState>("fw::StateBag::PublicReceived").event(flecs::OnSet).each([](flecs::entity entity, const PublicState &) {
            if (entity.world().has<MafiaNet::ecs::Client>()) {
                Reconcile(entity);
            }
        });
        world.observer<const OwnerState>("fw::StateBag::OwnerReceived").event(flecs::OnSet).each([](flecs::entity entity, const OwnerState &) {
            if (entity.world().has<MafiaNet::ecs::Client>()) {
                Reconcile(entity);
            }
        });
        // Ownership lost: the owner keys go with it. OnRemove runs before the component leaves, so the
        // reconcile is taken without it.
        world.observer<const OwnerState>("fw::StateBag::OwnerRevoked").event(flecs::OnRemove).each([](flecs::entity entity, const OwnerState &) {
            if (!entity.world().has<MafiaNet::ecs::Client>() || !entity.has<StateBag>()) {
                return;
            }
            const OwnerState *own = entity.try_get<OwnerState>();
            if (own == nullptr) {
                return;
            }
            auto &entries = StateBagAccess::Entries(entity.ensure<StateBag>());
            const PublicState *pub = entity.try_get<PublicState>();
            for (const auto &[key, value] : own->values) {
                const auto it = entries.find(key);
                if (it == entries.end()) {
                    continue;
                }
                if (pub != nullptr) {
                    const auto shown = pub->values.find(key);
                    if (shown != pub->values.end()) {
                        if (!(shown->second == it->second.value)) {
                            const StateValue previous = it->second.value;
                            it->second.value          = shown->second;
                            Notify(entity, key, shown->second, previous, true, false);
                        }
                        continue;
                    }
                }
                const StateValue previous = it->second.value;
                entries.erase(it);
                Notify(entity, key, StateValue {}, previous, true, true);
            }
        });
    }
} // namespace Framework::Networking::Replication
