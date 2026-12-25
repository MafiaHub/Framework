/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "../instance.h"
#include "server_commands.h"

#include <devtools/devtools.h>

namespace Framework::Integrations::Server {
    std::unique_ptr<Framework::Devtools::Devtools> CreateDevtools(const ServerCommandSources &sources) {
        auto devtools = Framework::Devtools::MakeDevtools({.role = "server", .name = sources.options.devtoolsName, .replication = sources.replication, .resources = sources.resources});
        RegisterTickCommands(devtools->Commands(), sources);
        RegisterNetworkCommands(devtools->Commands(), sources);
        RegisterSessionCommands(devtools->Commands(), sources);
        RegisterVoiceCommands(devtools->Commands(), sources);
        return devtools;
    }
} // namespace Framework::Integrations::Server
