/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// CRITICAL: Include <cerrno> BEFORE any Node.js/libuv headers on Windows.
// Node.js/libuv headers interfere with Windows SDK errno definitions,
// causing EINVAL, ERANGE to be undefined when later headers need them.
#include <cerrno>

#include <node.h>
#include <uv.h>

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Framework::Scripting {

    /**
     * Where a process's Node environments come from: Node's built-in startup snapshot, which takes most of the time
     * out of creating an environment, and a full bootstrap on Windows, where libnode.dll does not export the
     * snapshot's class. Off Windows libnode has to be built with its snapshot, as the pinned one is: Node hands out
     * a snapshot object either way and offers no way to ask whether anything is in it, and aborts when asked for an
     * environment from an empty one.
     *
     * Node gives every isolate of a process the snapshot blob of the first one created, or none if that one had
     * none, because V8 shares its read-only heap between them. An isolate created without the blob is therefore what
     * makes a later start from the snapshot fatal. So the first environment is made alone and decides for all: from
     * the snapshot, or, if the snapshot gives none that once, bootstrapped from then on.
     *
     * One per process, made after V8 is initialised, against the platform every environment shares.
     *
     * It can keep one environment made ahead (KeepSpare): none of what making one costs depends on the resource that
     * will use it, so a thread makes the next while the server runs, and a resource that starts takes it. The spare
     * is made on that thread and used on the taker's only. The thread leaves the isolate when it has made it
     * (node::CommonEnvironmentSetup holds no lock once constructed), V8 computes the stack limit again for the thread
     * that next takes the v8::Locker, and nothing in Node ties an environment to the thread that made it: an isolate
     * made on one thread and entered by another is V8's contract, which Node neither documents nor tests for its
     * environment. The tests of node_runtime do.
     */
    class NodeSetupSource final {
      public:
        NodeSetupSource(node::MultiIsolatePlatform *platform, std::vector<std::string> args, std::vector<std::string> execArgs);
        ~NodeSetupSource();

        NodeSetupSource(const NodeSetupSource &)            = delete;
        NodeSetupSource &operator=(const NodeSetupSource &) = delete;

        /**
         * A fresh isolate, loop, context and environment. Thread-safe.
         * @return The setup, or null with the reason in `error`.
         */
        std::unique_ptr<node::CommonEnvironmentSetup> Make(node::EnvironmentFlags::Flags flags, std::string &error);

        /**
         * An environment for a runtime that starts now: the spare when one is kept with these flags (when it is being
         * made, the wait for it is shorter than making another), Make() otherwise. Then the thread makes the next.
         * Thread-safe: of two that ask at once, one is given the spare and the other makes its own. Called with no
         * V8 scope held, as every caller here is (resources start from the host, never from inside a script); nothing
         * checks it.
         * @return The setup, or null with the reason in `error`.
         */
        std::unique_ptr<node::CommonEnvironmentSetup> Take(node::EnvironmentFlags::Flags flags, std::string &error);

        // Keeps a spare made with `flags` from the next Take() of them on. After the process's first environment.
        // The flags are those of the first call, until StopSpare(): a Take() of others makes its own.
        void KeepSpare(node::EnvironmentFlags::Flags flags);

        // Stops the thread and frees the spare nobody took. Called with no V8 scope held; KeepSpare() starts over.
        // One caller at a time, which nothing here checks: two at once would both join the thread. Take() may run
        // beside it, and then makes its own.
        void StopSpare();

        // How many environments Take() gave that the thread had made.
        size_t SparesTaken() const;

        // Whether the next Make() starts from the snapshot.
        bool UsesSnapshot() const;

      private:
        // The thread's stack, as Node gives its Workers: V8 expects about 1 MiB under the point where it starts, and a
        // thread's default is half of that on macOS.
        static constexpr size_t kSpareStackBytes = size_t {4} * 1024 * 1024;

        static void SpareMain(void *self);
        void MakeSpares();

        node::MultiIsolatePlatform *_platform;
        std::vector<std::string> _args;
        std::vector<std::string> _execArgs;

        mutable std::mutex _mutex;
        bool _fromSnapshot = false;
#ifndef _WIN32
        // Outlives every setup made from it: the engine keeps the source for the life of the process.
        node::EmbedderSnapshotData::Pointer _snapshot;
        // The first environment has been made, and with it the choice of how every one starts.
        bool _startDecided = false;
#endif

        std::condition_variable _spareChanged;
        std::unique_ptr<node::CommonEnvironmentSetup> _spare;
        node::EnvironmentFlags::Flags _spareFlags = node::EnvironmentFlags::kNoFlags;
        bool _spareKept                           = false;
        bool _spareWanted                         = false;
        bool _spareMaking                         = false;
        bool _spareQuit                           = false;
        bool _spareStarted                        = false;
        uv_thread_t _spareThread {};
        size_t _sparesTaken = 0;
    };

} // namespace Framework::Scripting
