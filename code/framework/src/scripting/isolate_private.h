/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "isolate_data.h"

#include <v8.h>

#include <cstring>
#include <type_traits>

namespace Framework::Scripting {
    // A private symbol of the API (v8::Private::ForApi), looked up once per isolate. V8 allocates and interns the
    // name and probes the isolate's symbol table on every ForApi call; this keeps what it answered for as long as
    // the isolate lives. One per name, made once (a static).
    class IsolatePrivate final {
      public:
        // `name` outlives the object: a literal.
        explicit IsolatePrivate(const char *name): _name(name) {}

        // With the isolate held and a handle scope open.
        v8::Local<v8::Private> Get(v8::Isolate *isolate) const {
            // An Eternal is the address of its slot in the isolate, which is what is kept. That is V8's layout and
            // not its API: the assert catches a change of size only, so read v8::Eternal again on every V8 bump.
            static_assert(sizeof(v8::Eternal<v8::Private>) == sizeof(void *) && std::is_trivially_copyable_v<v8::Eternal<v8::Private>>);
            v8::Eternal<v8::Private> kept;
            if (void *slot = _kept.Find(isolate)) {
                std::memcpy(static_cast<void *>(&kept), &slot, sizeof(slot));
                return kept.Get(isolate);
            }
            const v8::Local<v8::Private> key = v8::Private::ForApi(isolate, v8::String::NewFromUtf8(isolate, _name).ToLocalChecked());
            kept.Set(isolate, key);
            void *slot = nullptr;
            std::memcpy(&slot, static_cast<const void *>(&kept), sizeof(slot));
            _kept.SetForLife(isolate, slot);
            return key;
        }

      private:
        const char *_name;
        IsolateLocal<void> _kept;
    };
} // namespace Framework::Scripting
