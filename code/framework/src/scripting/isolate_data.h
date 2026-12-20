/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <v8.h>
#include <v8pp/config.hpp>

#include <function2/function2.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace Framework::Scripting {
    // The isolate data slot (v8::Isolate::SetData) the Framework keeps its own state of an isolate in. V8 has four;
    // v8pp is built to use V8PP_ISOLATE_DATA_SLOT and Node uses none. A mod that keeps data of its own in an isolate
    // the Framework runs takes another.
    inline constexpr uint32_t kIsolateDataSlot = 2;
    static_assert(kIsolateDataSlot != V8PP_ISOLATE_DATA_SLOT && kIsolateDataSlot < v8::internal::Internals::kNumIsolateDataSlots);

    // What the slot points to: one pointer per IsolateLocal. Read and written by the thread that holds the isolate.
    class IsolateData final {
      public:
        // Pointers kept in the block itself; an IsolateLocal made after that many is kept in a map.
        static constexpr size_t kInlineKeys = 64;

        // Null for an isolate nothing was ever set in. The caller is inside the isolate: this reads it.
        static IsolateData *Find(v8::Isolate *isolate) {
            return static_cast<IsolateData *>(isolate->GetData(kIsolateDataSlot));
        }

        // An isolate the Framework sets up, before anything is kept in it; aborts if the slot is taken. At its
        // teardown Detach hands the block over: the isolate still points to it, and code that runs while the isolate
        // is disposed still reads it, so it is freed once the isolate is gone. Both with the isolate the calling
        // thread's alone.
        static void Attach(v8::Isolate *isolate);
        [[nodiscard]] static std::unique_ptr<IsolateData> Detach(v8::Isolate *isolate);

        // The isolate's block, made on first use for one the Framework did not set up (a mod's own isolate that
        // wraps a Framework handle); DetachForeign frees such a block and leaves an attached one alone.
        static IsolateData &Ensure(v8::Isolate *isolate);
        static void DetachForeign(v8::Isolate *isolate);

        // Runs `use` on the isolate's block if the isolate still has one, whoever holds it: for taking back a
        // pointer from an isolate that may be gone, which its slot cannot be asked about.
        static void IfAlive(v8::Isolate *isolate, fu2::function_view<void(IsolateData &)> use);

        static size_t NextKey();

        void *Get(size_t key) const {
            if (key < kInlineKeys) {
                return _fixed[key];
            }
            const auto it = _more.find(key);
            return it != _more.end() ? it->second : nullptr;
        }

        void Set(size_t key, void *value) {
            if (key < kInlineKeys) {
                _fixed[key] = value;
            }
            else if (value != nullptr) {
                _more[key] = value;
            }
            else if (const auto it = _more.find(key); it != _more.end()) {
                it->second = nullptr;
            }
        }

      private:
        std::array<void *, kInlineKeys> _fixed {};
        std::unordered_map<size_t, void *> _more;
        bool _attached = false;
    };

    // isolate -> T*, kept in the isolate itself: a lookup is two loads, on any thread and whichever isolate the
    // thread asked about last. Not owning. One per kind of state, made once (a static): each takes a key for the
    // life of the process.
    //
    // Find reads the isolate, so its caller is inside it. Set is called there too. Erase may be called for an
    // isolate that is already gone, and then does nothing. (That holds for an isolate the Framework set up; a mod's own
    // isolate has to go through Builtins::UnregisterAll before it is disposed, or its address may come to name another.) Whoever has to ask about an isolate it is not inside (one
    // whose pointer it kept, which may have been disposed) keeps a guarded map of its own.
    template <typename T>
    class IsolateLocal final {
      public:
        IsolateLocal()                                = default;
        IsolateLocal(const IsolateLocal &)            = delete;
        IsolateLocal &operator=(const IsolateLocal &) = delete;

        T *Find(v8::Isolate *isolate) const {
            const IsolateData *data = IsolateData::Find(isolate);
            return data != nullptr ? static_cast<T *>(data->Get(_key)) : nullptr;
        }

        void Set(v8::Isolate *isolate, T *value) const {
            IsolateData::Ensure(isolate).Set(_key, value);
        }

        void Erase(v8::Isolate *isolate) const {
            IsolateData::IfAlive(isolate, [this](IsolateData &data) {
                data.Set(_key, nullptr);
            });
        }

        // Erases the entry if it is `value`.
        void Erase(v8::Isolate *isolate, const T *value) const {
            IsolateData::IfAlive(isolate, [this, value](IsolateData &data) {
                if (data.Get(_key) == value) {
                    data.Set(_key, nullptr);
                }
            });
        }

      private:
        const size_t _key = IsolateData::NextKey();
    };
} // namespace Framework::Scripting
