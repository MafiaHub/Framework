/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "connection_admission_ut.h"
#include "integrations/shared/rpc/emit_script_event.h"
#include "networking/network_client.h"
#include "networking/network_peer.h"
#include "networking/network_server.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"
#include "networking/rpc/chat_message.h"
#include "networking/rpc/client_identity.h"
#include "networking/rpc/client_join.h"
#include "networking/rpc/client_spawn_ready.h"
#include "networking/rpc/rpc_identifier.h"
#include "networking/rpc/server_resources.h"
#include "networking/rpc/voice_settings.h"
#include "networking/sender.h"

#include <mafianet/bit_stream.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace NetworkPacketsTest {
    // What the handler tests count on the sender's avatar.
    struct Messages {
        int count = 0;
    };
    struct Avatar final {
        static constexpr const char *kTypeName = "Test::NetworkPackets::Avatar";
        static void Init(flecs::entity entity) {
            entity.set<Messages>({});
        }
    };

    // A payload of values that are quantized on the wire: a compressed float and a normalized quaternion.
    struct Quantized {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::NetworkPackets::Quantized");
        std::uint32_t sequence = 0;
        float ratio            = 0.0f;
        float w = 1.0f, x = 0.0f, y = 0.0f, z = 0.0f;

        // A distinct ratio in [-1, 1] and a distinct unit quaternion for every sequence number.
        void Set(std::uint32_t value) {
            sequence          = value;
            ratio             = static_cast<float>(value) / 500.0f - 1.0f;
            const float angle = 0.003f * static_cast<float>(value) + 0.1f;
            const float tilt  = 0.0017f * static_cast<float>(value);
            w                 = std::cos(angle);
            x                 = std::sin(angle) * std::cos(tilt);
            y                 = std::sin(angle) * std::sin(tilt);
            z                 = 0.0f;
        }
        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, sequence);
            bs->SerializeCompressed(write, ratio);
            bs->SerializeNormQuat(write, w, x, y, z);
        }
    };

    // The handler form that is given the packet is a client's. On a server it would run on the packet thread past
    // the short-payload check, the shutdown check and the timing, so neither a NetworkServer nor the NetworkPeer a
    // mod gets from CoreModules offers it.
    template <typename Peer>
    concept TakesPacketHandlers = requires(Peer &peer, fu2::function<void(MafiaNet::BitStream *, MafiaNet::Packet *)> raw, fu2::function<void(const Framework::Networking::RPC::ChatMessage &, MafiaNet::Packet *) const> typed) {
        peer.RegisterRawRPC(Framework::Networking::RPC::Identifier {}, std::move(raw));
        peer.template RegisterRPC<Framework::Networking::RPC::ChatMessage>(std::move(typed));
    };
    static_assert(TakesPacketHandlers<Framework::Networking::NetworkClient>);
    static_assert(!TakesPacketHandlers<Framework::Networking::NetworkPeer>);
    static_assert(!TakesPacketHandlers<Framework::Networking::NetworkServer>);

    // A loopback server with one connected client, as the admission tests stand them up.
    struct Loopback final {
        ConnectionAdmissionRig rig;
        Framework::Networking::NetworkServer &server;
        Framework::Networking::NetworkClient &client;

        Loopback(): rig(), server((rig.StartServer(false), *rig.server)), client(*rig.client) {
            Framework::Networking::Replication::EntityRegistry::Get().Register<Avatar>();
            // An entity has its id (a network id) while replication runs.
            server.GetReplicationManager()->Start();
        }

        bool Connect() {
            return rig.port != 0 && rig.Connect("") && rig.PumpUntil([this] {
                return rig.seen.clientConnected && server.GetPlayerCount() == 1u;
            });
        }

        MafiaNet::PeerGuid ClientGuid() const {
            return MafiaNet::ToPeerGuid(client.GetPeer()->GetMyGUID());
        }
    };
} // namespace NetworkPacketsTest

// Networking wire-format tests: the ID_TIMESTAMP packet-id offset (a wrong skip width once read the
// id mid-timestamp and faked an ID_CONNECTION_LOST), plus serialize/deserialize round-trips of the
// RPC payloads so a write/read asymmetry can't slip through.
MODULE(network_packets, {

    IT("resolves the packet id after a full ID_TIMESTAMP + Time prefix", {
        std::vector<uint8_t> buf;
        buf.push_back(ID_TIMESTAMP);
        for (size_t i = 0; i < sizeof(MafiaNet::Time); i++) {
            buf.push_back(static_cast<uint8_t>(0x80 + i)); // arbitrary timestamp bytes
        }
        buf.push_back(static_cast<uint8_t>(ID_ECS_REPLICATION));
        buf.push_back(0x42);

        const int offset = Framework::Networking::NetworkPeer::ResolvePacketDataOffset(buf.data(), static_cast<uint32_t>(buf.size()));
        EQUALS(offset, 1 + static_cast<int>(sizeof(MafiaNet::Time)));
        // The decisive check: the byte at the offset is the real id, not a timestamp byte.
        EQUALS(buf[static_cast<size_t>(offset)], static_cast<uint8_t>(ID_ECS_REPLICATION));
    });

    IT("returns offset 0 for a packet without a timestamp", {
        std::vector<uint8_t> buf = {static_cast<uint8_t>(ID_CONNECTION_REQUEST_ACCEPTED), 0x01, 0x02};
        EQUALS(Framework::Networking::NetworkPeer::ResolvePacketDataOffset(buf.data(), static_cast<uint32_t>(buf.size())), 0);
    });

    IT("rejects a truncated ID_TIMESTAMP frame", {
        // Starts with ID_TIMESTAMP but can't hold the 8-byte Time plus a real id: malformed -> -1.
        std::vector<uint8_t> buf = {static_cast<uint8_t>(ID_TIMESTAMP), 0x00, 0x01};
        EQUALS(Framework::Networking::NetworkPeer::ResolvePacketDataOffset(buf.data(), static_cast<uint32_t>(buf.size())), -1);
    });

    IT("rejects an empty datagram", {
        EQUALS(Framework::Networking::NetworkPeer::ResolvePacketDataOffset(nullptr, 0), -1);
    });

    IT("lets only application ids sit behind a timestamp", {
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_ECS_REPLICATION), false);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_USER_PACKET_ENUM), true);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_USER_PACKET_ENUM + 5), true);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_NEW_INCOMING_CONNECTION), false);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_CONNECTION_LOST), false);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_DISCONNECTION_NOTIFICATION), false);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_SESSION_CONFIG_REQUEST), false);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_SESSION_CONFIG_ABANDONED), false);
        EQUALS(Framework::Networking::NetworkPeer::IsAllowedBehindTimestamp(ID_READY_EVENT_SET), false);
    });

    IT("dispatches voice frames without unknown-packet spam and logs unclaimed packets", {
        Framework::Networking::NetworkServer server;
        struct Shutdown {
            Framework::Networking::NetworkServer &server;
            ~Shutdown() {
                server.Shutdown();
            }
        } shutdown {server};
        // An ephemeral loopback socket lets Receive() drain injected packets without a client.
        MafiaNet::SocketDescriptor socket(0, "127.0.0.1");
        EQUALS(server.GetPeer()->Startup(1, &socket, 1), MafiaNet::RAKNET_STARTED);

        // The test runner pauses logging; capture its synchronous null logger without opening files.
        auto logger = Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING, false);
        auto logs = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8);
        logs->set_pattern("%v");
        struct RestoreLogger {
            std::shared_ptr<spdlog::logger> logger;
            spdlog::level::level_enum level;
            ~RestoreLogger() {
                logger->sinks().pop_back();
                logger->set_level(level);
            }
        } restoreLogger {logger, logger->level()};
        logger->sinks().push_back(logs);
        logger->set_level(spdlog::level::trace);

        auto enqueue = [&](uint8_t id) {
            auto *packet = server.GetPeer()->AllocatePacket(1);
            packet->data[0] = id;
            server.GetPeer()->PushBackPacket(packet, false);
        };
        int voiceFrames = 0;
        int declinedPackets = 0;
        server.SetUnknownPacketHandler([&](MafiaNet::Packet *packet) {
            if (packet->data[server.GetPacketDataOffset()] == ID_RAKVOICE_RELAY_DATA) {
                ++voiceFrames;
                return true;
            }
            ++declinedPackets;
            return false;
        });

        for (int i = 0; i < 100; ++i) {
            enqueue(ID_RAKVOICE_RELAY_DATA);
        }
        server.DrainPackets();
        EQUALS(voiceFrames, 100);
        EQUALS(logs->last_raw().empty(), true);

        enqueue(Framework::Networking::kFirstProjectMessageId);
        server.DrainPackets();
        EQUALS(declinedPackets, 1);
        EQUALS(logs->last_raw().size(), static_cast<size_t>(1));
        EQUALS(logs->last_formatted()[0].find("Received unknown packet " + std::to_string(Framework::Networking::kFirstProjectMessageId)), static_cast<size_t>(0));

        // A known id still gets a diagnostic when no application handler claims it.
        server.SetUnknownPacketHandler({});
        enqueue(ID_RAKVOICE_RELAY_DATA);
        server.DrainPackets();
        EQUALS(logs->last_raw().size(), static_cast<size_t>(2));
        EQUALS(logs->last_formatted()[1].find("Received unknown packet " + std::to_string(ID_RAKVOICE_RELAY_DATA)), static_cast<size_t>(0));
    });

    IT("hands a server handler the sender and the world", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        Framework::Networking::Replication::World &world = net.server.GetReplicationManager()->GetWorld();
        uint64_t avatarId         = 0;
        {
            auto avatar = world.Create<NetworkPacketsTest::Avatar>();
            avatarId    = avatar.Id();
            net.server.GetReplicationManager()->SetViewer(net.ClientGuid(), avatarId);
        }

        int calls = 0;
        MafiaNet::PeerGuid seenGuid = MafiaNet::UNASSIGNED_PEER_GUID;
        uint64_t seenAvatar = 0;
        const Framework::Networking::Replication::World *seenWorld = nullptr;
        bool seenSlot       = false;
        std::string seenText;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &message, Framework::Networking::Sender sender, Framework::Networking::Replication::World &handlerWorld) {
            ++calls;
            seenGuid   = sender.Guid();
            seenWorld  = &handlerWorld;
            // The connection as MafiaNet names it carries the slot the ready event is keyed on.
            seenSlot   = sender.Connection().systemIndex == net.server.GetPeer()->GetGuidFromSystemAddress(net.server.GetPeer()->GetSystemAddressFromGuid(sender.Connection())).systemIndex && sender.Connection().systemIndex != static_cast<MafiaNet::SystemIndex>(-1);
            seenAvatar = sender.Avatar();
            seenText   = message.text;
            if (auto avatar = handlerWorld.Write<NetworkPacketsTest::Avatar>(sender.Avatar())) {
                avatar.Modify<NetworkPacketsTest::Messages>([](NetworkPacketsTest::Messages &messages) {
                    ++messages.count;
                });
            }
        });

        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Lumos";
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return calls > 0; }), true);

        EQUALS(calls, 1);
        EQUALS(seenGuid == net.ClientGuid(), true);
        EQUALS(seenAvatar, avatarId);
        EQUALS(seenSlot, true);
        STREQUALS(seenText.c_str(), "Lumos");
        EQUALS(seenWorld == &world, true);
        auto avatar = world.Read<NetworkPacketsTest::Avatar>(avatarId);
        EQUALS(static_cast<bool>(avatar), true);
        EQUALS(avatar.Get<NetworkPacketsTest::Messages>()->count, 1);
    });

    IT("warns of a handler that holds up the packets behind it, once for a burst, naming its RPC", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        auto logger = Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING, false);
        auto logs   = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8);
        logs->set_pattern("%v");
        struct RestoreLogger {
            std::shared_ptr<spdlog::logger> logger;
            spdlog::level::level_enum level;
            ~RestoreLogger() {
                logger->sinks().pop_back();
                logger->set_level(level);
            }
        } restoreLogger {logger, logger->level()};
        logger->sinks().push_back(logs);
        logger->set_level(spdlog::level::warn);

        int calls = 0;
        int sleepMs = 30;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++calls;
            std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
        });
        const auto slowWarnings = [&] {
            int count = 0;
            for (const std::string &line : logs->last_formatted()) {
                count += line.find("Packet handler for RPC") != std::string::npos ? 1 : 0;
            }
            return count;
        };
        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Lumos";

        // Under the threshold, which is far above what a stalled runner adds to a handler that does nothing:
        // nothing to say.
        net.server.SetSlowHandlerWarnMs(5000);
        sleepMs = 0;
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return calls == 1; }), true);
        EQUALS(slowWarnings(), 0);
        net.server.SetSlowHandlerWarnMs(10);

        // Three slow ones in a row are one line, which carries the digest of the RPC's identifier.
        sleepMs = 30;
        for (int i = 0; i < 3; ++i) {
            net.client.BroadcastRPC(message);
        }
        EQUALS(net.rig.PumpUntil([&] { return calls == 4; }), true);
        EQUALS(slowWarnings(), 1);
        char digest[32];
        snprintf(digest, sizeof(digest), "%016llx", static_cast<unsigned long long>(Framework::Networking::RPC::ChatMessage::kIdentifier.digest));
        const std::vector<std::string> lines = logs->last_formatted();
        const bool named                     = std::any_of(lines.begin(), lines.end(), [&](const std::string &line) {
            return line.find(std::string("Packet handler for RPC ") + digest) != std::string::npos;
        });
        EQUALS(named, true);

        // Switched off, a slow handler is nobody's business.
        net.server.SetSlowHandlerWarnMs(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return calls == 5; }), true);
        EQUALS(slowWarnings(), 1);
    });

    IT("drops the RPCs a client sends over the message limit, and lets it carry on once it slows down", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);
        // Twenty at once, and a refill of five a second. The flood threshold is out of reach.
        net.server.SetMessageLimit(5, 20, 10000);

        int calls = 0;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++calls;
        });
        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Lumos";
        for (int i = 0; i < 100; ++i) {
            net.client.BroadcastRPC(message);
        }
        EQUALS(net.rig.PumpUntil([&] { return static_cast<uint64_t>(calls) + net.server.RPCsRateLimited() == 100u; }), true);
        GREATEREQ(calls, 20);
        // Plus what a slow runner's seconds refill.
        LESSER(calls, 60);
        EQUALS(net.server.GetPlayerCount(), 1u);

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const int before = calls;
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return calls == before + 1; }), true);
    });

    IT("never drops for the rate what a client sends once and takes as received, but still closes on a flood of it", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);
        // One message, and the next a second later.
        net.server.SetMessageLimit(1, 1, 0);

        int chats       = 0;
        int joins       = 0;
        int readys      = 0;
        int tiers       = 0;
        int preferences = 0;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++chats;
        });
        net.server.RegisterRPC<Framework::Networking::RPC::ClientJoin>([&](const Framework::Networking::RPC::ClientJoin &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++joins;
        });
        net.server.RegisterRPC<Framework::Networking::RPC::ClientSpawnReady>([&](const Framework::Networking::RPC::ClientSpawnReady &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++readys;
        });
        net.server.RegisterRPC<Framework::Networking::RPC::VoiceTierRequest>([&](const Framework::Networking::RPC::VoiceTierRequest &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++tiers;
        });
        net.server.RegisterRPC<Framework::Networking::RPC::VoicePreference>([&](const Framework::Networking::RPC::VoicePreference &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++preferences;
        });
        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Lumos";
        Framework::Networking::RPC::ClientJoin join;
        Framework::Networking::RPC::ClientSpawnReady ready;
        Framework::Networking::RPC::VoiceTierRequest tier;
        Framework::Networking::RPC::VoicePreference preference;
        for (int i = 0; i < 20; ++i) {
            net.client.BroadcastRPC(message);
        }
        net.client.BroadcastRPC(join);
        net.client.BroadcastRPC(ready);
        net.client.BroadcastRPC(tier);
        net.client.BroadcastRPC(preference);
        EQUALS(net.rig.PumpUntil([&] { return preferences == 1; }), true);
        EQUALS(joins, 1);
        EQUALS(readys, 1);
        EQUALS(tiers, 1);
        EQUALS(static_cast<uint64_t>(chats) + net.server.RPCsRateLimited(), uint64_t {20});
        GREATER(net.server.RPCsRateLimited(), uint64_t {0});

        net.server.SetMessageLimit(1, 1, 50);
        for (int i = 0; i < 500; ++i) {
            net.client.BroadcastRPC(preference);
        }
        EQUALS(net.rig.PumpUntil([&] { return net.server.GetPlayerCount() == 0u && net.rig.seen.reason == Framework::Networking::DisconnectionReason::KICKED_CUSTOM; }), true);
        LESSER(preferences, 60);
    });

    IT("closes the connection of a client that floods RPCs, and tells it why", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);
        net.server.SetMessageLimit(10, 10, 50);

        int calls = 0;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++calls;
        });
        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Lumos";
        for (int i = 0; i < 500; ++i) {
            net.client.BroadcastRPC(message);
        }
        // All of them wait in the peer before any is handled, so what follows the flood is in the queue already.
        // Connecting may have left something there too, so 500 can be one short of them all: until no more come.
        const auto deadline  = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        auto lastCame        = std::chrono::steady_clock::now();
        unsigned int waiting = 0;
        while ((waiting < 500u || std::chrono::steady_clock::now() - lastCame < std::chrono::milliseconds(300)) && std::chrono::steady_clock::now() < deadline) {
            if (const unsigned int now = net.server.GetPeer()->GetReceiveBufferSize(); now != waiting) {
                waiting  = now;
                lastCame = std::chrono::steady_clock::now();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        GREATEREQ(net.server.GetPeer()->GetReceiveBufferSize(), 500u);
        EQUALS(net.rig.PumpUntil([&] { return net.server.GetPlayerCount() == 0u && net.rig.seen.reason == Framework::Networking::DisconnectionReason::KICKED_CUSTOM; }), true);
        STREQUALS(net.rig.seen.customReason.c_str(), "Too many messages sent to the server.");
        LESSER(calls, 50);
        // Those queued behind the one that ended it were dropped too, and are counted.
        EQUALS(static_cast<uint64_t>(calls) + net.server.RPCsRateLimited(), uint64_t {500});
    });

    IT("tells a payload whose read ran past what was sent from one that was all there", {
        Framework::Networking::RPC::ChatMessage sent {};
        sent.text   = "Lumos";
        sent.author = "Hermione";
        MafiaNet::BitStream whole;
        sent.Serialize(&whole, true);
        const unsigned int bytes = whole.GetNumberOfBytesUsed();

        Framework::Networking::RPC::ChatMessage read {};
        EQUALS(Framework::Networking::RPC::ReadChecked(&whole, read), true);
        STREQUALS(read.text.c_str(), "Lumos");
        STREQUALS(read.author.c_str(), "Hermione");
        EQUALS(whole.GetNumberOfUnreadBits(), 0u);

        // Cut anywhere, a read runs past the end; no length passes by accident.
        unsigned int accepted = 0;
        for (unsigned int length = 0; length < bytes; ++length) {
            MafiaNet::BitStream cut(whole.GetData(), length, true);
            Framework::Networking::RPC::ChatMessage partial {};
            accepted += Framework::Networking::RPC::ReadChecked(&cut, partial) ? 1 : 0;
        }
        EQUALS(accepted, 0u);

        // What follows a payload is not the payload's business, and is left where it is.
        MafiaNet::BitStream followed;
        sent.Serialize(&followed, true);
        const MafiaNet::BitSize_t end = followed.GetNumberOfBitsUsed();
        followed.Write(static_cast<std::uint32_t>(42));
        Framework::Networking::RPC::ChatMessage again {};
        EQUALS(Framework::Networking::RPC::ReadChecked(&followed, again), true);
        EQUALS(followed.GetReadOffset(), end);
        std::uint32_t tail = 0;
        EQUALS(followed.Read(tail), true);
        EQUALS(tail, 42u);

        // A payload with nothing in it is all there in an empty stream.
        MafiaNet::BitStream empty;
        Framework::Networking::RPC::ClientJoin join {};
        EQUALS(Framework::Networking::RPC::ReadChecked(&empty, join), true);

        // Decoding starts where the stream's reader stands, not at its first bit.
        MafiaNet::BitStream prefixed;
        prefixed.Write(true);
        sent.Serialize(&prefixed, true);
        bool flag = false;
        prefixed.Read(flag);
        Framework::Networking::RPC::ChatMessage after {};
        EQUALS(Framework::Networking::RPC::ReadChecked(&prefixed, after), true);
        STREQUALS(after.text.c_str(), "Lumos");

        // A decode leaves nothing behind for the next one on this thread to read as its own.
        MafiaNet::BitStream nothing;
        Framework::Networking::RPC::ChatMessage fromNothing {};
        EQUALS(Framework::Networking::RPC::ReadChecked(&nothing, fromNothing), false);
        STREQUALS(fromNothing.text.c_str(), "");
    });

    IT("accepts a payload of quantized values, which do not write back the bits they were read from", {
        // A compressed float keeps 16 bits and a normalized quaternion three 16-bit components: decoded and
        // written again, neither gives the same bits for every input, and a Serialize that changes what it
        // writes gives the handler something else than was sent. Only the read counts.
        unsigned int refusedWhole = 0;
        unsigned int acceptedCut  = 0;
        unsigned int cuts         = 0;
        for (int i = 0; i < 1000; ++i) {
            NetworkPacketsTest::Quantized sent;
            sent.Set(static_cast<std::uint32_t>(i));
            MafiaNet::BitStream whole;
            sent.Serialize(&whole, true);
            NetworkPacketsTest::Quantized read;
            refusedWhole += Framework::Networking::RPC::ReadChecked(&whole, read) && read.sequence == static_cast<std::uint32_t>(i) ? 0 : 1;
            for (unsigned int length = 0; length < whole.GetNumberOfBytesUsed(); ++length) {
                MafiaNet::BitStream cut(whole.GetData(), length, true);
                NetworkPacketsTest::Quantized partial;
                acceptedCut += Framework::Networking::RPC::ReadChecked(&cut, partial) ? 1 : 0;
                ++cuts;
            }
        }
        EQUALS(refusedWhole, 0u);
        EQUALS(acceptedCut, 0u);
        GREATER(cuts, 10000u);
    });

    IT("hands a handler every quantized payload a client sends", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        std::vector<bool> seen(1000, false);
        int calls      = 0;
        int mismatched = 0;
        net.server.RegisterRPC<NetworkPacketsTest::Quantized>([&](const NetworkPacketsTest::Quantized &payload, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++calls;
            NetworkPacketsTest::Quantized expected;
            expected.Set(payload.sequence);
            // As far as 16 bits carry them; w is not sent but worked out from the other three, so it is the
            // coarsest where it is smallest.
            const bool close = std::abs(payload.ratio - expected.ratio) < 0.001f && std::abs(payload.w - expected.w) < 0.02f && std::abs(payload.x - expected.x) < 0.001f && std::abs(payload.y - expected.y) < 0.001f
                            && std::abs(payload.z - expected.z) < 0.001f;
            mismatched += close ? 0 : 1;
            if (payload.sequence < seen.size()) {
                seen[payload.sequence] = true;
            }
        });
        for (std::uint32_t i = 0; i < 1000; ++i) {
            NetworkPacketsTest::Quantized payload;
            payload.Set(i);
            net.client.BroadcastRPC(payload);
        }
        EQUALS(net.rig.PumpUntil([&] { return calls >= 1000; }), true);
        EQUALS(calls, 1000);
        EQUALS(static_cast<int>(std::count(seen.begin(), seen.end(), true)), 1000);
        EQUALS(mismatched, 0);
        EQUALS(net.server.ShortPayloadsDropped(), std::uint64_t {0});
    });

    IT("names the server a client is connected to, for as long as it is", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.client.GetServerGuid() == MafiaNet::UNASSIGNED_RAKNET_GUID, true);
        EQUALS(net.Connect(), true);
        EQUALS(net.client.GetServerGuid() == net.server.GetPeer()->GetMyGUID(), true);
        EQUALS(static_cast<bool>(net.client.Disconnect()), true);
        EQUALS(net.client.GetServerGuid() == MafiaNet::UNASSIGNED_RAKNET_GUID, true);
    });

    IT("drops an RPC whose payload was cut short before its handler, counts it and says so", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        auto logger = Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING, false);
        auto logs   = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8);
        logs->set_pattern("%v");
        struct RestoreLogger {
            std::shared_ptr<spdlog::logger> logger;
            spdlog::level::level_enum level;
            ~RestoreLogger() {
                logger->sinks().pop_back();
                logger->set_level(level);
            }
        } restoreLogger {logger, logger->level()};
        logger->sinks().push_back(logs);
        logger->set_level(spdlog::level::warn);

        std::vector<std::string> texts;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &message, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            texts.push_back(message.text);
        });
        int rawCalls = 0;
        net.server.RegisterRawRPC(FW_RPC_IDENTIFIER("Test::NetworkPackets::Raw"), [&](MafiaNet::BitStream *, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
            ++rawCalls;
        });

        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Lumos";
        MafiaNet::BitStream whole;
        message.Serialize(&whole, true);
        const MafiaNet::RakNetGUID server = net.client.GetServerGuid();
        // Three that stop part of the way, then a raw one with nothing in it, then one in order.
        for (const unsigned int length : {0u, 2u, whole.GetNumberOfBytesUsed() - 1}) {
            MafiaNet::BitStream cut(whole.GetData(), length, true);
            net.client.SendRawRPC(Framework::Networking::RPC::ChatMessage::kIdentifier, cut, server);
        }
        MafiaNet::BitStream nothing;
        net.client.SendRawRPC(FW_RPC_IDENTIFIER("Test::NetworkPackets::Raw"), nothing, server);
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return !texts.empty(); }), true);

        EQUALS(texts.size(), static_cast<size_t>(1));
        STREQUALS(texts.empty() ? "" : texts.front().c_str(), "Lumos");
        // A raw handler decodes for itself, and is handed even an empty stream.
        EQUALS(rawCalls, 1);
        // All three are counted, however the warnings fell: those are at most one a second, so how many
        // lines three drops make depends on how long the drain took. The first names the RPC.
        EQUALS(net.server.ShortPayloadsDropped(), std::uint64_t {3});
        int warnings = 0;
        bool named   = false;
        char digest[32];
        snprintf(digest, sizeof(digest), "%016llx", static_cast<unsigned long long>(Framework::Networking::RPC::ChatMessage::kIdentifier.digest));
        for (const std::string &line : logs->last_formatted()) {
            if (line.find("whose payload was cut short") != std::string::npos) {
                ++warnings;
                named = named || line.find(digest) != std::string::npos;
            }
        }
        GREATEREQ(warnings, 1);
        LESSEREQ(warnings, 3);
        EQUALS(named, true);
    });

    IT("loses only its own packet when a handler throws, with nothing left held", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        auto logger = Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING, false);
        auto logs   = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8);
        logs->set_pattern("%v");
        struct RestoreLogger {
            std::shared_ptr<spdlog::logger> logger;
            spdlog::level::level_enum level;
            ~RestoreLogger() {
                logger->sinks().pop_back();
                logger->set_level(level);
            }
        } restoreLogger {logger, logger->level()};
        logger->sinks().push_back(logs);
        logger->set_level(spdlog::level::err);

        Framework::Networking::Replication::World &world = net.server.GetReplicationManager()->GetWorld();
        uint64_t avatarId         = 0;
        {
            auto avatar = world.Create<NetworkPacketsTest::Avatar>();
            avatarId    = avatar.Id();
            net.server.GetReplicationManager()->SetViewer(net.ClientGuid(), avatarId);
        }
        std::vector<std::string> handled;
        int deferredRan = 0;
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &message, Framework::Networking::Sender sender, Framework::Networking::Replication::World &handlerWorld) {
            auto avatar = handlerWorld.Write<NetworkPacketsTest::Avatar>(sender.Avatar());
            if (message.text == "throw") {
                // With an entity held and work put off until it is let go, as a real handler may have.
                Framework::Networking::Replication::World::WhenNoneHeld([&] {
                    ++deferredRan;
                });
                throw std::runtime_error("the handler gave up");
            }
            avatar.Modify<NetworkPacketsTest::Messages>([](NetworkPacketsTest::Messages &messages) {
                ++messages.count;
            });
            handled.push_back(message.text);
        });

        Framework::Networking::RPC::ChatMessage message {};
        message.text = "throw";
        net.client.BroadcastRPC(message);
        message.text = "after";
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return !handled.empty(); }), true);

        EQUALS(handled.size(), static_cast<size_t>(1));
        STREQUALS(handled.empty() ? "" : handled.front().c_str(), "after");
        // The handle went with the unwinding, and what was put off ran when it did.
        EQUALS(world.HeldByThisThread(), false);
        EQUALS(deferredRan, 1);
        int messages = 0;
        {
            const auto avatar = world.Read<NetworkPacketsTest::Avatar>(avatarId);
            messages          = avatar ? avatar.Get<NetworkPacketsTest::Messages>()->count : -1;
        }
        EQUALS(messages, 1);
        // Said once, with the RPC and what was thrown; the sender is still connected.
        char digest[32];
        snprintf(digest, sizeof(digest), "%016llx", static_cast<unsigned long long>(Framework::Networking::RPC::ChatMessage::kIdentifier.digest));
        int reports = 0;
        for (const std::string &line : logs->last_formatted()) {
            reports += line.find(std::string("Handler of RPC ") + digest) != std::string::npos && line.find("the handler gave up") != std::string::npos ? 1 : 0;
        }
        EQUALS(reports, 1);
        EQUALS(net.server.GetPlayerCount(), 1u);
    });

    IT("gives a sender without an avatar the id 0", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        int calls = 0;
        uint64_t seenAvatar = 1;
        net.server.RegisterRawRPC(Framework::Networking::RPC::ChatMessage::kIdentifier, [&](MafiaNet::BitStream *, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
            ++calls;
            seenAvatar = sender.Avatar();
        });

        Framework::Networking::RPC::ChatMessage message {};
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return calls > 0; }), true);
        EQUALS(seenAvatar, uint64_t {0});
    });

    IT("replies to the sender only", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        auto bystander = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
        bystander->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        EQUALS(static_cast<bool>(bystander->Connect("127.0.0.1", net.rig.port, "", "")), true);
        EQUALS(net.rig.PumpUntil([&] {
            bystander->Update();
            return net.server.GetPlayerCount() == 2u;
        }),
            true);

        std::vector<std::string> senderGot;
        int bystanderGot = 0;
        net.client.RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &reply, MafiaNet::Packet *) {
            senderGot.push_back(reply.text);
        });
        bystander->RegisterRPC<Framework::Networking::RPC::ChatMessage>([&](const Framework::Networking::RPC::ChatMessage &, MafiaNet::Packet *) {
            ++bystanderGot;
        });
        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([](const Framework::Networking::RPC::ChatMessage &message, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
            Framework::Networking::RPC::ChatMessage reply {};
            reply.text = "re: " + message.text;
            sender.Reply(reply);
        });

        Framework::Networking::RPC::ChatMessage message {};
        message.text = "Nox";
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] {
            bystander->Update();
            return !senderGot.empty();
        }),
            true);
        // Long enough for a reply sent to everyone to have reached the other client too.
        net.rig.PumpUntil([&] {
            bystander->Update();
            return false;
        }, 300);
        EQUALS(senderGot.size(), static_cast<size_t>(1));
        STREQUALS(senderGot[0].c_str(), "re: Nox");
        EQUALS(bystanderGot, 0);
        bystander.reset();
    });

    IT("drops the sender with the reason given", {
        NetworkPacketsTest::Loopback net;
        EQUALS(net.Connect(), true);

        net.server.RegisterRPC<Framework::Networking::RPC::ChatMessage>([](const Framework::Networking::RPC::ChatMessage &, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
            sender.Drop("Chat is closed.");
        });

        Framework::Networking::RPC::ChatMessage message {};
        net.client.BroadcastRPC(message);
        EQUALS(net.rig.PumpUntil([&] { return net.rig.seen.clientDisconnected && net.server.GetPlayerCount() == 0u; }), true);
        EQUALS(net.rig.seen.reason == Framework::Networking::DisconnectionReason::KICKED_CUSTOM, true);
        STREQUALS(net.rig.seen.customReason.c_str(), "Chat is closed.");
    });

    IT("round-trips a ChatMessage payload", {
        Framework::Networking::RPC::ChatMessage out {};
        out.text = "Expecto Patronum!";

        MafiaNet::BitStream bs;
        out.Serialize(&bs, true);
        const Framework::Networking::RPC::ChatMessage in = Framework::Networking::RPC::Read<Framework::Networking::RPC::ChatMessage>(&bs);
        STREQUALS(in.text.c_str(), "Expecto Patronum!");
    });

    IT("round-trips a ClientIdentity payload", {
        Framework::Networking::RPC::ClientIdentity out {};
        out.buildToken = "m2o|1.0|1|1|salt";
        out.name       = "kheartz";
        out.steamId    = "steam-1";
        out.discordId  = "discord-2";
        out.discordName = "kheartz_dc";
        out.hardwareId = "hw-3";
        out.epicId     = "epic-4";
        out.ticket     = "one-time-ticket";
        out.language   = "pt-BR";
        out.publicKey  = std::string(32, '\0');
        out.issuedAt   = 1763500000;
        out.nonce      = std::string("\x00\x01\x02", 3);
        out.signature  = "sig";

        MafiaNet::BitStream bs;
        out.Serialize(&bs, true);
        const Framework::Networking::RPC::ClientIdentity in = Framework::Networking::RPC::Read<Framework::Networking::RPC::ClientIdentity>(&bs);
        STREQUALS(in.buildToken.c_str(), "m2o|1.0|1|1|salt");
        STREQUALS(in.name.c_str(), "kheartz");
        STREQUALS(in.steamId.c_str(), "steam-1");
        STREQUALS(in.discordId.c_str(), "discord-2");
        STREQUALS(in.discordName.c_str(), "kheartz_dc");
        STREQUALS(in.hardwareId.c_str(), "hw-3");
        STREQUALS(in.epicId.c_str(), "epic-4");
        STREQUALS(in.ticket.c_str(), "one-time-ticket");
        STREQUALS(in.language.c_str(), "pt-BR");
        // Raw bytes, NULs included: the key and nonce are binary.
        EQUALS(in.publicKey == std::string(32, '\0'), true);
        EQUALS(in.issuedAt, uint64_t {1763500000});
        EQUALS(in.nonce == std::string("\x00\x01\x02", 3), true);
        STREQUALS(in.signature.c_str(), "sig");
    });

    IT("refuses an identity cut off before its account proof", {
        Framework::Networking::RPC::ClientIdentity out {};
        out.name = "Jan";
        MafiaNet::BitStream bs;
        for (const std::string *field : {&out.buildToken, &out.name, &out.steamId, &out.discordId, &out.discordName, &out.hardwareId, &out.epicId, &out.ticket, &out.language}) {
            bs.Write(*field);
        }
        const std::string payload(reinterpret_cast<const char *>(bs.GetData()), bs.GetNumberOfBytesUsed());
        EQUALS(Framework::Networking::RPC::ClientIdentity::Decode(payload).has_value(), false);
    });

    // The identity is the MafiaNet session payload: bytes the server decodes before any connection
    // exists, so what a client encodes must decode whole, and nothing else may.
    IT("decodes a ClientIdentity session payload it encoded", {
        Framework::Networking::RPC::ClientIdentity out {};
        out.buildToken = "m2o|1.0|1|1|salt";
        out.name       = "Jan";
        out.steamId    = "76561198000000000";
        out.discordId  = "123";
        out.discordName = "jan";
        out.hardwareId = "456";
        out.epicId     = "abc123def456";
        out.ticket     = "tkt-abc+123";
        out.language   = "fr";

        const auto in = Framework::Networking::RPC::ClientIdentity::Decode(out.Encode());
        EQUALS(in.has_value(), true);
        STREQUALS(in->buildToken.c_str(), "m2o|1.0|1|1|salt");
        STREQUALS(in->name.c_str(), "Jan");
        STREQUALS(in->steamId.c_str(), "76561198000000000");
        STREQUALS(in->discordId.c_str(), "123");
        STREQUALS(in->discordName.c_str(), "jan");
        STREQUALS(in->hardwareId.c_str(), "456");
        STREQUALS(in->epicId.c_str(), "abc123def456");
        STREQUALS(in->ticket.c_str(), "tkt-abc+123");
        STREQUALS(in->language.c_str(), "fr");
    });

    IT("decodes an identity with every field empty", {
        Framework::Networking::RPC::ClientIdentity out {};
        const auto in = Framework::Networking::RPC::ClientIdentity::Decode(out.Encode());
        EQUALS(in.has_value(), true);
        EQUALS(in->name.empty() && in->ticket.empty(), true);
    });

    IT("tells a language tag from other text", {
        for (const char *tag : {"en", "fr", "pt-BR", "es-419", "zh-Hant-TW"}) {
            EQUALS(Framework::Networking::RPC::ClientIdentity::IsLanguageTag(tag), true);
        }
        for (const char *text : {"", "-", "en-", "-en", "en--US", "en_US", "en US", "fran\xc3\xa7" "ais", "abcdefghi", "en\n"}) {
            EQUALS(Framework::Networking::RPC::ClientIdentity::IsLanguageTag(text), false);
        }
        EQUALS(Framework::Networking::RPC::ClientIdentity::IsLanguageTag("aaaaaaaa-aaaaaaaa-aaaaaaaa-aaaaaaaa"), true);
        EQUALS(Framework::Networking::RPC::ClientIdentity::IsLanguageTag("aaaaaaaa-aaaaaaaa-aaaaaaaa-aaaaaaaa-a"), false);
    });

    IT("refuses an empty session payload", {
        EQUALS(Framework::Networking::RPC::ClientIdentity::Decode("").has_value(), false);
    });

    IT("refuses a truncated session payload", {
        Framework::Networking::RPC::ClientIdentity out {};
        out.name   = "Jan";
        out.ticket = "a-ticket-long-enough-to-cut";
        const std::string encoded = out.Encode();
        EQUALS(Framework::Networking::RPC::ClientIdentity::Decode(encoded.substr(0, encoded.size() - 4)).has_value(), false);
    });

    // The server checks the build token before it decodes the rest, so it must come off the head of
    // a payload whose rest does not decode.
    IT("reads the build token off the head of a session payload", {
        Framework::Networking::RPC::ClientIdentity out {};
        out.buildToken            = "m2o|1.0|1|1|salt";
        out.ticket                = "a-ticket-long-enough-to-cut";
        const std::string encoded = out.Encode();
        const auto token          = Framework::Networking::RPC::ClientIdentity::DecodeBuildToken(encoded.substr(0, encoded.size() - 4));
        EQUALS(token.has_value(), true);
        STREQUALS(token->c_str(), "m2o|1.0|1|1|salt");
        EQUALS(Framework::Networking::RPC::ClientIdentity::DecodeBuildToken("").has_value(), false);
    });

    IT("refuses a payload from something that is not a framework client", {
        EQUALS(Framework::Networking::RPC::ClientIdentity::Decode("{\"build\":\"m2o|1.2.3\"}").has_value(), false);
    });

    // RakString's 16-bit length once cut these: 65536 bytes came out empty, 70000 as its first 4464.
    IT("round-trips script events past 64 KiB, up to the limit", {
        for (const size_t size : {size_t {0}, size_t {65535}, size_t {65536}, size_t {70000}, size_t {131072}, Framework::Integrations::Shared::RPC::EmitScriptEvent::kMaxPayloadBytes}) {
            std::string json = "\"" + std::string(size >= 2 ? size - 2 : 0, 'x') + "\"";
            json.resize(size);
            Framework::Integrations::Shared::RPC::EmitScriptEvent out;
            out.FromParameters("hmp:save", json);
            MafiaNet::BitStream bs;
            out.Serialize(&bs, true);
            Framework::Integrations::Shared::RPC::EmitScriptEvent in;
            EQUALS(Framework::Networking::RPC::ReadChecked(&bs, in), true);
            STREQUALS(in.GetEventName().c_str(), "hmp:save");
            EQUALS(in.GetPayload().size(), size);
            EQUALS(in.GetPayload() == json, true);
        }
    });

    IT("says an event over a limit does not fit", {
        EQUALS(Framework::Integrations::Shared::RPC::EmitScriptEvent::Fits("e", std::string(Framework::Integrations::Shared::RPC::EmitScriptEvent::kMaxPayloadBytes, 'x')), true);
        EQUALS(Framework::Integrations::Shared::RPC::EmitScriptEvent::Fits("e", std::string(Framework::Integrations::Shared::RPC::EmitScriptEvent::kMaxPayloadBytes + 1, 'x')), false);
        EQUALS(Framework::Integrations::Shared::RPC::EmitScriptEvent::Fits(std::string(Framework::Integrations::Shared::RPC::EmitScriptEvent::kMaxNameBytes + 1, 'e'), "{}"), false);
    });

    IT("never sends part of an event over the limit", {
        Framework::Integrations::Shared::RPC::EmitScriptEvent out;
        out.FromParameters("e", std::string(Framework::Integrations::Shared::RPC::EmitScriptEvent::kMaxPayloadBytes + 1, 'x'));
        MafiaNet::BitStream bs;
        out.Serialize(&bs, true);
        Framework::Integrations::Shared::RPC::EmitScriptEvent in;
        EQUALS(Framework::Networking::RPC::ReadChecked(&bs, in), true);
        EQUALS(in.GetEventName().empty() && in.GetPayload().empty(), true);
    });

    IT("refuses a script event whose length is over the limit or past what was sent", {
        {
            // Announces 4 GiB: nothing is allocated, and the event comes out empty, which receivers drop.
            MafiaNet::BitStream bs;
            bs.Write(uint32_t {1});
            bs.WriteAlignedBytes(reinterpret_cast<const unsigned char *>("e"), 1);
            bs.Write(uint32_t {0xFFFFFFFF});
            Framework::Integrations::Shared::RPC::EmitScriptEvent in;
            Framework::Networking::RPC::ReadChecked(&bs, in);
            EQUALS(in.GetEventName().empty() && in.GetPayload().empty(), true);
        }
        {
            // Announces a megabyte and carries ten bytes: the server's check sees the read run past the end.
            MafiaNet::BitStream bs;
            bs.Write(uint32_t {1});
            bs.WriteAlignedBytes(reinterpret_cast<const unsigned char *>("e"), 1);
            bs.Write(static_cast<uint32_t>(Framework::Integrations::Shared::RPC::EmitScriptEvent::kMaxPayloadBytes));
            bs.WriteAlignedBytes(reinterpret_cast<const unsigned char *>("0123456789"), 10);
            Framework::Integrations::Shared::RPC::EmitScriptEvent in;
            EQUALS(Framework::Networking::RPC::ReadChecked(&bs, in), false);
        }
        {
            // The same on the client, which decodes without the check: the read fails and leaves nothing.
            MafiaNet::BitStream bs;
            bs.Write(uint32_t {1});
            bs.WriteAlignedBytes(reinterpret_cast<const unsigned char *>("e"), 1);
            bs.Write(uint32_t {4096});
            bs.WriteAlignedBytes(reinterpret_cast<const unsigned char *>("0123456789"), 10);
            const Framework::Integrations::Shared::RPC::EmitScriptEvent in = Framework::Networking::RPC::Read<Framework::Integrations::Shared::RPC::EmitScriptEvent>(&bs);
            EQUALS(in.GetEventName().empty() && in.GetPayload().empty(), true);
        }
    });

    IT("round-trips a ServerResources payload with a resource list", {
        Framework::Networking::RPC::ServerResources out {};
        out.tickRate = 0.0166f;
        out.resources.push_back({"gamemode", "1.0.0"});
        out.resources.push_back({"wizard-test", "0.0.1"});

        MafiaNet::BitStream bs;
        out.Serialize(&bs, true);
        const Framework::Networking::RPC::ServerResources in = Framework::Networking::RPC::Read<Framework::Networking::RPC::ServerResources>(&bs);
        EQUALS(in.tickRate, 0.0166f);
        EQUALS(in.resources.size(), static_cast<size_t>(2));
        STREQUALS(in.resources[0].name.c_str(), "gamemode");
        STREQUALS(in.resources[0].version.c_str(), "1.0.0");
        STREQUALS(in.resources[1].name.c_str(), "wizard-test");
        STREQUALS(in.resources[1].version.c_str(), "0.0.1");
    });
});
