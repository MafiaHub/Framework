/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "scripting/isolate_data.h"
#include "scripting/isolate_private.h"
#include "scripting/node_engine.h"
#include "scripting/node_runtime.h"

#include <memory>
#include <string>

namespace IsolateDataTest {
    // Two runtimes of an engine, as two resources have.
    struct Pair {
        Framework::Scripting::NodeEngine engine;
        std::unique_ptr<Framework::Scripting::NodeRuntime> first;
        std::unique_ptr<Framework::Scripting::NodeRuntime> second;

        Pair() {
            engine.Init();
            std::string error;
            first  = engine.CreateRuntime(error);
            second = engine.CreateRuntime(error);
        }

        ~Pair() {
            first.reset();
            second.reset();
            engine.Shutdown();
        }
    };

    inline Framework::Scripting::IsolateLocal<int> &Numbers() {
        static Framework::Scripting::IsolateLocal<int> numbers;
        return numbers;
    }

    inline Framework::Scripting::IsolateLocal<int> &Others() {
        static Framework::Scripting::IsolateLocal<int> others;
        return others;
    }
} // namespace IsolateDataTest

MODULE(isolate_data, {
    IT("gives every isolate the Framework sets up a block in its slot, apart from v8pp's", {
        IsolateDataTest::Pair pair;
        v8::Isolate *isolate = pair.first->GetIsolate();
        const v8::Locker locker(isolate);

        NEQUALS(Framework::Scripting::IsolateData::Find(isolate), static_cast<Framework::Scripting::IsolateData *>(nullptr));
        EQUALS(isolate->GetData(Framework::Scripting::kIsolateDataSlot), static_cast<void *>(Framework::Scripting::IsolateData::Find(isolate)));
        NEQUALS(static_cast<uint32_t>(V8PP_ISOLATE_DATA_SLOT), Framework::Scripting::kIsolateDataSlot);
    });

    IT("answers for each isolate what was set in it, asked in turn", {
        IsolateDataTest::Pair pair;
        v8::Isolate *first  = pair.first->GetIsolate();
        v8::Isolate *second = pair.second->GetIsolate();
        const v8::Locker firstLocker(first);
        const v8::Locker secondLocker(second);
        int one = 1;
        int two = 2;

        EQUALS(IsolateDataTest::Numbers().Find(first), static_cast<int *>(nullptr));
        IsolateDataTest::Numbers().Set(first, &one);
        IsolateDataTest::Numbers().Set(second, &two);
        for (int i = 0; i < 4; ++i) {
            EQUALS(IsolateDataTest::Numbers().Find(first), &one);
            EQUALS(IsolateDataTest::Numbers().Find(second), &two);
        }
        EQUALS(IsolateDataTest::Others().Find(first), static_cast<int *>(nullptr));

        IsolateDataTest::Numbers().Erase(first);
        EQUALS(IsolateDataTest::Numbers().Find(first), static_cast<int *>(nullptr));
        EQUALS(IsolateDataTest::Numbers().Find(second), &two);
        IsolateDataTest::Numbers().Erase(second);
    });

    IT("erases an entry only if it is the one named, when one is named", {
        IsolateDataTest::Pair pair;
        v8::Isolate *isolate = pair.first->GetIsolate();
        const v8::Locker locker(isolate);
        int kept  = 1;
        int other = 2;

        IsolateDataTest::Numbers().Set(isolate, &kept);
        IsolateDataTest::Numbers().Erase(isolate, &other);
        EQUALS(IsolateDataTest::Numbers().Find(isolate), &kept);
        IsolateDataTest::Numbers().Erase(isolate, &kept);
        EQUALS(IsolateDataTest::Numbers().Find(isolate), static_cast<int *>(nullptr));
    });

    IT("erases nothing in an isolate that is gone", {
        IsolateDataTest::Pair pair;
        v8::Isolate *isolate = pair.first->GetIsolate();
        int value            = 1;
        {
            const v8::Locker locker(isolate);
            IsolateDataTest::Numbers().Set(isolate, &value);
        }
        pair.first.reset();

        // The isolate's memory is freed: reaching into it would be caught by a sanitizer and may crash without one.
        IsolateDataTest::Numbers().Erase(isolate);
        IsolateDataTest::Numbers().Erase(isolate, &value);
        EQUALS(value, 1);
    });

    IT("gives the API's private symbol of a name, the same each time and each isolate its own", {
        IsolateDataTest::Pair pair;
        static const Framework::Scripting::IsolatePrivate key("fw::isolateDataTest");
        bool sameAsApi = false, sameAgain = false, readsWhatApiSet = false;
        for (Framework::Scripting::NodeRuntime *runtime : {pair.first.get(), pair.second.get(), pair.first.get()}) {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = runtime->GetContext();
            v8::Context::Scope contextScope(context);

            const v8::Local<v8::Private> api    = v8::Private::ForApi(isolate, v8::String::NewFromUtf8Literal(isolate, "fw::isolateDataTest"));
            const v8::Local<v8::Private> first  = key.Get(isolate);
            const v8::Local<v8::Private> second = key.Get(isolate);
            sameAsApi                           = first == api;
            sameAgain                           = first == second;
            // A property set under the API's symbol is read under the kept one.
            v8::Local<v8::Object> object = v8::Object::New(isolate);
            object->SetPrivate(context, api, v8::True(isolate)).Check();
            readsWhatApiSet = object->HasPrivate(context, second).FromMaybe(false);
            if (!sameAsApi || !sameAgain || !readsWhatApiSet) {
                break;
            }
        }
        EQUALS(sameAsApi, true);
        EQUALS(sameAgain, true);
        EQUALS(readsWhatApiSet, true);
    });

    // An isolate the Framework did not set up: Builtins::UnregisterAll lets its block go while a runtime's entry,
    // say, is still in it.
    IT("keeps the block of an isolate it did not set up until the last who kept something takes it back", {
        IsolateDataTest::Pair pair;
        v8::Isolate *isolate = pair.first->GetIsolate();
        int kept                      = 1;
        int forLife                   = 2;
        int *whileKept                = nullptr;
        bool blockWhileKept = false, blockOnceErased = true, blockOnceLetGo = true;
        {
            const v8::Locker locker(isolate);
            // Node's platform makes no isolate but Node's own, so the runtime's stands in, its block put aside.
            std::unique_ptr<Framework::Scripting::IsolateData> own = Framework::Scripting::IsolateData::Detach(isolate);
            isolate->SetData(Framework::Scripting::kIsolateDataSlot, nullptr);
            IsolateDataTest::Numbers().Set(isolate, &kept);
            IsolateDataTest::Others().SetForLife(isolate, &forLife);

            Framework::Scripting::IsolateData::DetachForeign(isolate);
            whileKept      = IsolateDataTest::Numbers().Find(isolate);
            blockWhileKept = Framework::Scripting::IsolateData::Find(isolate) != nullptr;

            IsolateDataTest::Numbers().Erase(isolate, &kept);
            blockOnceErased = Framework::Scripting::IsolateData::Find(isolate) != nullptr;

            // What nobody takes back keeps no block.
            IsolateDataTest::Others().SetForLife(isolate, &forLife);
            Framework::Scripting::IsolateData::DetachForeign(isolate);
            blockOnceLetGo = Framework::Scripting::IsolateData::Find(isolate) != nullptr;
            isolate->SetData(Framework::Scripting::kIsolateDataSlot, own.release());
        }
        EQUALS(whileKept, &kept);
        EQUALS(blockWhileKept, true);
        EQUALS(blockOnceErased, false);
        EQUALS(blockOnceLetGo, false);
    });
});
