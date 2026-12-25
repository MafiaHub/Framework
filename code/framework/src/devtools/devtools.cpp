/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "devtools.h"

#include <logging/logger.h>
#include <scripting/resource/resource_manager.h>

#include <utility>

namespace Framework::Devtools {
    namespace {
        constexpr size_t kLogRecords = 10'000;
    } // namespace

    Devtools::Devtools(Options options): _options(std::move(options)), _scriptErrors(std::make_shared<ScriptErrors>(_events)), _probe(_events), _server(_registry, _options.role, _options.name) {
        Logging::GetInstance()->RecordLines(kLogRecords);
        RegisterProcessCommands(_registry, _options.role, _options.name);
        RegisterEventCommands(_registry, _events);
        RegisterEcsCommands(_registry, _options.replication);
        RegisterTimingCommands(_registry, _options.replication, _probe);
        RegisterReplicationCommands(_registry, _options.replication);
        RegisterScriptCommands(_registry, _options.resources, _scriptErrors);
    }

    Devtools::~Devtools() {
        Stop();
        Logging::GetInstance()->RecordLines(0);
    }

    void Devtools::Observe(Scripting::ResourceManager &manager) {
        if (std::exchange(_observed, &manager) == &manager) {
            return;
        }
        const auto record = [events = _events](const std::string &name, const char *state) {
            events->Record({.kind = "script.state", .data = {{"resource", name}, {"state", state}}});
        };
        manager.AddOnResourceStarted([record](const std::string &name) {
            record(name, "started");
        });
        manager.AddOnResourceStopped([record](const std::string &name) {
            record(name, "stopped");
        });
        manager.AddOnResourceError([record](const std::string &name, const std::string &) {
            record(name, "error");
        });
        manager.AddOnScriptError([errors = _scriptErrors](const std::string &name, const std::string &error) {
            errors->Add(name, error);
        });
    }

    bool Devtools::Start() {
        return _server.Start();
    }

    void Devtools::Stop() {
        _registry.Close();
        _server.Stop();
    }

    void Devtools::ServiceTick(uint64_t tick) {
        _events->SetTick(tick);
        if (auto *replication = _options.replication(); replication != nullptr && replication->HasWorld()) {
            _probe.Sample(*replication);
        }
        _registry.Service(Affinity::Tick);
    }
} // namespace Framework::Devtools
