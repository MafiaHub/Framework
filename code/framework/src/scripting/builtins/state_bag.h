/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../class_cache.h"

#include <networking/replication/replication_manager.h>
#include <networking/replication/state_bag.h>

#include <v8.h>
#include <v8pp/class.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace Framework::Scripting::Builtins {
    // Scripting handle for one entity's state bag, reached as `entity.state`.
    //
    // Holds the entity's replicated id rather than a pointer to the bag, for the same reason Entity does:
    // a handle kept across a destruction resolves to nothing instead of dangling. A method called on
    // a stale handle is a silent no-op, per the conventions in README.md.
    //
    // Not constructible from script: there is no bag without an entity to hang it on.
    class StateBag final {
      public:
        // Names the entity its id names now, as an Entity handle does (Entity::IncarnationOf).
        explicit StateBag(uint64_t networkId);
        StateBag(uint64_t networkId, std::optional<uint64_t> incarnation): _id(networkId), _incarnation(incarnation) {}

        uint64_t GetId() const {
            return _id;
        }
        std::optional<uint64_t> GetIncarnation() const {
            return _incarnation;
        }
        void SetIncarnation(std::optional<uint64_t> incarnation) {
            _incarnation = incarnation;
        }

        static v8pp::class_<StateBag> &GetClass(v8::Isolate *isolate);
        static v8::Local<v8::Object> NewInstance(v8::Isolate *isolate, uint64_t networkId);
        // The bag of the entity a handle names: its id and incarnation (Entity::GetIncarnation).
        static v8::Local<v8::Object> NewInstance(v8::Isolate *isolate, uint64_t networkId, std::optional<uint64_t> incarnation);
        static void UnregisterIsolate(v8::Isolate *isolate);
        // Drops every change subscription of a runtime that runs nothing any more. The isolate is entered.
        static void ForgetIsolate(v8::Isolate *isolate);

        // Drops the change subscriptions a stopping resource registered, mirroring
        // Events::CleanupResource. Without it a stopped resource's handler keeps running, and its
        // retained function keeps the resource's objects alive.
        static void CleanupResource(v8::Isolate *isolate, const std::string &resourceName);

        // Scalars map directly; anything else is serialized to JSON. Returns false with an exception
        // pending when the value cannot be represented — a cycle, chiefly.
        static bool ToStateValue(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> input, Networking::Replication::StateValue &out);

        // The reverse. Unparseable Json comes back as raw text rather than throwing, so a script
        // never has to guard a read.
        static v8::Local<v8::Value> FromStateValue(v8::Isolate *isolate, v8::Local<v8::Context> context, const Networking::Replication::StateValue &value);

      private:
        // The entity whose bag this is, held for the scope that keeps it; empty when it is gone.
        using Held = Networking::Replication::Ref<Networking::Replication::AnyEntity>;
        Held Resolve() const;

        // One live `onChange` registration: the script's function, the resource it belongs to so a
        // stop can drop it, and the replication-side handle to cancel.
        struct Subscription {
            v8::Global<v8::Function> callback;
            std::string resourceName;
            Networking::Replication::StateChangeHandle handle = Networking::Replication::kInvalidStateChangeHandle;
        };

        static void Unsubscribe(v8::Isolate *isolate, uint32_t id);

        // Calls one live subscription's handler with a change the filter already accepted.
        static void Dispatch(v8::Isolate *isolate, uint32_t id, const Networking::Replication::StateChange &change);

        // The live bag behind a call's receiver, or nullptr when the handle is stale or not a
        // StateBag at all. Both cases are a silent no-op, so callers need not tell them apart —
        // argument checks still run first, because a bad argument throws even on a dead receiver.
        static Held ResolveFrom(const v8::FunctionCallbackInfo<v8::Value> &info);

        uint64_t _id = 0;
        std::optional<uint64_t> _incarnation;
        inline static ClassCache<StateBag> _classes;
        // Every isolate's subscriptions in one table, which scripts change on their thread while a
        // change raised on another looks its listener up: under this mutex, never held while a
        // listener runs or the replication manager is called.
        inline static std::mutex _subscriptionsMutex;
        inline static std::unordered_map<v8::Isolate *, std::unordered_map<uint32_t, Subscription>> _subscriptions;
        inline static uint32_t _nextSubscriptionId = 0;
    };
} // namespace Framework::Scripting::Builtins
