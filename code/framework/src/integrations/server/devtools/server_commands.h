/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "../client_package.h"

#include <devtools/commands.h>
#include <devtools/registry.h>
#include <networking/rpc/server_resources.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Framework::Devtools {
    class Devtools;
} // namespace Framework::Devtools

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
    struct AdmissionStats;
    struct ChatStats;
    struct InstanceOptions;
    class AssetFileServer;
    class ConnectionGate;
    class PlayerLimits;
    class TickControl;

    // What the commands only a server has read. All of it outlives them.
    struct ServerCommandSources {
        const InstanceOptions &options;
        TickControl &ticks;
        Framework::Networking::NetworkServer &network;
        Framework::Voice::VoiceServer &voice;
        ConnectionGate &gate;
        const PlayerLimits &limits;
        const AdmissionStats &admissions;
        const ChatStats &chat;
        AssetFileServer &files;
        Framework::Devtools::ReplicationSource replication;
        Framework::Devtools::ResourceSource resources;
        std::function<Framework::Scripting::NodeEngine *()> engine;
        std::function<uint64_t()> clientEventsDropped;
        std::function<double()> tickInterval; // seconds
        std::function<void(double)> setTickInterval;
        // Whether the player finished loading and spawned.
        std::function<bool(uint64_t guid)> spawned;
        // Where scripts run: what a client that connects now is told to download, and building all of it again
        // (which connected clients are told).
        std::function<std::vector<Framework::Networking::RPC::ResourceInfo>()> offer;
        std::function<ClientRepublish()> refreshOffer;
    };

    // tick.stats, tick.pause, tick.resume, tick.step, tick.setRate, script.resmon
    void RegisterTickCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);
    // host.info, net.status, net.clients, net.kick, net.interest.player, net.interest.grid
    void RegisterNetworkCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);
    // admission.list, admission.refuse, admission.stats, delivery.offer, delivery.peers, delivery.refresh, chat.status,
    // chat.broadcast
    void RegisterSessionCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);
    // voice.status, voice.players, voice.set
    void RegisterVoiceCommands(Framework::Devtools::Registry &registry, const ServerCommandSources &sources);

    // InstanceOptions::devtoolsFactory: a server's devtools, with every command above.
    std::unique_ptr<Framework::Devtools::Devtools> CreateDevtools(const ServerCommandSources &sources);
} // namespace Framework::Integrations::Server
