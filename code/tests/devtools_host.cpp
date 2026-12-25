/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "networking/replication/entity_registry.h"
#include "networking/replication/world.h"

#include "integrations/server/devtools/server_commands.h"
#include "integrations/server/instance.h"

#include <cstdio>
#include <string>

// A server with nothing of a game in it, its devtools on: what tools/fwdev-mcp's end-to-end test drives, and a way to
// try the devtools without a project. It takes a server's command line, and runs the resources of ./resources.
namespace DevtoolsHost {
    struct Crate final {
        static constexpr const char *kTypeName = "DevtoolsHost::Crate";
    };

    class Server final: public Framework::Integrations::Server::Instance {
        void PostScriptInit() override {
            Framework::Networking::Replication::EntityRegistry::Get().Register<Crate>();
        }
        void PostUpdate() override {
            for (; _crates < 10; ++_crates) {
                auto crate = GetNetworkingEngine()->GetNetworkServer()->GetReplicationManager()->GetWorld().Create<Crate>();
                crate.Modify<Framework::Networking::Replication::Transform>([this](Framework::Networking::Replication::Transform &transform) {
                    transform.position.x = static_cast<float>(_crates);
                });
            }
        }
        int _crates = 0;
    };
} // namespace DevtoolsHost

int main(int argc, char **argv) {
    Framework::Integrations::Server::InstanceOptions options;
    options.modSlug          = "devtools_host";
    options.modName          = "Devtools host";
    options.modVersion       = "1.0.0";
    options.gameName         = "none";
    options.gameVersion      = "1";
    options.bindHost         = "127.0.0.1";
    options.bindPort         = 27015;
    options.maxPlayers       = 8;
    options.bindPublicServer = false;
    options.enableSignals    = true;
    options.verifyBuildToken = false;
    options.devtools         = true;
    options.devtoolsFactory  = Framework::Integrations::Server::CreateDevtools;
    options.argc             = argc;
    options.argv             = argv;

    DevtoolsHost::Server server;
    if (const auto result = server.Init(options); !result) {
        std::fprintf(stderr, "%s\n", result.GetError().message.c_str());
        server.Shutdown();
        return 1;
    }
    server.Run();
    server.Shutdown();
    return 0;
}
