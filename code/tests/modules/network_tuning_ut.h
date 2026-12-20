/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "integrations/server/instance.h"
#include "networking/network_server.h"
#include "networking/network_tuning.h"
#include "replication_test_world.h"
#include "voice/server/voice_server.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
    bool ThrowsOnNetwork(const nlohmann::json &network) {
        Framework::Networking::NetworkTuning tuning;
        try {
            Framework::Integrations::Server::ApplyNetworkTuning(network, tuning);
        }
        catch (const std::exception &) {
            return true;
        }
        return false;
    }
} // namespace

MODULE(network_tuning, {
    IT("leaves MafiaNet's server config as it was with the defaults", {
        const Framework::Networking::NetworkTuning tuning;
        MafiaNet::ecs::ServerConfig config;
        tuning.ApplyTo(config);
        const MafiaNet::ecs::ServerConfig untouched;
        EQUALS(config.rankTiers.empty(), true);
        EQUALS(config.rankFacing, untouched.rankFacing);
        EQUALS(config.mutationBytesPerPass, untouched.mutationBytesPerPass);
        EQUALS(config.compressMessages, untouched.compressMessages);
        EQUALS(tuning.Validate().empty(), true);
        EQUALS(tuning.observerRefreshPasses, 1u);
        EQUALS(tuning.unreliableTimeoutMs < 0, true);
        EQUALS(tuning.immediateEvents, false);
        // The voice cap is the relay's own default, not a new one.
        EQUALS(tuning.voiceMaxTalkersPerListener, Framework::Voice::kMaxRelayedTalkers);
        EQUALS(tuning.voiceMaxTalkersPerListener, Framework::Voice::VoiceServer {}.GetMaxTalkersPerListener());
        EQUALS(tuning.voiceRelayBatchMs, 0u);
    });

    IT("copies what is set into the server config and keeps what a mod set for the rest", {
        Framework::Networking::NetworkTuning tuning;
        tuning.rankTiers  = {{16, 3}, {48, 6}, {0, 15}};
        tuning.rankFacing = 2.0f;
        MafiaNet::ecs::ServerConfig config;
        config.mutationBytesPerPass = 9000; // the mod's own
        tuning.ApplyTo(config);
        EQUALS(config.rankTiers.size(), static_cast<size_t>(3));
        EQUALS(config.rankTiers[0].count, 16u);
        EQUALS(config.rankTiers[0].everyTicks, 3u);
        EQUALS(config.rankTiers[2].count, 0u);
        EQUALS(config.rankTiers[2].everyTicks, 15u);
        EQUALS(config.rankFacing, 2.0f);
        EQUALS(config.mutationBytesPerPass, 9000u);
    });

    IT("refuses settings MafiaNet cannot use", {
        Framework::Networking::NetworkTuning tuning;
        tuning.rankTiers = {{16, 0}};
        EQUALS(tuning.Validate().empty(), false);
        tuning            = {};
        tuning.rankFacing = -1.0f;
        EQUALS(tuning.Validate().empty(), false);
        tuning                       = {};
        tuning.observerRefreshPasses = 0;
        EQUALS(tuning.Validate().empty(), false);
        tuning                             = {};
        tuning.observerRefreshMoveFraction = 1.5f;
        EQUALS(tuning.Validate().empty(), false);
        tuning                   = {};
        tuning.voiceRelayBatchMs = Framework::Networking::NetworkTuning::kMaxVoiceRelayBatchMs + 1;
        EQUALS(tuning.Validate().empty(), false);
    });

    IT("reads server.json's network object", {
        const nlohmann::json network = nlohmann::json::parse(R"({
            "rank-tiers": [[16, 3], [48, 6], [0, 15]],
            "rank-facing": 2,
            "mutation-bytes-per-pass": 12000,
            "observer-refresh-passes": 4,
            "observer-refresh-move-fraction": 0.25,
            "unreliable-timeout-ms": 200,
            "immediate-events": true,
            "voice-max-talkers": 4,
            "voice-relay-batch-ms": 10
        })");
        Framework::Networking::NetworkTuning tuning;
        Framework::Integrations::Server::ApplyNetworkTuning(network, tuning);
        EQUALS(tuning.rankTiers.size(), static_cast<size_t>(3));
        EQUALS(tuning.rankTiers[1].count, 48u);
        EQUALS(tuning.rankTiers[1].everyTicks, 6u);
        EQUALS(tuning.rankFacing, 2.0f);
        EQUALS(tuning.mutationBytesPerPass, 12000u);
        EQUALS(tuning.observerRefreshPasses, 4u);
        EQUALS(tuning.observerRefreshMoveFraction, 0.25f);
        EQUALS(tuning.unreliableTimeoutMs, 200);
        EQUALS(tuning.immediateEvents, true);
        EQUALS(tuning.voiceMaxTalkersPerListener, 4u);
        EQUALS(tuning.voiceRelayBatchMs, 10u);
        EQUALS(tuning.Validate().empty(), true);
    });

    IT("reads the network object through the config document, and keeps the defaults without one", {
        Framework::Integrations::Server::InstanceOptions opts;
        Framework::Integrations::Server::ApplyConfigDocument(nlohmann::json::object(), opts);
        EQUALS(opts.network.rankTiers.empty(), true);
        EQUALS(opts.network.voiceMaxTalkersPerListener, Framework::Voice::kMaxRelayedTalkers);

        Framework::Integrations::Server::ApplyConfigDocument(nlohmann::json::parse(R"({"network": {"voice-max-talkers": 4}})"), opts);
        EQUALS(opts.network.voiceMaxTalkersPerListener, 4u);
        EQUALS(opts.network.rankTiers.empty(), true);

        // 0 is a setting of its own: the range alone decides.
        Framework::Integrations::Server::ApplyConfigDocument(nlohmann::json::parse(R"({"network": {"voice-max-talkers": 0}})"), opts);
        EQUALS(opts.network.voiceMaxTalkersPerListener, 0u);
    });

    IT("writes the network object it reads back unchanged", {
        Framework::Networking::NetworkTuning written;
        written.rankTiers                  = {{32, 1}, {0, 4}};
        written.observerRefreshPasses      = 4;
        written.unreliableTimeoutMs        = 200;
        written.voiceMaxTalkersPerListener = 4;
        Framework::Networking::NetworkTuning read;
        Framework::Integrations::Server::ApplyNetworkTuning(Framework::Integrations::Server::DescribeNetworkTuning(written), read);
        EQUALS(read.rankTiers.size(), static_cast<size_t>(2));
        EQUALS(read.rankTiers[1].everyTicks, 4u);
        EQUALS(read.observerRefreshPasses, 4u);
        EQUALS(read.unreliableTimeoutMs, 200);
        EQUALS(read.voiceMaxTalkersPerListener, 4u);

        // The defaults, written as a fresh server.json has them, read back as the defaults.
        Framework::Networking::NetworkTuning defaults;
        Framework::Integrations::Server::ApplyNetworkTuning(Framework::Integrations::Server::DescribeNetworkTuning(Framework::Networking::NetworkTuning {}), defaults);
        EQUALS(defaults.rankTiers.empty(), true);
        EQUALS(defaults.unreliableTimeoutMs, -1);
        EQUALS(defaults.observerRefreshPasses, 1u);
        EQUALS(defaults.voiceMaxTalkersPerListener, Framework::Voice::kMaxRelayedTalkers);
    });

    IT("refuses a network object it would have to guess at", {
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"({"voice-max-talkers": -1})")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"({"mutation-bytes-per-pass": 4294967296})")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"({"rank-tiers": "16:3,0:15"})")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"({"rank-tiers": [[16, 3, 1]]})")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"({"rank-tiers": [[16, -3]]})")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"({"immediate-events": "yes"})")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::parse(R"([1, 2])")), true);
        EQUALS(ThrowsOnNetwork(nlohmann::json::object()), false);
    });

    IT("sends Events RPCs at Immediate only once asked to, and nothing else", {
        Framework::Networking::NetworkServer server;
        using Framework::Networking::Channel;
        EQUALS(server.GetImmediateEvents(), false);
        EQUALS(static_cast<int>(server.SendPriority(MafiaNet::Priority::High, Channel::Events)), static_cast<int>(MafiaNet::Priority::High));

        server.SetImmediateEvents(true);
        EQUALS(static_cast<int>(server.SendPriority(MafiaNet::Priority::High, Channel::Events)), static_cast<int>(MafiaNet::Priority::Immediate));
        // Another priority, or another channel, is the caller's choice and stays.
        EQUALS(static_cast<int>(server.SendPriority(MafiaNet::Priority::Medium, Channel::Events)), static_cast<int>(MafiaNet::Priority::Medium));
        EQUALS(static_cast<int>(server.SendPriority(MafiaNet::Priority::High, Channel::VoiceControl)), static_cast<int>(MafiaNet::Priority::High));
        EQUALS(server.SetUnreliableTimeout(200), true);
    });

    IT("takes the voice relay batching before the relay is attached", {
        Framework::Voice::VoiceServer voice;
        EQUALS(voice.GetRelayBatching(), 0u);
        EQUALS(voice.SetRelayBatching(0), true);
#ifdef RAKVOICE_HAS_RELAY_BATCHING
        EQUALS(voice.SetRelayBatching(10), true);
        EQUALS(voice.GetRelayBatching(), 10u);
#else
        EQUALS(voice.SetRelayBatching(10), false);
        EQUALS(voice.GetRelayBatching(), 0u);
#endif
    });
});
