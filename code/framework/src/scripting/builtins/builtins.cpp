/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "builtins.h"

#include "entity.h"
#include "player.h"
#include "state_bag.h"
#include "text_label.h"
#include "value_classes.h"
#include "wrapper_cache.h"

#include "../isolate_data.h"
#include "../value_transfer.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <optional>
#include <vector>

namespace Framework::Scripting::Builtins {
    namespace {
        // A value type crosses as its kind and its components, the doubles the script holds. One with a component
        // that is not a number is no value any more, and crosses as the plain object it is.
        // Under a name of the Framework's own: a transfer names the type it carries, and a project's host types,
        // which may well have a "Value", are looked up first.
        void RegisterValueTransfer() {
            ValueTransfer::RegisterScriptType(
                "Framework::ValueClasses",
                [](v8::Isolate *isolate, v8::Local<v8::Object> object, std::vector<uint8_t> &bytes) {
                    const std::optional<ValueClasses::Kind> kind = ValueClasses::KindOf(isolate, object);
                    double components[ValueClasses::kMaxComponents];
                    if (!kind || !ValueClasses::ReadForTransfer(isolate, object, *kind, components)) {
                        return false;
                    }
                    const size_t size = ValueClasses::ComponentCount(*kind) * sizeof(double);
                    bytes.resize(1 + size);
                    bytes[0] = static_cast<uint8_t>(*kind);
                    std::memcpy(bytes.data() + 1, components, size);
                    return true;
                },
                [](v8::Isolate *isolate, v8::Local<v8::Context>, const std::vector<uint8_t> &bytes) -> v8::MaybeLocal<v8::Value> {
                    if (bytes.empty() || bytes[0] >= ValueClasses::kKinds) {
                        isolate->ThrowException(v8::Exception::Error(v8::String::NewFromUtf8Literal(isolate, "Unknown value type")));
                        return {};
                    }
                    const ValueClasses::Kind kind = static_cast<ValueClasses::Kind>(bytes[0]);
                    double components[ValueClasses::kMaxComponents] {};
                    std::memcpy(components, bytes.data() + 1, std::min(bytes.size() - 1, ValueClasses::ComponentCount(kind) * sizeof(double)));
                    return ValueClasses::New(isolate, kind, components);
                });
        }

    } // namespace

    void RegisterTransferTypes() {
        // Once: registering again would move these after a project's handles, and the newest is tried first.
        static bool registered = false;
        if (registered) {
            return;
        }
        registered = true;

        RegisterValueTransfer();

        // Bases before the handles derived from them: the transfer tries the newest registration first.
        RegisterHandleTransfer<Entity>("Entity");
        RegisterHandleTransfer<Player>("Player");
        RegisterHandleTransfer<TextLabel>("TextLabel");
        RegisterHandleTransfer<StateBag>("StateBag");
    }

    void UnregisterAll(v8::Isolate *isolate) {
        Entity::UnregisterIsolate(isolate);
        StateBag::UnregisterIsolate(isolate);
        Player::UnregisterIsolate(isolate);
        TextLabel::UnregisterIsolate(isolate);

        // v8pp keeps its own per-isolate state: every class registry, the C++ objects they wrap, and the data of every
        // bound function. Weak callbacks do not run on disposal, so without this a stopped resource leaked all of it.
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        // The cached wrappers go first: v8pp frees the C++ handles behind them.
        WrapperCache::UnregisterIsolate(isolate);
        ValueClasses::Uninstall(isolate);
        v8pp::cleanup(isolate);
        // An isolate the Framework did not set up was given its block when it first kept something here.
        IsolateData::DetachForeign(isolate);
    }
} // namespace Framework::Scripting::Builtins
