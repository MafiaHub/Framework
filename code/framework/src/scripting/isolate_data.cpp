/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "isolate_data.h"

#include "logging/logger.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_set>

namespace Framework::Scripting {
    namespace {
        // The isolates that have a block, so one that is gone can be told from one that is not without reading it.
        struct Live {
            std::mutex mutex;
            std::unordered_set<v8::Isolate *> isolates;
        };

        Live &GetLive() {
            // Never destroyed: an isolate can be torn down after statics are.
            static Live *live = new Live();
            return *live;
        }

        IsolateData *Make(v8::Isolate *isolate) {
            auto *data = new IsolateData();
            isolate->SetData(kIsolateDataSlot, data);
            Live &live = GetLive();
            const std::lock_guard lock(live.mutex);
            live.isolates.insert(isolate);
            return data;
        }

        // With the mutex held, and nobody else inside the isolate.
        void Free(Live &live, v8::Isolate *isolate, IsolateData *data) {
            live.isolates.erase(isolate);
            isolate->SetData(kIsolateDataSlot, nullptr);
            delete data;
        }

        void Forget(v8::Isolate *isolate) {
            Live &live = GetLive();
            const std::lock_guard lock(live.mutex);
            live.isolates.erase(isolate);
        }
    } // namespace

    void IsolateData::Attach(v8::Isolate *isolate) {
        if (isolate->GetData(kIsolateDataSlot) != nullptr) {
            const auto logger = Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING);
            logger->critical("Isolate data slot {} is taken: the Framework keeps its state of an isolate there", kIsolateDataSlot);
            logger->flush();
            std::abort();
        }
        Make(isolate)->_attached = true;
    }

    std::unique_ptr<IsolateData> IsolateData::Detach(v8::Isolate *isolate) {
        Forget(isolate);
        return std::unique_ptr<IsolateData>(Find(isolate));
    }

    IsolateData &IsolateData::Ensure(v8::Isolate *isolate) {
        IsolateData *data = Find(isolate);
        return data != nullptr ? *data : *Make(isolate);
    }

    void IsolateData::DetachForeign(v8::Isolate *isolate) {
        Live &live = GetLive();
        const std::lock_guard lock(live.mutex);
        if (IsolateData *data = Find(isolate); data != nullptr && !data->_attached) {
            data->_letGo = true;
            if (data->Unkept()) {
                Free(live, isolate, data);
            }
        }
    }

    void IsolateData::IfAlive(v8::Isolate *isolate, fu2::function_view<void(IsolateData &)> use) {
        Live &live = GetLive();
        const std::lock_guard lock(live.mutex);
        // The set is by address: an isolate disposed without DetachForeign leaves its address here, and a new
        // isolate may be given it with nothing in its slot.
        if (!live.isolates.contains(isolate)) {
            return;
        }
        if (IsolateData *data = Find(isolate)) {
            use(*data);
            if (data->_letGo && data->Unkept()) {
                Free(live, isolate, data);
            }
        }
    }

    size_t IsolateData::NextKey() {
        static std::atomic<size_t> next {0};
        const size_t key = next.fetch_add(1, std::memory_order_relaxed);
        if (key >= kKeys) {
            // May run before main, when no logger is up.
            std::fprintf(stderr, "Framework: more than %zu IsolateLocal were made; raise IsolateData::kKeys\n", kKeys);
            std::abort();
        }
        return key;
    }
} // namespace Framework::Scripting
