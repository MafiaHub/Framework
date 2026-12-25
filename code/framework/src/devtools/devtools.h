/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "commands.h"
#include "dev_server.h"
#include "event_log.h"
#include "registry.h"
#include "script_errors.h"
#include "world_probe.h"

#include <memory>
#include <string>

namespace Framework::Devtools {
    // One process's devtools: what an agent (tools/fwdev-mcp) can ask of it. An integration makes one only when
    // it was told to, for whoever reaches it runs code in the process; docs/devtools.md.
    //
    // Commands() may be given a project's own commands until Start().
    class Devtools final {
      public:
        struct Options {
            std::string role; // "server" or "client"
            std::string name; // what the agent's tools are prefixed with
            ReplicationSource replication;
            ResourceSource resources;
        };

        explicit Devtools(Options options);
        ~Devtools();
        Devtools(const Devtools &)            = delete;
        Devtools &operator=(const Devtools &) = delete;

        Registry &Commands() {
            return _registry;
        }
        EventLog &Events() {
            return *_events;
        }

        // Records the state changes and script errors of its resources. Before they start; a manager
        // already observed is left as it is.
        void Observe(Scripting::ResourceManager &manager);

        // Lets agents in. False, with the reason logged, when it cannot; the process runs on without.
        bool Start();
        // Lets nobody in any more and answers those still waiting. The threads need not service it afterwards.
        void Stop();

        // Once per tick, on the ticking thread: samples the world and runs the commands queued for the tick.
        void ServiceTick(uint64_t tick);
        void ServiceScripts() {
            _registry.Service(Affinity::Script);
        }

      private:
        Options _options;
        Scripting::ResourceManager *_observed = nullptr;
        std::shared_ptr<EventLog> _events     = std::make_shared<EventLog>();
        std::shared_ptr<ScriptErrors> _scriptErrors;
        WorldProbe _probe;
        Registry _registry;
        DevServer _server;
    };
} // namespace Framework::Devtools
