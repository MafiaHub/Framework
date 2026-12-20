/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "node_setup.h"

#include <logging/logger.h>

namespace {
    std::string Join(const std::vector<std::string> &errors) {
        std::string text;
        for (const std::string &error : errors) {
            if (!text.empty()) {
                text += "; ";
            }
            text += error;
        }
        return text;
    }
} // anonymous namespace

namespace Framework::Scripting {

    NodeSetupSource::NodeSetupSource(node::MultiIsolatePlatform *platform, std::vector<std::string> args, std::vector<std::string> execArgs): _platform(platform), _args(std::move(args)), _execArgs(std::move(execArgs)) {
#ifndef _WIN32
        _snapshot     = node::EmbedderSnapshotData::BuiltinSnapshotData();
        _fromSnapshot = _snapshot != nullptr;
        if (!_fromSnapshot) {
            Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("This libnode has no built-in snapshot; Node.js environments start without it, which is slower");
        }
#endif
    }

    NodeSetupSource::~NodeSetupSource() {
        StopSpare();
    }

    std::unique_ptr<node::CommonEnvironmentSetup> NodeSetupSource::Make(node::EnvironmentFlags::Flags flags, std::string &error) {
        std::vector<std::string> errors;
#ifndef _WIN32
        // Held while the first environment is made, so that it alone decides how every other starts. Once that is
        // known the mutex is let go for the creation, and one made on the spare's thread keeps no other waiting.
        std::unique_lock lock(_mutex);
        if (_fromSnapshot) {
            const bool proven = _snapshotProven;
            if (proven) {
                lock.unlock();
            }
            auto setup = node::CommonEnvironmentSetup::CreateFromSnapshot(_platform, &errors, _snapshot.get(), _args, _execArgs, flags);
            if (setup) {
                if (!proven) {
                    _snapshotProven = true;
                }
                return setup;
            }
            if (!ShouldFallBack(proven, false)) {
                error = "Failed to create Node.js environment setup from the built-in snapshot: " + Join(errors);
                return nullptr;
            }
            Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Node's built-in snapshot gave no environment ({}); Node.js environments start without it, which is slower", Join(errors));
            _fromSnapshot = false;
            errors.clear();
        }
        lock.unlock();
#endif
        auto setup = node::CommonEnvironmentSetup::Create(_platform, &errors, _args, _execArgs, flags);
        if (!setup) {
            error = "Failed to create Node.js environment setup: " + Join(errors);
        }
        return setup;
    }

    std::unique_ptr<node::CommonEnvironmentSetup> NodeSetupSource::Take(node::EnvironmentFlags::Flags flags, std::string &error) {
        std::unique_ptr<node::CommonEnvironmentSetup> setup;
        {
            std::unique_lock lock(_mutex);
            if (!_spareKept || flags != _spareFlags) {
                lock.unlock();
                return Make(flags, error);
            }
            _spareChanged.wait(lock, [this] {
                return !_spareMaking && !_spareWanted;
            });
            setup = std::move(_spare);
            if (setup) {
                ++_sparesTaken;
            }
        }
        if (!setup) {
            setup = Make(flags, error);
            if (!setup) {
                return nullptr;
            }
        }
        {
            const std::lock_guard lock(_mutex);
            if (_spareKept) {
                if (!_spareStarted) {
                    uv_thread_options_t options {};
                    options.flags      = UV_THREAD_HAS_STACK_SIZE;
                    options.stack_size = kSpareStackBytes;
                    // Without the thread every environment is made by its caller, as before there was a spare.
                    _spareStarted = uv_thread_create_ex(&_spareThread, &options, &NodeSetupSource::SpareMain, this) == 0;
                }
                _spareWanted = _spareStarted;
            }
        }
        _spareChanged.notify_all();
        return setup;
    }

    void NodeSetupSource::KeepSpare(node::EnvironmentFlags::Flags flags) {
        {
            const std::lock_guard lock(_mutex);
            if (!_spareKept) {
                _spareFlags = flags;
                _spareKept  = true;
                return;
            }
            if (flags == _spareFlags) {
                return;
            }
        }
        // The one made ahead, or being made, has the flags asked for before.
        StopSpare();
        KeepSpare(flags);
    }

    void NodeSetupSource::StopSpare() {
        bool started = false;
        {
            const std::lock_guard lock(_mutex);
            _spareKept = false;
            _spareQuit = true;
            // A Take() waiting for the spare it asked for makes its own: the thread leaves without looking at it.
            _spareWanted = false;
            started      = _spareStarted;
        }
        _spareChanged.notify_all();
        if (started) {
            // Waits for an environment being made: the thread hands it over before it looks at the flag.
            uv_thread_join(&_spareThread);
        }
        std::unique_ptr<node::CommonEnvironmentSetup> untaken;
        {
            const std::lock_guard lock(_mutex);
            _spareStarted = false;
            _spareWanted  = false;
            _spareQuit    = false;
            untaken       = std::move(_spare);
        }
        // For a Take() that asked the leaving thread for a spare in the meantime, after a KeepSpare() of its own.
        _spareChanged.notify_all();
    }

    size_t NodeSetupSource::SparesTaken() const {
        const std::lock_guard lock(_mutex);
        return _sparesTaken;
    }

    void NodeSetupSource::SpareMain(void *self) {
        static_cast<NodeSetupSource *>(self)->MakeSpares();
    }

    void NodeSetupSource::MakeSpares() {
        std::unique_lock lock(_mutex);
        for (;;) {
            _spareChanged.wait(lock, [this] {
                return _spareWanted || _spareQuit;
            });
            if (_spareQuit) {
                return;
            }
            _spareWanted                              = false;
            _spareMaking                              = true;
            const node::EnvironmentFlags::Flags flags = _spareFlags;
            lock.unlock();
            std::string error;
            std::unique_ptr<node::CommonEnvironmentSetup> made = Make(flags, error);
            if (!made) {
                // The runtime that would have taken it makes its own, and reports why it cannot.
                Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("No Node.js environment was made ahead: {}", error);
            }
            lock.lock();
            _spare       = std::move(made);
            _spareMaking = false;
            _spareChanged.notify_all();
        }
    }

    bool NodeSetupSource::UsesSnapshot() const {
        const std::lock_guard lock(_mutex);
        return _fromSnapshot;
    }

    void NodeSetupSource::DisableSnapshotForTesting() {
        const std::lock_guard lock(_mutex);
        _fromSnapshot = false;
    }

} // namespace Framework::Scripting
