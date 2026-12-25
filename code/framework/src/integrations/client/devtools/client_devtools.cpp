/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "../instance.h"
#include "client_commands.h"

#include <devtools/devtools.h>

namespace Framework::Integrations::Client {
    std::unique_ptr<Framework::Devtools::Devtools> CreateDevtools(Instance &instance) {
        const auto replication = [&instance] {
            return instance.GetNetworkingEngine()->GetNetworkClient()->GetReplicationManager();
        };
        const auto resources = [&instance]() -> Framework::Scripting::ResourceManager * {
            const auto *scripting = instance.GetScriptingModule();
            return scripting != nullptr ? scripting->GetResourceManager() : nullptr;
        };
        auto devtools = Framework::Devtools::MakeDevtools({.role = "client", .name = instance.GetOptions().devtoolsName, .replication = replication, .resources = resources});
        const ClientCommandSources sources {.network = *instance.GetNetworkingEngine()->GetNetworkClient(),
            .voice                                   = instance.GetVoiceClient(),
            .replication                             = replication,
            .state =
                [&instance] {
                    const InstanceOptions &options = instance.GetOptions();
                    const CurrentState server      = instance.GetCurrentState();
                    return ClientState {.mod = options.modSlug,
                        .modVersion          = options.modVersion,
                        .game                = options.gameName,
                        .gameVersion         = options.gameVersion,
                        .server              = server.host.empty() ? std::string() : server.host + ":" + std::to_string(server.port),
                        .phase               = instance.GetConnectionPhase(),
                        .lastDisconnection   = instance.GetLastDisconnectionReason(),
                        .admissionStatus     = instance.GetAdmissionStatus(),
                        .download            = instance.GetAssetDownloadStatus(),
                        .deferred            = instance.GetDeferredDownloadStatus(),
                        .consentBytes        = instance.GetAssetConsentBytes()};
                },
            .sendChat =
                [&instance](const std::string &text) {
                    instance.SendChatMessage(text);
                }};
        RegisterClientCommands(*devtools, sources);
        RegisterOverlayCommands(devtools->Commands(), instance);
        return devtools;
    }
} // namespace Framework::Integrations::Client
