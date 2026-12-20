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
#include "networking/replication/components.h"
#include "replication_test_world.h"
#include "voice/server/voice_server.h"

#include <mafianet/bit_stream.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace {
    // A Transform through `codec` and back; false when the read refuses what the write produced.
    bool RoundTrip(const MafiaNet::ecs::Codec &codec, const Framework::Networking::Replication::Transform &in, Framework::Networking::Replication::Transform &out, size_t *bits = nullptr) {
        MafiaNet::BitStream stream;
        codec.write(&in, stream, MafiaNet::ecs::WriteContext {});
        if (bits != nullptr) {
            *bits = stream.GetNumberOfBitsUsed();
        }
        MafiaNet::ecs::ReadContext context;
        return codec.read(&out, stream, context);
    }

    float Distance(const glm::vec3 &a, const glm::vec3 &b) {
        return glm::length(a - b);
    }

    // The angle between two rotations, in degrees.
    float AngleBetween(const glm::quat &a, const glm::quat &b) {
        const float dot = std::fabs(glm::dot(glm::normalize(a), glm::normalize(b)));
        return glm::degrees(2.0f * std::acos(std::min(1.0f, dot)));
    }

    // Whether this MafiaNet build has relay batching. Decided here, not inside a test: MSVC does not
    // take a preprocessor directive within a macro's arguments.
#ifdef RAKVOICE_HAS_RELAY_BATCHING
    constexpr bool kHasRelayBatching = true;
#else
    constexpr bool kHasRelayBatching = false;
#endif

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

    IT("keeps the build token peers without a protocol tag compute, and tells tagged ones apart", {
        using Framework::Networking::NetworkPeer;
        const std::string plain = NetworkPeer::BuildToken("game", "1.0", "45.1.0", "2.0.0", 7);
        STREQUALS(NetworkPeer::BuildToken("game", "1.0", "45.1.0", "2.0.0", 7, "").c_str(), plain.c_str());
        const std::string tagged = NetworkPeer::BuildToken("game", "1.0", "45.1.0", "2.0.0", 7, Framework::Networking::Replication::TransformCodecTag(1.0f));
        EQUALS(tagged == plain, false);
        EQUALS(tagged == NetworkPeer::BuildToken("game", "1.0", "45.1.0", "2.0.0", 7, Framework::Networking::Replication::TransformCodecTag(0.01f)), false);
    });

    IT("names the Transform codec by its step, and the float codec as before", {
        using namespace Framework::Networking::Replication;
        STREQUALS(MakeTransformCodec(0.0f).id.c_str(), "fw.transform");
        EQUALS(TransformCodecTag(0.0f).empty(), true);
        STREQUALS(MakeTransformCodec(1.0f).id.c_str(), "fw.transform.q:1");
        STREQUALS(MakeTransformCodec(0.01f).id.c_str(), TransformCodecTag(0.01f).c_str());
        EQUALS(TransformCodecTag(0.01f) == TransformCodecTag(0.001f), false);
        EQUALS(IsValidTransformQuantizationStep(0.0f), true);
        EQUALS(IsValidTransformQuantizationStep(0.01f), true);
        EQUALS(IsValidTransformQuantizationStep(-1.0f), false);
        EQUALS(IsValidTransformQuantizationStep(std::nanf("")), false);
        EQUALS(IsValidTransformQuantizationStep(INFINITY), false);
    });

    IT("quantizes a Transform to within half a step, and a rotation to a fraction of a degree", {
        using namespace Framework::Networking::Replication;
        const MafiaNet::ecs::Codec codec = MakeTransformCodec(0.01f);
        Transform in;
        in.position = glm::vec3(1234.567f, -89.123f, 4.005f);
        in.velocity = glm::vec3(-3.21f, 0.0f, 12.5f);
        in.rotation = glm::normalize(glm::quat(0.3f, -0.5f, 0.7f, 0.2f));
        Transform out;
        size_t bits = 0;
        EQUALS(RoundTrip(codec, in, out, &bits), true);
        EQUALS(Distance(in.position, out.position) <= 0.0087f, true); // half a step on each axis
        EQUALS(Distance(in.velocity, out.velocity) <= 0.0087f, true);
        EQUALS(AngleBetween(in.rotation, out.rotation) < 0.25f, true);
        // Two flags, 3 x 22 + 3 x 16 bits, then 2 + 3 x 10 bits: 148 bits against 320 for the floats.
        EQUALS(bits, static_cast<size_t>(148));

        size_t floatBits = 0;
        Transform exact;
        EQUALS(RoundTrip(MakeTransformCodec(0.0f), in, exact, &floatBits), true);
        EQUALS(floatBits, static_cast<size_t>(320));
        EQUALS(exact.position == in.position, true);
    });

    IT("sends what the quantized codec cannot hold as floats, and a broken rotation as the identity", {
        using namespace Framework::Networking::Replication;
        const MafiaNet::ecs::Codec codec = MakeTransformCodec(1.0f);
        Transform in;
        in.position = glm::vec3(5.0e7f, 1.0f, -2.0f); // past 2^21 steps
        in.velocity = glm::vec3(1.0e6f, 0.0f, 0.0f);  // past 2^15 steps a second
        in.rotation = glm::quat(0.0f, 0.0f, 0.0f, 0.0f);
        Transform out;
        EQUALS(RoundTrip(codec, in, out), true);
        EQUALS(out.position == in.position, true);
        EQUALS(out.velocity == in.velocity, true);
        EQUALS(AngleBetween(out.rotation, glm::identity<glm::quat>()) < 0.01f, true);
    });

    IT("refuses a quantized rotation no unit quaternion could have sent", {
        using namespace Framework::Networking::Replication;
        const MafiaNet::ecs::Codec codec = MakeTransformCodec(1.0f);
        MafiaNet::BitStream stream;
        // Both vectors quantized at 0, then a rotation whose three small components are all at the
        // top of their range: their squares sum to 1.5.
        stream.Write(true);
        for (int i = 0; i < 3; i++) {
            const uint32_t zero = 1u << 21;
            stream.WriteBits(reinterpret_cast<const unsigned char *>(&zero), 22);
        }
        stream.Write(true);
        for (int i = 0; i < 3; i++) {
            const uint32_t zero = 1u << 15;
            stream.WriteBits(reinterpret_cast<const unsigned char *>(&zero), 16);
        }
        const uint32_t largest = 3, top = 1022;
        stream.WriteBits(reinterpret_cast<const unsigned char *>(&largest), 2);
        for (int i = 0; i < 3; i++) {
            stream.WriteBits(reinterpret_cast<const unsigned char *>(&top), 10);
        }
        Transform out;
        MafiaNet::ecs::ReadContext context;
        EQUALS(codec.read(&out, stream, context), false);
    });

    IT("puts the quantized codec on Transform at Start and refuses to change it afterwards", {
        TestWorld::Server server(false);
        EQUALS(server.manager->SetTransformQuantization(-1.0f), false);
        EQUALS(server.manager->SetTransformQuantization(0.01f), true);
        EQUALS(server.manager->GetTransformQuantization(), 0.01f);
        server.manager->Start();
        const auto *codec = server.manager->Flecs().component<Framework::Networking::Replication::Transform>().try_get<MafiaNet::ecs::Codec>();
        EQUALS(codec != nullptr, true);
        STREQUALS(codec->id.c_str(), "fw.transform.q:0.01");
        EQUALS(server.manager->SetTransformQuantization(1.0f), false);
        EQUALS(server.manager->GetTransformQuantization(), 0.01f);
    });

    IT("keeps the float Transform codec on a server that sets no step", {
        TestWorld::Server server;
        const auto *codec = server.manager->Flecs().component<Framework::Networking::Replication::Transform>().try_get<MafiaNet::ecs::Codec>();
        EQUALS(codec != nullptr, true);
        STREQUALS(codec->id.c_str(), "fw.transform");
    });

    IT("takes the voice relay batching before the relay is attached", {
        Framework::Voice::VoiceServer voice;
        EQUALS(voice.GetRelayBatching(), 0u);
        EQUALS(voice.SetRelayBatching(0), true);
        EQUALS(voice.SetRelayBatching(10), kHasRelayBatching);
        EQUALS(voice.GetRelayBatching(), kHasRelayBatching ? 10u : 0u);
    });
});
