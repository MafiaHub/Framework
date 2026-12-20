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
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace Framework::Scripting {
    // The isolate data slot (v8::Isolate::SetData) the Framework keeps its own state of an isolate in. V8 has four;
    // v8pp is built to use V8PP_ISOLATE_DATA_SLOT and Node uses none. A mod that keeps data of its own in an isolate
    // the Framework runs takes another.
    inline constexpr uint32_t kIsolateDataSlot = 2;
    static_assert(kIsolateDataSlot != V8PP_ISOLATE_DATA_SLOT && kIsolateDataSlot < v8::internal::Internals::kNumIsolateDataSlots);

    // What the slot points to: one pointer per IsolateLocal. Read and written by the thread that holds the isolate,
    // and cleared (IsolateLocal::Erase) by whichever thread takes its pointer back, so each is an atomic.
    class IsolateData final {
      public:
        // How many IsolateLocal a process may make: each takes a key for good, and NextKey aborts past the last.
        // Counted per binary: two modules that each link the Framework statically and share an isolate would give
        // the same keys to different state.
        static constexpr size_t kKeys = 256;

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
        // wraps a Framework handle). Such a block belongs to what is kept in it: DetachForeign
        // (Builtins::UnregisterAll) lets it go, and it is freed there if nothing is kept in it any more, or else
        // when the last who kept something takes it back (Erase). An attached block is left alone. With the isolate
        // the calling thread's alone.
        static IsolateData &Ensure(v8::Isolate *isolate);
        static void DetachForeign(v8::Isolate *isolate);

        // Runs `use` on the isolate's block if the isolate still has one, whoever holds it: for taking back a
        // pointer from an isolate that may be gone, which its slot cannot be asked about. Frees a block that was
        // let go (DetachForeign) once `use` leaves nothing kept in it.
        static void IfAlive(v8::Isolate *isolate, fu2::function_view<void(IsolateData &)> use);

        static size_t NextKey();

        void *Get(size_t key) const {
            return _slots[key].load(std::memory_order_relaxed);
        }

        // What somebody takes back (Set to null) before the isolate goes; the block is kept for it until then.
        void Set(size_t key, void *value) {
            void *const previous = _slots[key].exchange(value, std::memory_order_relaxed);
            if ((previous == nullptr) != (value == nullptr)) {
                _kept.fetch_add(value != nullptr ? 1 : static_cast<size_t>(-1), std::memory_order_relaxed);
            }
        }

        // What dies with the isolate and nobody takes back: the block is not kept for it.
        void SetForLife(size_t key, void *value) {
            _slots[key].store(value, std::memory_order_relaxed);
        }

      private:
        bool Unkept() const {
            return _kept.load(std::memory_order_relaxed) == 0;
        }

        std::array<std::atomic<void *>, kKeys> _slots {};
        std::atomic<size_t> _kept {0};
        bool _attached = false;
        bool _letGo    = false;
    };

    // isolate -> T*, kept in the isolate itself: a lookup is two loads, on any thread and whichever isolate the
    // thread asked about last. Not owning. One per kind of state, made once (a static): each takes a key for the
    // life of the process.
    //
    // Find reads the isolate, so its caller is inside it. Set is called there too. Erase may be called from any
    // thread, and for an isolate that is already gone, where it does nothing. (That holds for an isolate the
    // Framework set up; a mod's own isolate has to go through Builtins::UnregisterAll before it is disposed, or its
    // address may come to name another, and whoever still keeps something in it then erases it with nobody inside
    // the isolate: the last Erase frees its block.) Whoever has to ask about an isolate it is not inside (one whose
    // pointer it kept, which may have been disposed) keeps a guarded map of its own.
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

        // For what dies with the isolate and is never erased (IsolateData::SetForLife).
        void SetForLife(v8::Isolate *isolate, T *value) const {
            IsolateData::Ensure(isolate).SetForLife(_key, value);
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
