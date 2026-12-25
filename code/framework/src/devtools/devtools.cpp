/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "devtools.h"

#include "dev_server.h"
#include "script_errors.h"
#include "world_probe.h"

#include <logging/logger.h>
#include <scripting/resource/resource_manager.h>

#include <utility>
#include <vector>

namespace Framework::Devtools {
    namespace {
        constexpr size_t kLogRecords = 10'000;

        class Host final: public Devtools {
          public:
            explicit Host(Options options): _options(std::move(options)), _scriptErrors(std::make_shared<ScriptErrors>(_events)), _probe(_events), _server(_registry, _options.role, _options.name) {
                Logging::GetInstance()->RecordLines(kLogRecords);
                RegisterProcessCommands(_registry, _options.role, _options.name);
                RegisterEventCommands(_registry, _events);
                RegisterEcsCommands(_registry, _options.replication);
                RegisterTimingCommands(_registry, _options.replication, _probe);
                RegisterReplicationCommands(_registry, _options.replication);
                RegisterScriptCommands(_registry, _options.resources, _scriptErrors);
            }
            ~Host() override {
                Close();
                Logging::GetInstance()->RecordLines(0);
            }

            Registry &Commands() override {
                return _registry;
            }
            EventLog &Events() override {
                return *_events;
            }

            void Observe(Scripting::ResourceManager &manager) override {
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

            void EveryTick(std::function<void()> step) override {
                _steps.push_back(std::move(step));
            }

            bool Start() override {
                return _server.Start();
            }
            void Stop() override {
                Close();
            }

            void ServiceTick(uint64_t tick) override {
                _events->SetTick(tick);
                if (auto *replication = _options.replication(); replication != nullptr && replication->HasWorld()) {
                    _probe.Sample(*replication);
                }
                for (const auto &step : _steps) {
                    step();
                }
                _registry.Service(Affinity::Tick);
            }
            void ServiceScripts() override {
                _registry.Service(Affinity::Script);
            }

          private:
            void Close() {
                _registry.Close();
                _server.Stop();
            }

            Options _options;
            Scripting::ResourceManager *_observed = nullptr;
            std::shared_ptr<EventLog> _events     = std::make_shared<EventLog>();
            std::shared_ptr<ScriptErrors> _scriptErrors;
            std::vector<std::function<void()>> _steps;
            WorldProbe _probe;
            Registry _registry;
            DevServer _server;
        };
    } // namespace

    std::unique_ptr<Devtools> MakeDevtools(Devtools::Options options) {
        return std::make_unique<Host>(std::move(options));
    }
} // namespace Framework::Devtools
