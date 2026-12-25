/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <devtools/commands.h>
#include <devtools/registry.h>

#include <cstdint>
#include <functional>

namespace Framework::Networking {
    class NetworkServer;
} // namespace Framework::Networking

namespace Framework::Scripting {
    class NodeEngine;
} // namespace Framework::Scripting

namespace Framework::Voice {
    class VoiceServer;
} // namespace Framework::Voice

namespace Framework::Integrations::Server {
    struct InstanceOptions;
    class TickControl;

    // What the commands only a server has read. All of it outlives them.
    struct ServerCommandSources {
        const InstanceOptions &options;
        TickControl &ticks;
        Framework::Networking::NetworkServer &network;
        Framework::Voice::VoiceServer &voice;
        Framework::Devtools::ReplicationSource replication;
        std::function<Framework::Scripting::NodeEngine *()> engine;
        std::function<uint64_t()> clientEventsDropped;
    };

    // tick.stats, tick.pause, tick.resume, tick.step, script.resmon
    void RegisterTickCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);
    // net.status, net.clients, net.kick, net.interest.player, net.interest.grid
    void RegisterNetworkCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);
    // voice.status, voice.players
    void RegisterVoiceCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);
} // namespace Framework::Integrations::Server
