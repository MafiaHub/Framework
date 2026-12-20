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

    NodeSetupSource::~NodeSetupSource() = default;

    std::unique_ptr<node::CommonEnvironmentSetup> NodeSetupSource::Make(node::EnvironmentFlags::Flags flags, std::string &error) {
        const std::lock_guard lock(_mutex);
        std::vector<std::string> errors;
#ifndef _WIN32
        if (_fromSnapshot) {
            auto setup = node::CommonEnvironmentSetup::CreateFromSnapshot(_platform, &errors, _snapshot.get(), _args, _execArgs, flags);
            if (setup) {
                _snapshotProven = true;
                return setup;
            }
            if (!ShouldFallBack(_snapshotProven, false)) {
                error = "Failed to create Node.js environment setup from the built-in snapshot: " + Join(errors);
                return nullptr;
            }
            Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Node's built-in snapshot gave no environment ({}); Node.js environments start without it, which is slower", Join(errors));
            _fromSnapshot = false;
            errors.clear();
        }
#endif
        auto setup = node::CommonEnvironmentSetup::Create(_platform, &errors, _args, _execArgs, flags);
        if (!setup) {
            error = "Failed to create Node.js environment setup: " + Join(errors);
        }
        return setup;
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
