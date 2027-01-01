/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "../connection_state.h"

#include <devtools/commands.h>

#include <functional>
#include <memory>
#include <string>

namespace Framework::Devtools {
    class Devtools;
} // namespace Framework::Devtools

namespace Framework::GUI {
    class MediaAccess;
} // namespace Framework::GUI

namespace Framework::Networking {
    class NetworkClient;
} // namespace Framework::Networking

namespace Framework::Voice {
    class VoiceClient;
} // namespace Framework::Voice

namespace Framework::Integrations::Client {
    class Instance;

    // What the commands read of an Instance, so that they run without one, and without the game it is made for.
    struct ClientState {
        std::string mod;
        std::string modVersion;
        std::string game;
        std::string gameVersion;
        std::string server; // "host:port", empty before the first connection
        ConnectionPhase phase = ConnectionPhase::Disconnected;
        std::string lastDisconnection; // why
        std::string admissionStatus;   // the server's last line while this client waits to be let in
        AssetDownloadStatus download;
        AssetDownloadStatus deferred; // the paks the join does not wait for
        uint64_t consentBytes = 0;    // a download waiting for the player to agree to it
    };

    // All of it outlives the commands.
    struct ClientCommandSources {
        Framework::Networking::NetworkClient &network;
        Framework::Voice::VoiceClient &voice;
        Framework::Devtools::ReplicationSource replication;
        std::function<ClientState()> state;
        std::function<void(const std::string &)> sendChat;
    };

    // host.info, net.status, net.replication.entities, delivery.status, chat.say, voice.status,
    // voice.audio.inputs, voice.audio.set, voice.audio.speak
    void RegisterClientCommands(Framework::Devtools::Devtools &devtools, const ClientCommandSources &sources);

    // overlay.state, overlay.set, overlay.cef.views, overlay.cef.media, overlay.cef.view.set, overlay.cef.devtools,
    // nametag.state, nametag.set.
    // Before the mod initializes the web manager, whose Chromium is then told to accept its own devtools.
    void RegisterOverlayCommands(Framework::Devtools::Registry &registry, Instance &instance);

    // What overlay.cef.media answers; |access| is null without a web manager.
    nlohmann::json MediaAccessJson(const Framework::GUI::MediaAccess *access);

    // InstanceOptions::devtoolsFactory: a client's devtools, with every command above.
    std::unique_ptr<Framework::Devtools::Devtools> CreateDevtools(Instance &instance);
} // namespace Framework::Integrations::Client
