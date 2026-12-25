/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "commands.h"
#include "event_log.h"
#include "registry.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace Framework::Devtools {
    // One process's devtools: what an agent (tools/fwdev-mcp) can ask of it. An integration makes one only when
    // it was told to, for whoever reaches it runs code in the process; docs/devtools.md.
    //
    // An interface, so that what holds one never names what is behind it (the endpoint, the commands): a program
    // that hands nobody a factory does not contain them. Only MakeDevtools does.
    class Devtools {
      public:
        struct Options {
            std::string role; // "server" or "client"
            std::string name; // what the agent's tools are prefixed with
            ReplicationSource replication;
            ResourceSource resources;
        };

        Devtools()                            = default;
        virtual ~Devtools()                   = default;
        Devtools(const Devtools &)            = delete;
        Devtools &operator=(const Devtools &) = delete;

        // May be given a project's own commands until Start().
        virtual Registry &Commands() = 0;
        virtual EventLog &Events()   = 0;

        // Records the state changes and script errors of its resources. Before they start; a manager
        // already observed is left as it is.
        virtual void Observe(Scripting::ResourceManager &manager) = 0;

        // Runs `step` in every ServiceTick, before the commands: for what a command started and must see through.
        // Before Start().
        virtual void EveryTick(std::function<void()> step) = 0;

        // Lets agents in. False, with the reason logged, when it cannot; the process runs on without.
        virtual bool Start() = 0;
        // Lets nobody in any more and answers those still waiting. The threads need not service it afterwards.
        virtual void Stop() = 0;

        // Once per tick, on the ticking thread: samples the world and runs the commands queued for the tick.
        virtual void ServiceTick(uint64_t tick) = 0;
        // Once per round, on the thread scripts run on.
        virtual void ServiceScripts() = 0;
    };

    // With the commands every process has.
    std::unique_ptr<Devtools> MakeDevtools(Devtools::Options options);
} // namespace Framework::Devtools
