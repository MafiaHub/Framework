/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "networking/connection.h"
#include "networking/network_client.h"
#include "networking/network_server.h"
#include "networking/rpc/client_identity.h"

#include <mafianet/bit_stream.h>
#include <mafianet/get_time.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

// The admission handshake end to end over loopback, through the framework's own NetworkServer and
// NetworkClient: the identity a client sends in its connection request, the server's request callback,
// and each way a request ends -- refused with a reason, kept waiting with status then accepted, left by
// the client, accepted by default. The build token rides the same request and is checked first: all of
// it happens before the connection exists, which is the point. A binary that only needs the rig leaves the module
// out (FW_REPLICATION_RIGS_ONLY), here and in replication_ut.h.
class ConnectionAdmissionRig {
  public:
    struct Observed {
        std::vector<std::optional<Framework::Networking::RPC::ClientIdentity>> requests;
        std::vector<MafiaNet::RakNetGUID> requestGuids;
        std::vector<uint64_t> abandoned;
        std::vector<std::string> statuses;
        bool clientConnected = false;
        bool clientDisconnected = false;
        Framework::Networking::DisconnectionReason reason = Framework::Networking::DisconnectionReason::UNKNOWN;
        std::string customReason;
    };

    std::unique_ptr<Framework::Networking::NetworkServer> server = std::make_unique<Framework::Networking::NetworkServer>();
    std::unique_ptr<Framework::Networking::NetworkClient> client = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
    Observed seen;
    int32_t port = 0;
    // Connections the server reported.
    int serverConnects = 0;

    // Starts the server on a free-looking loopback port, retrying a few in case one is taken.
    bool StartServer(bool withRequestCallback, uint16_t pendingPerAddress = 4) {
        Framework::Networking::AdmissionSettings admission;
        admission.pendingConnections           = 4;
        admission.pendingConnectionsPerAddress = pendingPerAddress;
        admission.sessionTimeoutMs             = 20000;

        std::mt19937 random(static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count()));
        for (int attempt = 0; attempt < 8; ++attempt) {
            port = 42000 + static_cast<int32_t>(random() % 20000);
            if (server->Init("127.0.0.1", port, 2, "", admission)) {
                break;
            }
            server = std::make_unique<Framework::Networking::NetworkServer>();
            port   = 0;
        }
        if (port == 0) {
            return false;
        }

        // The client's token rides its session request; both carry the same one so the server hands
        // the request on instead of refusing it as another build.
        server->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        client->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);

        if (withRequestCallback) {
            server->SetOnSessionRequestCallback([this](MafiaNet::RakNetGUID guid, const std::optional<Framework::Networking::RPC::ClientIdentity> &identity) {
                seen.requests.push_back(identity);
                seen.requestGuids.push_back(guid);
            });
        }
        server->SetOnSessionAbandonedCallback([this](MafiaNet::RakNetGUID guid) {
            seen.abandoned.push_back(guid.g);
        });

        server->SetOnPlayerConnectCallback([this](MafiaNet::Packet *) {
            ++serverConnects;
        });

        client->SetOnPlayerConnectedCallback([this](MafiaNet::Packet *) {
            seen.clientConnected = true;
        });
        client->SetOnPlayerDisconnectedCallback([this](MafiaNet::Packet *, Framework::Networking::DisconnectionReason reason, const std::string &customReason) {
            seen.clientDisconnected = true;
            seen.reason             = reason;
            seen.customReason       = customReason;
        });
        client->SetOnSessionStatusCallback([this](const std::string &status) {
            seen.statuses.push_back(status);
        });
        return true;
    }

    bool Connect(const std::string &sessionPayload) {
        return static_cast<bool>(client->Connect("127.0.0.1", port, "", sessionPayload));
    }

    static std::string IdentityPayload(const char *name, const char *ticket, const char *buildToken = Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken) {
        Framework::Networking::RPC::ClientIdentity identity;
        identity.buildToken = buildToken;
        identity.name       = name;
        identity.ticket     = ticket;
        return identity.Encode();
    }

    // The right build token, then bytes that are not the rest of an identity.
    static std::string TokenThen(const std::string &tail) {
        MafiaNet::BitStream bs;
        bs.Write(std::string(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken));
        bs.Write(tail.data(), static_cast<unsigned int>(tail.size()));
        return std::string(reinterpret_cast<const char *>(bs.GetData()), bs.GetNumberOfBytesUsed());
    }

    // Pumps both peers the way the instances do until the condition holds or the time runs out.
    template <typename Condition>
    bool PumpUntil(Condition condition, int maxMs = 10000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxMs);
        while (std::chrono::steady_clock::now() < deadline) {
            server->Update();
            server->DrainPackets();
            client->Update();
            if (condition()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // Keeps pumping for a fixed window: for the assertions that something must NOT happen.
    void PumpFor(int ms) {
        PumpUntil([] { return false; }, ms);
    }

    ~ConnectionAdmissionRig() {
        client.reset();
        server->Shutdown();
    }
};

#ifndef FW_REPLICATION_RIGS_ONLY

MODULE(connection_admission, {
    using Rig = ConnectionAdmissionRig;

    IT("binds the client to the address it was given, and not every interface", {
        Rig rig;
        EQUALS(rig.StartServer(false), true);
        EQUALS(rig.Connect(""), true);
        char bound[64] {};
        rig.client->GetPeer()->GetMyBoundAddress().ToString(false, bound, sizeof(bound));
        STREQUALS(bound, "127.0.0.1");
    });

    IT("refuses a pending pool that is off or does not fit beside the player slots", {
        Framework::Networking::AdmissionSettings admission;
        admission.pendingConnections = 0;
        Framework::Networking::NetworkServer withoutPool;
        EQUALS(static_cast<bool>(withoutPool.Init("127.0.0.1", 42000, 2, "", admission)), false);

        admission.pendingConnections = 65534;
        Framework::Networking::NetworkServer pastIndexRange;
        EQUALS(static_cast<bool>(pastIndexRange.Init("127.0.0.1", 42000, 2, "", admission)), false);
    });

    IT("hands the server the identity and ticket the client connected with, before any connection", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Jan", "tkt-abc+123")), true);

        EQUALS(rig.PumpUntil([&] { return !rig.seen.requests.empty(); }), true);
        EQUALS(rig.seen.requests[0].has_value(), true);
        STREQUALS(rig.seen.requests[0]->name.c_str(), "Jan");
        STREQUALS(rig.seen.requests[0]->ticket.c_str(), "tkt-abc+123");

        // Waiting: nobody is connected on either side, and the player count says so.
        rig.PumpFor(300);
        EQUALS(rig.seen.clientConnected, false);
        EQUALS(rig.server->GetPlayerCount(), 0u);
    });

    IT("reports a request that carried no identity as unidentified", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::TokenThen("not an identity")), true);

        EQUALS(rig.PumpUntil([&] { return !rig.seen.requests.empty(); }), true);
        EQUALS(rig.seen.requests[0].has_value(), false);
    });

    IT("refuses a request of another build as a version mismatch, before the request callback", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Stale", "", "m2o|0.9|1|1|other")), true);

        EQUALS(rig.PumpUntil([&] { return rig.seen.clientDisconnected; }), true);
        EQUALS(rig.seen.reason == Framework::Networking::DisconnectionReason::WRONG_VERSION, true);
        EQUALS(rig.seen.requests.empty(), true);
        EQUALS(rig.seen.clientConnected, false);
        EQUALS(rig.server->GetPlayerCount(), 0u);
    });

    IT("refuses a request with no build token at all as a version mismatch", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect("{\"build\":\"someone else\"}"), true);

        EQUALS(rig.PumpUntil([&] { return rig.seen.clientDisconnected; }), true);
        EQUALS(rig.seen.reason == Framework::Networking::DisconnectionReason::WRONG_VERSION, true);
        EQUALS(rig.seen.requests.empty(), true);
    });

    IT("refuses with the reason the client then reads, and nobody ever connects", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Player2", "")), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.requestGuids.empty(); }), true);

        rig.server->RejectSession(rig.seen.requestGuids[0], "You are not on this server's whitelist.");

        EQUALS(rig.PumpUntil([&] { return rig.seen.clientDisconnected; }), true);
        EQUALS(rig.seen.reason == Framework::Networking::DisconnectionReason::CONNECTION_REFUSED, true);
        STREQUALS(rig.seen.customReason.c_str(), "You are not on this server's whitelist.");
        EQUALS(rig.seen.clientConnected, false);
        EQUALS(rig.server->GetPlayerCount(), 0u);
        // A refusal is the server's own answer: it is not reported back to it as abandoned.
        rig.PumpFor(300);
        EQUALS(rig.seen.abandoned.empty(), true);
    });

    IT("delivers status while waiting, then connects when accepted", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Queued", "")), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.requestGuids.empty(); }), true);
        const MafiaNet::RakNetGUID guid = rig.seen.requestGuids[0];

        rig.server->SendSessionStatus(guid, "You are 2nd in the queue.");
        EQUALS(rig.PumpUntil([&] { return rig.seen.statuses.size() >= 1; }), true);
        rig.server->SendSessionStatus(guid, "You are 1st in the queue.");
        EQUALS(rig.PumpUntil([&] { return rig.seen.statuses.size() >= 2; }), true);
        STREQUALS(rig.seen.statuses[0].c_str(), "You are 2nd in the queue.");
        STREQUALS(rig.seen.statuses[1].c_str(), "You are 1st in the queue.");
        EQUALS(rig.seen.clientConnected, false);

        rig.server->AcceptSession(guid);
        EQUALS(rig.PumpUntil([&] { return rig.seen.clientConnected && rig.server->GetPlayerCount() == 1u; }), true);
        EQUALS(rig.seen.clientDisconnected, false);
    });

    IT("tells the server when a waiting client gives up", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Impatient", "")), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.requestGuids.empty(); }), true);
        const uint64_t guid = rig.seen.requestGuids[0].g;

        EQUALS(static_cast<bool>(rig.client->Disconnect()), true);

        EQUALS(rig.PumpUntil([&] { return !rig.seen.abandoned.empty(); }), true);
        EQUALS(rig.seen.abandoned[0], guid);
        EQUALS(rig.server->GetPlayerCount(), 0u);
    });

    // A client keeps its guid while it runs, so its next request looks like the last one but for its number.
    IT("does not answer a client's next request with the answer to its last", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("First", "")), true);
        EQUALS(rig.PumpUntil([&] { return rig.seen.requestGuids.size() == 1; }), true);
        const MafiaNet::RakNetGUID guid = rig.seen.requestGuids[0];
        const uint64_t first            = rig.server->GetSessionRequest(guid);
        EQUALS(static_cast<bool>(rig.client->Disconnect()), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.abandoned.empty(); }), true);
        EQUALS(rig.server->GetSessionRequest(guid), 0ull);

        EQUALS(rig.Connect(Rig::IdentityPayload("Second", "")), true);
        EQUALS(rig.PumpUntil([&] { return rig.seen.requestGuids.size() == 2; }), true);
        EQUALS(rig.seen.requestGuids[1].g, guid.g);
        const uint64_t second = rig.server->GetSessionRequest(guid);
        EQUALS(second != first, true);

        rig.seen.clientDisconnected = false;
        EQUALS(rig.server->AcceptRequest(guid, first) == MafiaNet::SessionAcceptResult::Expired, true);
        EQUALS(rig.server->RejectRequest(guid, first, "late"), false);
        rig.PumpFor(300);
        EQUALS(rig.seen.clientConnected, false);
        EQUALS(rig.seen.clientDisconnected, false);

        EQUALS(rig.server->AcceptRequest(guid, second) == MafiaNet::SessionAcceptResult::Accepted, true);
        EQUALS(rig.PumpUntil([&] { return rig.seen.clientConnected && rig.serverConnects == 1; }), true);
    });

    // The accept lands between MafiaNet taking the next request and the server reading it: MafiaNet only
    // knows the guid, and lets the unread request in.
    IT("drops a client that connected on the answer to an earlier request", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("First", "")), true);
        EQUALS(rig.PumpUntil([&] { return rig.seen.requestGuids.size() == 1; }), true);
        const MafiaNet::RakNetGUID guid = rig.seen.requestGuids[0];
        const uint64_t first            = rig.server->GetSessionRequest(guid);

        EQUALS(static_cast<bool>(rig.client->Disconnect()), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Second", "")), true);
        // Only the client is pumped: the server's MafiaNet takes the request on its own thread.
        auto accepted       = MafiaNet::SessionAcceptResult::Expired;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (int i = 0; i < 100; ++i) {
            rig.client->Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        while (accepted != MafiaNet::SessionAcceptResult::Accepted && std::chrono::steady_clock::now() < deadline) {
            rig.client->Update();
            accepted = rig.server->AcceptRequest(guid, first);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EQUALS(accepted == MafiaNet::SessionAcceptResult::Accepted, true);

        rig.seen.clientDisconnected = false;
        EQUALS(rig.PumpUntil([&] { return rig.seen.clientDisconnected && rig.server->GetPlayerCount() == 0u; }), true);
        EQUALS(rig.seen.requestGuids.size(), 2u);
        EQUALS(rig.serverConnects, 0);
        // Both ended: the first as its client gave up, the second with the connection that used it up.
        EQUALS(rig.seen.abandoned.size(), 2u);
    });

    IT("admits at once when nothing answers requests", {
        Rig rig;
        EQUALS(rig.StartServer(false), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("Anyone", "")), true);
        EQUALS(rig.PumpUntil([&] { return rig.seen.clientConnected && rig.server->GetPlayerCount() == 1u; }), true);
    });

    IT("does not let one address hold more waiting requests than its share", {
        Rig rig;
        EQUALS(rig.StartServer(true, 1), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("First", "")), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.requestGuids.empty(); }), true);

        // A second client from the same address, while the first still waits.
        auto second = std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1");
        second->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        bool refused = false;
        Framework::Networking::DisconnectionReason reason = Framework::Networking::DisconnectionReason::UNKNOWN;
        second->SetOnPlayerDisconnectedCallback([&](MafiaNet::Packet *, Framework::Networking::DisconnectionReason why, const std::string &) {
            refused = true;
            reason  = why;
        });
        EQUALS(static_cast<bool>(second->Connect("127.0.0.1", rig.port, "", Rig::IdentityPayload("Second", ""))), true);
        EQUALS(rig.PumpUntil([&] {
            second->Update();
            return refused;
        }),
            true);
        EQUALS(reason == Framework::Networking::DisconnectionReason::NO_FREE_SLOT, true);
        EQUALS(rig.seen.requests.size(), 1u);
        second.reset();
    });

    // What a hostile connected client would send: a timestamp header, then a library control id.
    auto sendForged = [](Rig &rig, MafiaNet::MessageID controlId, const std::string &payload) {
        MafiaNet::BitStream forged;
        forged.Write(static_cast<MafiaNet::MessageID>(ID_TIMESTAMP));
        forged.Write(MafiaNet::GetTime());
        forged.Write(controlId);
        forged.Write(payload.data(), static_cast<unsigned int>(payload.size()));
        rig.client->GetPeer()->Send(&forged, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, 0, MafiaNet::UNASSIGNED_SYSTEM_ADDRESS, true);
    };

    IT("ignores a session abandonment a connected client sends behind a timestamp", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("alice", "")), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.requestGuids.empty(); }), true);
        rig.server->AcceptSession(rig.seen.requestGuids[0]);
        EQUALS(rig.PumpUntil([&] { return rig.seen.clientConnected && rig.server->GetPlayerCount() == 1u; }), true);

        sendForged(rig, ID_SESSION_CONFIG_ABANDONED, "");

        rig.PumpFor(300);
        EQUALS(rig.seen.abandoned.size(), 0u);
    });

    IT("ignores a session request a connected client sends behind a timestamp", {
        Rig rig;
        EQUALS(rig.StartServer(true), true);
        EQUALS(rig.Connect(Rig::IdentityPayload("alice", "")), true);
        EQUALS(rig.PumpUntil([&] { return !rig.seen.requestGuids.empty(); }), true);
        rig.server->AcceptSession(rig.seen.requestGuids[0]);
        EQUALS(rig.PumpUntil([&] { return rig.seen.clientConnected && rig.server->GetPlayerCount() == 1u; }), true);

        sendForged(rig, ID_SESSION_CONFIG_REQUEST, Rig::IdentityPayload("mallory", ""));

        rig.PumpFor(300);
        EQUALS(rig.seen.requests.size(), 1u);
    });
});

#endif // FW_REPLICATION_RIGS_ONLY
