/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <function2/function2.hpp>
#include <v8.h>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace Framework::Scripting::Builtins {
    // The script object the Framework hands out for an entity, one per isolate, so that a script meets the same
    // object each time it is given the same entity: `a === b`, and a property it set is still there. Held strongly
    // until the entity is forgotten (destroyed on a server, streamed out on a client) or the isolate is
    // unregistered. An object a mod builds itself with import_external is not in here, and neither is what
    // `new Entity(id)` makes in a script.
    class WrapperCache final {
      public:
        // An entity's own wrapper, and its `state`. One object of each per id.
        enum class Family : uint8_t {
            Entity,
            StateBag
        };

        // The cached object for (family, id) in `isolate`, or what `make` returns, cached. `fits` says
        // whether a cached object can stand for this request (right class, right incarnation); one that does not
        // is replaced, and scripts that kept it keep a working object. What `make` returns is cached only if it
        // is an object; `make` may throw, and nothing is cached then. It does not ask whether the entity exists: the
        // callers that know entities do (Entity::Wrap), since an object cached after its entity went is never
        // forgotten. Called with the isolate held and a handle
        // scope open.
        static v8::Local<v8::Value> Get(v8::Isolate *isolate, Family family, uint64_t id, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make);

        // What a caller asks the object to be, so that asking for the same again needs no `fits`: `as` is any
        // address that stands for the class asked for, `incarnation` the entity the id names now. Null `as` says
        // nothing, and `fits` is asked each time.
        struct Request {
            const void *as = nullptr;
            std::optional<uint64_t> incarnation;
        };

        // The same, remembering the request `fits` last accepted the object for: a cached object is given without
        // asking `fits` when the request is that one again, and `fits` decides for any other (a derived class's
        // object serving a request for its base, an object just made). `request` is read after `fits` returns, so
        // it may still clear `as`.
        static v8::Local<v8::Value> Get(v8::Isolate *isolate, Family family, uint64_t id, const Request &request, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make);

        // Drops both objects of `id` in every isolate. From any thread, with or without a world held: it enters
        // no isolate, each one lets go of its handles when it is next asked for an object.
        static void Forget(uint64_t id);

        // How many entities the isolate has something cached for. With the isolate held; for tests.
        static size_t Count(v8::Isolate *isolate);

        // Drops everything cached for the isolate. With the isolate the calling thread's, before it is disposed and
        // before v8pp's own cleanup; also when a handle class of the isolate is dropped or replaced (ClassCache),
        // whose objects are dead from then on.
        static void UnregisterIsolate(v8::Isolate *isolate);
    };
} // namespace Framework::Scripting::Builtins
