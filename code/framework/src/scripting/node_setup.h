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

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Framework::Scripting {

    /**
     * Whether a setup the snapshot failed to give is made without it instead. Only while the snapshot has never given
     * one: every environment of a process starts the same way, so once one came from the snapshot the others cannot
     * start another way.
     */
    constexpr bool ShouldFallBack(bool snapshotProven, bool made) {
        return !snapshotProven && !made;
    }

    /**
     * Where a process's Node environments come from: Node's built-in startup snapshot where libnode has one, which
     * takes most of the time out of creating an environment, and a full bootstrap otherwise. libnode.dll does not
     * export the snapshot's class, so Windows always bootstraps.
     *
     * One per process, made after V8 is initialised, against the platform every environment shares.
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

        // Whether the next Make() starts from the snapshot.
        bool UsesSnapshot() const;

        // Before the first Make(): environments made both ways cannot share a process.
        void DisableSnapshotForTesting();

      private:
        node::MultiIsolatePlatform *_platform;
        std::vector<std::string> _args;
        std::vector<std::string> _execArgs;

        mutable std::mutex _mutex;
        bool _fromSnapshot = false;
#ifndef _WIN32
        // Outlives every setup made from it: the engine keeps the source for the life of the process.
        node::EmbedderSnapshotData::Pointer _snapshot;
        // The snapshot has given an environment, so every later one has to come from it too.
        bool _snapshotProven = false;
#endif
    };

} // namespace Framework::Scripting
