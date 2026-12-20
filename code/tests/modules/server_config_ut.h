/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "integrations/server/instance.h"

#include <cxxopts.hpp>
#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>
#include <vector>

MODULE(server_config, {
    const auto compiledDefaults = []() {
        Framework::Integrations::Server::InstanceOptions opts;
        opts.modSlug       = "server_config_ut";
        opts.modConfigFile = "server.json";
        opts.bindHost      = "0.0.0.0";
        opts.bindPort      = 27015;
        opts.bindMapName   = "";
        opts.maxPlayers    = 32;
        opts.bindSecretKey = "";
        opts.bindPassword  = "";
        return opts;
    };

    // Same order Instance::Init resolves in: the defaults seed the parser, the document overrides
    // them, the command line overrides both.
    const auto resolve = [&compiledDefaults](const nlohmann::json &document, const std::vector<std::string> &args) {
        Framework::Integrations::Server::InstanceOptions opts = compiledDefaults();

        cxxopts::Options options(opts.modSlug, opts.modHelpText);
        Framework::Integrations::Server::AddCommandLineOptions(options, opts);

        std::vector<const char *> argv;
        argv.push_back("server");
        for (const auto &arg : args) {
            argv.push_back(arg.c_str());
        }

        const auto result = options.parse(static_cast<int>(argv.size()), argv.data());
        Framework::Integrations::Server::ApplyConfigDocument(document, opts);
        Framework::Integrations::Server::ApplyCommandLine(result, opts);
        return opts;
    };

    IT("keeps the compiled defaults when neither layer says anything", {
        const auto opts = resolve(nlohmann::json::object(), {});
        STREQUALS(opts.bindHost.c_str(), "0.0.0.0");
        EQUALS(opts.bindPort, 27015);
        EQUALS(opts.maxPlayers, 32);
    });

    IT("lets the config document override a compiled default", {
        const auto opts = resolve({{"host", "127.0.0.1"}, {"port", 20025}, {"map", "freeride"}, {"maxplayers", 64}, {"server-token", "secret"}}, {});
        STREQUALS(opts.bindHost.c_str(), "127.0.0.1");
        EQUALS(opts.bindPort, 20025);
        STREQUALS(opts.bindMapName.c_str(), "freeride");
        EQUALS(opts.maxPlayers, 64);
        STREQUALS(opts.bindSecretKey.c_str(), "secret");
    });

    IT("keeps the compiled default for a key the document omits", {
        const auto opts = resolve({{"maxplayers", 7}}, {});
        EQUALS(opts.maxPlayers, 7);
        STREQUALS(opts.bindHost.c_str(), "0.0.0.0");
        EQUALS(opts.bindPort, 27015);
    });

    IT("does not consume the mod object or unknown keys", {
        const auto opts = resolve({{"port", 20025}, {"mod", {{"season", "winter"}}}, {"unknown", 1}}, {});
        EQUALS(opts.bindPort, 20025);
        STREQUALS(opts.bindHost.c_str(), "0.0.0.0");
    });

    IT("lets the command line override a compiled default", {
        const auto opts = resolve(nlohmann::json::object(), {"-p", "20050", "-h", "127.0.0.1"});
        STREQUALS(opts.bindHost.c_str(), "127.0.0.1");
        EQUALS(opts.bindPort, 20050);
    });

    IT("lets the command line override the config document", {
        const auto opts = resolve({{"host", "127.0.0.1"}, {"port", 20025}}, {"--port", "20050"});
        EQUALS(opts.bindPort, 20050);
        STREQUALS(opts.bindHost.c_str(), "127.0.0.1");
    });

    // The regression: a flag that was never passed used to read back its default_value and overwrite
    // whatever the config document had just set.
    IT("leaves the document alone for flags that were not passed", {
        const auto opts = resolve({{"host", "127.0.0.1"}, {"port", 20025}}, {"-p", "20050"});
        EQUALS(opts.bindPort, 20050);
        STREQUALS(opts.bindHost.c_str(), "127.0.0.1");
    });

    // Passing the compiled default explicitly is still an override, so resolution must key off
    // whether the flag appeared, never off comparing its value against the default.
    IT("treats a flag passed with the default value as an override", {
        const auto opts = resolve({{"port", 20025}, {"host", "127.0.0.1"}}, {"-p", "27015", "-h", "0.0.0.0"});
        EQUALS(opts.bindPort, 27015);
        STREQUALS(opts.bindHost.c_str(), "0.0.0.0");
    });

    IT("lets the command line override the config document's server token", {
        const auto longForm = resolve({{"server-token", "from-config"}}, {"--server-token", "from-cli"});
        STREQUALS(longForm.bindSecretKey.c_str(), "from-cli");

        const auto shortForm = resolve({{"server-token", "from-config"}}, {"-t", "from-cli"});
        STREQUALS(shortForm.bindSecretKey.c_str(), "from-cli");
    });

    // An absent flag must not blank a token the document supplied -- without it the server silently
    // stops announcing itself to the masterlist.
    IT("keeps the document's server token when the flag is absent", {
        const auto opts = resolve({{"server-token", "from-config"}}, {"-p", "20050"});
        STREQUALS(opts.bindSecretKey.c_str(), "from-config");
    });

    IT("takes a server token with no document at all", {
        const auto opts = resolve(nlohmann::json::object(), {"-t", "from-cli"});
        STREQUALS(opts.bindSecretKey.c_str(), "from-cli");
    });

    IT("reads the join password from the config document", {
        const auto opts = resolve({{"password", "hunter2"}}, {});
        STREQUALS(opts.bindPassword.c_str(), "hunter2");
    });

    IT("lets the command line override the config document's password", {
        const auto opts = resolve({{"password", "from-config"}}, {"--password", "from-cli"});
        STREQUALS(opts.bindPassword.c_str(), "from-cli");
    });

    // An absent flag must not blank the document's password -- that would open a private server.
    IT("keeps the document's password when the flag is absent", {
        const auto opts = resolve({{"password", "from-config"}}, {"-p", "20050"});
        STREQUALS(opts.bindPassword.c_str(), "from-config");
    });

    IT("resolves the config file path from the command line", {
        Framework::Integrations::Server::InstanceOptions opts = compiledDefaults();

        cxxopts::Options options(opts.modSlug, opts.modHelpText);
        Framework::Integrations::Server::AddCommandLineOptions(options, opts);

        const std::vector<const char *> argv = {"server", "-c", "other.json"};
        const auto result                    = options.parse(static_cast<int>(argv.size()), argv.data());

        EQUALS(result.count("config") > 0, true);
        STREQUALS(result["config"].as<std::string>().c_str(), "other.json");
        EQUALS(result.count("port") > 0, false);
    });

    IT("reads the download URL and package secret from the document and the command line", {
        const auto fromDocument = resolve({{"download-url", "https://cdn.example/m2o"}, {"package-secret", "doc"}}, {});
        STREQUALS(fromDocument.assetDownloadUrl.c_str(), "https://cdn.example/m2o");
        STREQUALS(fromDocument.packageSecret.c_str(), "doc");

        const auto fromArgs = resolve({{"package-secret", "doc"}}, {"--package-secret", "cli", "--download-url", "http://mirror/x"});
        STREQUALS(fromArgs.packageSecret.c_str(), "cli");
        STREQUALS(fromArgs.assetDownloadUrl.c_str(), "http://mirror/x");
    });

    IT("derives the same package key from the same slug and secret", {
        auto opts          = compiledDefaults();
        opts.packageSecret = "secret";
        const auto first   = Framework::Integrations::Server::DerivePackageKey(opts);
        EQUALS(first == Framework::Integrations::Server::DerivePackageKey(opts), true);

        auto otherSecret          = opts;
        otherSecret.packageSecret = "other";
        EQUALS(first != Framework::Integrations::Server::DerivePackageKey(otherSecret), true);

        auto otherSlug    = opts;
        otherSlug.modSlug = "another_mod";
        EQUALS(first != Framework::Integrations::Server::DerivePackageKey(otherSlug), true);

        const Framework::Utils::Crypto::Key zero {};
        EQUALS(first != zero, true);
    });

    IT("derives the package key from the server token when no package secret is set", {
        auto withToken          = compiledDefaults();
        withToken.bindSecretKey = "token";
        auto withSecret          = compiledDefaults();
        withSecret.packageSecret = "token";
        EQUALS(Framework::Integrations::Server::DerivePackageKey(withToken) == Framework::Integrations::Server::DerivePackageKey(withSecret), true);

        auto both          = withToken;
        both.packageSecret = "secret";
        EQUALS(Framework::Integrations::Server::DerivePackageKey(both) != Framework::Integrations::Server::DerivePackageKey(withToken), true);
        EQUALS(Framework::Integrations::Server::DerivePackageKey(withToken) != Framework::Integrations::Server::DerivePackageKey(compiledDefaults()), true);
    });

    IT("warns of a packet handler past 10 ms unless the document says otherwise", {
        EQUALS(resolve({}, {}).slowPacketHandlerWarnMs, 10);
        EQUALS(resolve({{"slow-packet-handler-ms", 0}}, {}).slowPacketHandlerWarnMs, 0);
        EQUALS(resolve({{"slow-packet-handler-ms", 25}}, {}).slowPacketHandlerWarnMs, 25);
    });

    IT("reads the pending-connection pool from the document and the command line", {
        const auto defaults = resolve(nlohmann::json::object(), {});
        EQUALS(defaults.pendingConnections, 32);
        EQUALS(defaults.pendingConnectionsPerAddress, 4);

        const auto fromFile = resolve({{"pending-connections", 64}, {"pending-connections-per-address", 0}}, {});
        EQUALS(fromFile.pendingConnections, 64);
        EQUALS(fromFile.pendingConnectionsPerAddress, 0);

        const auto fromLine = resolve({{"pending-connections", 64}}, {"--pending-connections", "128", "--pending-connections-per-address", "8"});
        EQUALS(fromLine.pendingConnections, 128);
        EQUALS(fromLine.pendingConnectionsPerAddress, 8);
    });

    // Narrowed first, 4294967297 would have become 1 and passed Init's check.
    IT("refuses a pool size in the document that MafiaNet cannot hold", {
        const auto refuses = [&](const nlohmann::json &document) {
            try {
                resolve(document, {});
            }
            catch (const std::out_of_range &) {
                return true;
            }
            return false;
        };
        EQUALS(refuses(nlohmann::json::parse(R"({"pending-connections": 4294967297})")), true);
        EQUALS(refuses(nlohmann::json::parse(R"({"pending-connections-per-address": 18446744073709551615})")), true);
        EQUALS(refuses({{"pending-connections", 70000}}), true);
        EQUALS(refuses({{"pending-connections", 0}}), true);
        EQUALS(refuses({{"pending-connections", 2.5}}), true);
        EQUALS(refuses({{"pending-connections-per-address", -1}}), true);
        EQUALS(refuses({{"pending-connections", 65535}, {"pending-connections-per-address", 0}}), false);
    });

    IT("leaves the thread counts to the machine unless the operator pins them", {
        const auto defaults = resolve(nlohmann::json::object(), {});
        EQUALS(defaults.replicationThreads, -1);
        EQUALS(defaults.backgroundThreads, -1);

        const auto fromFile = resolve({{"replication-threads", 6}, {"background-threads", 0}}, {});
        EQUALS(fromFile.replicationThreads, 6);
        EQUALS(fromFile.backgroundThreads, 0);

        const auto fromLine = resolve({{"replication-threads", 6}}, {"--replication-threads", "2", "--background-threads", "3"});
        EQUALS(fromLine.replicationThreads, 2);
        EQUALS(fromLine.backgroundThreads, 3);
    });

    IT("stays on RakVoice unless the document picks Mumble", {
        const auto defaults = resolve(nlohmann::json::object(), {});
        EQUALS(defaults.voice.backend == Framework::Voice::VoiceBackend::RakVoice, true);
        EQUALS(defaults.voice.Validate().empty(), true);

        const auto explicitRakVoice = resolve(nlohmann::json::parse(R"({"voice": {"backend": "rakvoice", "mumble": {"mode": "external"}}})"), {});
        EQUALS(explicitRakVoice.voice.IsMumble(), false);
    });

    IT("reads an embedded Mumble server from the voice object", {
        const auto opts = resolve(nlohmann::json::parse(R"({"voice": {"backend": "mumble", "mumble": {"port": 0, "host": "voice.example.org", "bind-host": "10.0.0.2", "max-talkers": 24}}})"), {});
        EQUALS(opts.voice.IsMumble(), true);
        EQUALS(opts.voice.mode == Framework::Voice::MumbleMode::Embedded, true);
        EQUALS(opts.voice.port, static_cast<uint16_t>(0));
        STREQUALS(opts.voice.host.c_str(), "voice.example.org");
        STREQUALS(opts.voice.bindHost.c_str(), "10.0.0.2");
        EQUALS(opts.voice.maxTalkersPerListener, static_cast<uint32_t>(24));
        EQUALS(opts.voice.Validate().empty(), true);
    });

    IT("reads an external murmurd from the voice object", {
        const std::string pin(64, 'a');
        nlohmann::json document                           = nlohmann::json::parse(R"({"voice": {"backend": "mumble", "mumble": {"mode": "external", "host": "127.0.0.1", "port": 64739, "password": "hunter2"}}})");
        document["voice"]["mumble"]["certificate-sha256"] = pin;
        const auto opts                                   = resolve(document, {});
        EQUALS(opts.voice.mode == Framework::Voice::MumbleMode::External, true);
        EQUALS(opts.voice.port, static_cast<uint16_t>(64739));
        STREQUALS(opts.voice.password.c_str(), "hunter2");
        STREQUALS(opts.voice.certificateSha256.c_str(), pin.c_str());
        EQUALS(opts.voice.Validate().empty(), true);
        // The defaults a generated server.json documents read back as what they describe.
        const auto described = resolve(nlohmann::json {{"voice", Framework::Integrations::Server::DescribeVoiceConfig(opts.voice)}}, {});
        EQUALS(described.voice.mode == Framework::Voice::MumbleMode::External, true);
        EQUALS(described.voice.port, static_cast<uint16_t>(64739));
        STREQUALS(described.voice.password.c_str(), "hunter2");
    });

    IT("refuses voice settings it cannot use, naming the key", {
        const auto refusal = [&resolve](const char *document) -> std::string {
            try {
                resolve(nlohmann::json::parse(document), {});
            }
            catch (const std::invalid_argument &error) {
                return error.what();
            }
            return {};
        };
        EQUALS(refusal(R"({"voice": {"backend": "teamspeak"}})").find("voice.backend"), static_cast<size_t>(0));
        EQUALS(refusal(R"({"voice": {"mumble": {"mode": "both"}}})").find("voice.mumble.mode"), static_cast<size_t>(0));
        EQUALS(refusal(R"({"voice": {"mumble": {"port": 70000}}})").find("voice.mumble.port"), static_cast<size_t>(0));
        EQUALS(refusal(R"({"voice": {"mumble": {"port": -1}}})").find("voice.mumble.port"), static_cast<size_t>(0));
        EQUALS(refusal(R"({"voice": {"mumble": {"host": 5}}})").find("voice.mumble.host"), static_cast<size_t>(0));
        EQUALS(refusal(R"({"voice": "mumble"})").find("voice"), static_cast<size_t>(0));

        const auto external = resolve(nlohmann::json::parse(R"({"voice": {"backend": "mumble", "mumble": {"mode": "external", "port": 0}}})"), {});
        EQUALS(external.voice.Validate().find("voice.mumble.port"), static_cast<size_t>(0));
        const auto halfCertificate = resolve(nlohmann::json::parse(R"({"voice": {"backend": "mumble", "mumble": {"certificate-file": "voice.pem"}}})"), {});
        EQUALS(halfCertificate.voice.Validate().find("voice.mumble.certificate-file"), static_cast<size_t>(0));
        const auto badPin = resolve(nlohmann::json::parse(R"({"voice": {"backend": "mumble", "mumble": {"certificate-sha256": "abc"}}})"), {});
        EQUALS(badPin.voice.Validate().find("voice.mumble.certificate-sha256"), static_cast<size_t>(0));
    });
});
