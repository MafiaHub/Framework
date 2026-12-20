/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "scripting/isolate_table.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>

namespace IsolateTableTest {
    // The table never looks inside an isolate, so an address stands for one.
    inline v8::Isolate *FakeIsolate(uintptr_t address) {
        return reinterpret_cast<v8::Isolate *>(address);
    }
} // namespace IsolateTableTest

MODULE(isolate_table, {
    IT("finds what was set and nothing else", {
        Framework::Scripting::IsolateTable<int> table;
        int first  = 1;
        int second = 2;
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &first);
        table.Set(IsolateTableTest::FakeIsolate(0x2000), &second);

        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &first);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x2000)), &second);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x3000)), static_cast<int *>(nullptr));

        table.Erase(IsolateTableTest::FakeIsolate(0x2000));
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x2000)), static_cast<int *>(nullptr));
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &first);
    });

    IT("forgets an erased entry on the thread that remembered it", {
        Framework::Scripting::IsolateTable<int> table;
        int value = 1;
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &value);
        // Twice: the second answer is the remembered one.
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &value);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &value);

        table.Erase(IsolateTableTest::FakeIsolate(0x1000));
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), static_cast<int *>(nullptr));
    });

    IT("answers with the new entry of an isolate allocated where another was", {
        Framework::Scripting::IsolateTable<int> table;
        int old   = 1;
        int fresh = 2;
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &old);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &old);

        table.Erase(IsolateTableTest::FakeIsolate(0x1000));
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &fresh);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &fresh);
    });

    IT("forgets a remembered miss once the isolate is set, and a value once it is replaced", {
        Framework::Scripting::IsolateTable<int> table;
        int first  = 1;
        int second = 2;
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), static_cast<int *>(nullptr));
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &first);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &first);
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &second);
        EQUALS(table.Find(IsolateTableTest::FakeIsolate(0x1000)), &second);
    });

    IT("does not answer for a table that was where this one is", {
        using Table = Framework::Scripting::IsolateTable<int>;
        alignas(Table) unsigned char storage[sizeof(Table)];
        int value = 1;

        auto *table = new (storage) Table();
        table->Set(IsolateTableTest::FakeIsolate(0x1000), &value);
        EQUALS(table->Find(IsolateTableTest::FakeIsolate(0x1000)), &value);
        table->~Table();

        table = new (storage) Table();
        EQUALS(table->Find(IsolateTableTest::FakeIsolate(0x1000)), static_cast<int *>(nullptr));
        table->~Table();
    });

    IT("keeps two tables of one type apart on one thread", {
        Framework::Scripting::IsolateTable<int> first;
        Framework::Scripting::IsolateTable<int> second;
        int one = 1;
        int two = 2;
        first.Set(IsolateTableTest::FakeIsolate(0x1000), &one);
        second.Set(IsolateTableTest::FakeIsolate(0x1000), &two);
        for (int i = 0; i < 4; ++i) {
            EQUALS(first.Find(IsolateTableTest::FakeIsolate(0x1000)), &one);
            EQUALS(second.Find(IsolateTableTest::FakeIsolate(0x1000)), &two);
        }
    });

    IT("answers two threads that each alternate between two isolates", {
        Framework::Scripting::IsolateTable<int> table;
        int values[2] = {1, 2};
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &values[0]);
        table.Set(IsolateTableTest::FakeIsolate(0x2000), &values[1]);

        std::atomic<int> wrong {0};
        const auto alternate = [&table, &values, &wrong](int offset) {
            for (int i = 0; i < 100000; ++i) {
                const int which = (i + offset) & 1;
                if (table.Find(IsolateTableTest::FakeIsolate(which == 0 ? 0x1000 : 0x2000)) != &values[which]) {
                    wrong.fetch_add(1, std::memory_order_relaxed);
                }
            }
        };
        std::thread first(alternate, 0);
        std::thread second(alternate, 1);
        first.join();
        second.join();
        EQUALS(wrong.load(), 0);
    });

    IT("never answers a reader with an entry erased before it asked", {
        // One thread replaces an isolate's entry over and over; the other must only ever see an entry that was
        // current at some point during its own lookup: never one from before the previous lookup's.
        Framework::Scripting::IsolateTable<std::atomic<int>> table;
        constexpr int kRounds = 20000;
        const auto entries    = std::make_unique<std::atomic<int>[]>(kRounds);
        for (int i = 0; i < kRounds; ++i) {
            entries[i].store(i);
        }
        table.Set(IsolateTableTest::FakeIsolate(0x1000), &entries[0]);

        std::atomic<bool> done {false};
        std::atomic<int> wrong {0};
        std::thread reader([&] {
            int last = 0;
            while (!done.load(std::memory_order_acquire)) {
                std::atomic<int> *found = table.Find(IsolateTableTest::FakeIsolate(0x1000));
                if (found == nullptr) {
                    continue;
                }
                const int seen = found->load();
                if (seen < last) {
                    wrong.fetch_add(1, std::memory_order_relaxed);
                }
                last = seen;
            }
        });
        for (int i = 1; i < kRounds; ++i) {
            table.Erase(IsolateTableTest::FakeIsolate(0x1000));
            table.Set(IsolateTableTest::FakeIsolate(0x1000), &entries[i]);
        }
        done.store(true, std::memory_order_release);
        reader.join();
        EQUALS(wrong.load(), 0);
    });
});
