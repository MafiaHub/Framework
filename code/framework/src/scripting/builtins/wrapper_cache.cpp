/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "wrapper_cache.h"

#include "../isolate_data.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Framework::Scripting::Builtins {
    namespace {
        constexpr size_t kFamilies = 2;

        struct Wrapper {
            v8::Global<v8::Object> object;
            // The request it last served (WrapperCache::Request).
            const void *as = nullptr;
            std::optional<uint64_t> incarnation;
        };

        struct IsolateWrappers {
            // The isolate's thread only: read and written with the isolate held.
            std::unordered_map<uint64_t, Wrapper> objects[kFamilies];

            // What Forget shares with that thread. `cached` is the ids `objects` has, so an entity nobody wrapped
            // here leaves nothing behind when it dies; `forgotten` is what the isolate drops when next asked.
            std::mutex mutex;
            std::unordered_set<uint64_t> cached;
            std::vector<uint64_t> forgotten;
            std::atomic<bool> hasForgotten {false};
        };

        // Never destroyed: an isolate disposed without being unregistered leaves handles that must not be reset
        // at exit.
        struct Registry {
            std::mutex mutex;
            std::unordered_map<v8::Isolate *, std::unique_ptr<IsolateWrappers>> owned;
            IsolateLocal<IsolateWrappers> byIsolate;
        };

        Registry &GetRegistry() {
            static Registry *registry = new Registry();
            return *registry;
        }

        IsolateWrappers &WrappersOf(v8::Isolate *isolate) {
            Registry &registry = GetRegistry();
            if (IsolateWrappers *found = registry.byIsolate.Find(isolate)) {
                return *found;
            }
            const std::lock_guard lock(registry.mutex);
            std::unique_ptr<IsolateWrappers> &slot = registry.owned[isolate];
            if (!slot) {
                slot = std::make_unique<IsolateWrappers>();
            }
            registry.byIsolate.Set(isolate, slot.get());
            return *slot;
        }

        void DropForgotten(IsolateWrappers &wrappers) {
            std::vector<uint64_t> forgotten;
            {
                const std::lock_guard lock(wrappers.mutex);
                forgotten.swap(wrappers.forgotten);
                wrappers.hasForgotten.store(false, std::memory_order_release);
            }
            for (const uint64_t id : forgotten) {
                for (auto &objects : wrappers.objects) {
                    objects.erase(id);
                }
            }
        }
    } // namespace

    v8::Local<v8::Value> WrapperCache::Get(v8::Isolate *isolate, Family family, uint64_t id, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make) {
        return Get(isolate, family, id, Request {}, fits, make);
    }

    v8::Local<v8::Value> WrapperCache::Get(v8::Isolate *isolate, Family family, uint64_t id, const Request &request, fu2::function_view<bool(v8::Local<v8::Object>)> fits, fu2::function_view<v8::Local<v8::Value>()> make) {
        IsolateWrappers &wrappers = WrappersOf(isolate);
        if (wrappers.hasForgotten.load(std::memory_order_acquire)) {
            DropForgotten(wrappers);
        }

        auto &objects = wrappers.objects[static_cast<size_t>(family)];
        if (const auto it = objects.find(id); it != objects.end()) {
            const v8::Local<v8::Object> cached = it->second.object.Get(isolate);
            // Trusted without unwrapping: a mod that destroys the handle behind a cached wrapper (v8pp destroy_object)
            // is given the dead wrapper again until the entity goes, and using it is v8pp's unwrap error.
            if (request.as != nullptr && it->second.as == request.as && it->second.incarnation == request.incarnation) {
                return cached;
            }
            if (fits(cached)) {
                // `fits` may have come back here for another entity, and for this one.
                if (const auto found = objects.find(id); found != objects.end() && found->second.object == cached) {
                    found->second.as          = request.as;
                    found->second.incarnation = request.incarnation;
                }
                return cached;
            }
        }

        // Noted before the object is made: an entity destroyed on another thread meanwhile is then forgotten after
        // it, not before.
        {
            const std::lock_guard lock(wrappers.mutex);
            wrappers.cached.insert(id);
        }
        // Not left noted when nothing came of it, unless an object made before is still there.
        const auto nothingMade = [&] {
            for (const auto &ofFamily : wrappers.objects) {
                if (ofFamily.contains(id)) {
                    return;
                }
            }
            const std::lock_guard lock(wrappers.mutex);
            wrappers.cached.erase(id);
        };
        // `make` may come back here for another entity, so nothing found above is kept across it.
        v8::Local<v8::Value> made;
        try {
            made = make();
        }
        catch (...) {
            nothingMade();
            throw;
        }
        if (made.IsEmpty() || !made->IsObject()) {
            nothingMade();
            return made;
        }
        // Forgotten while `make` ran, and `make` may have asked for another entity, which dropped what was forgotten
        // until then: kept now, nothing would drop it.
        {
            const std::lock_guard lock(wrappers.mutex);
            if (!wrappers.cached.contains(id)) {
                return made;
            }
        }
        // What `make` made has not been found fit for anything yet: the next request asks.
        Wrapper &wrapper = objects[id];
        wrapper.object.Reset(isolate, made.As<v8::Object>());
        wrapper.as = nullptr;
        return made;
    }

    void WrapperCache::Forget(uint64_t id) {
        Registry &registry = GetRegistry();
        const std::lock_guard lock(registry.mutex);
        for (const auto &[isolate, wrappers] : registry.owned) {
            const std::lock_guard guard(wrappers->mutex);
            if (wrappers->cached.erase(id) != 0) {
                wrappers->forgotten.push_back(id);
                wrappers->hasForgotten.store(true, std::memory_order_release);
            }
        }
    }

    size_t WrapperCache::Count(v8::Isolate *isolate) {
        IsolateWrappers &wrappers = WrappersOf(isolate);
        DropForgotten(wrappers);
        const std::lock_guard lock(wrappers.mutex);
        return wrappers.cached.size();
    }

    void WrapperCache::UnregisterIsolate(v8::Isolate *isolate) {
        Registry &registry = GetRegistry();
        std::unique_ptr<IsolateWrappers> dropped;
        {
            const std::lock_guard lock(registry.mutex);
            const auto it = registry.owned.find(isolate);
            if (it == registry.owned.end()) {
                return;
            }
            dropped = std::move(it->second);
            registry.owned.erase(it);
            registry.byIsolate.Erase(isolate);
        }
    }
} // namespace Framework::Scripting::Builtins
