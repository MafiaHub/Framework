/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstdint>

#include "connection.h"
#include "errors.h"
#include "network_peer.h"
#include "rpc/client_identity.h"
#include "rpc/rpc.h"
#include "sender.h"

#include <utils/error.h>
#include <utils/result.h>

#include <atomic>
#include <chrono>
#include <mafianet/inbound_rate_limit.h>
#include <mafianet/peer_interface.h>
#include <mafianet/session_admission.h>
#include <mafianet/types.h>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Framework::Networking::Replication {
    class World;
} // namespace Framework::Networking::Replication

namespace Framework::Networking {
    using ClientGuidCallback = fu2::function<void(MafiaNet::RakNetGUID) const>;
    // A connection request awaiting a decision, its build token already matched. identity is nullopt
    // when the rest of the request is not a framework identity; the request is still the callee's
    // to answer.
    using SessionRequestCallback = fu2::function<void(MafiaNet::RakNetGUID, const std::optional<RPC::ClientIdentity> &) const>;

    // How the server holds connections while the admission gate decides on them. Waiting
    // connections live in a pool of their own (MafiaNet's pending sessions): they take no player
    // slot and are not counted as connected, so a flood of them fills the pool, never the server.
    struct AdmissionSettings {
        // Connection requests that may wait for a decision at once, on top of maxPlayers.
        uint16_t pendingConnections = 32;
        // Of those, how many one IP address may hold. 0: no per-address bound.
        uint16_t pendingConnectionsPerAddress = 4;
        // How long MafiaNet keeps an undecided request before dropping it. Every status sent to the
        // client restarts it. The gate decides well within this; it is the backstop for a gate that
        // never answers.
        uint32_t sessionTimeoutMs = 60000;
    };

    class NetworkServer final: public NetworkPeer {
      private:
        PacketCallback _onPlayerConnectCallback;
        std::string _sessionConfig;
        uint16_t _pendingConnectionsPerAddress = 0; // AdmissionSettings, as Init was given it
        DisconnectPacketCallback _onPlayerDisconnectCallback;

        SessionRequestCallback _onSessionRequestCallback;
        ClientGuidCallback _onSessionAbandonedCallback;

        // What is kept per connection. Packets write it where they are handled, and any thread asks
        // (a script reading a player's identity, a kick): all of it under this mutex, which is taken
        // last and never held across a call out of this class.
        mutable std::mutex _clientsMutex;

        // Identities from the session request, kept for the connection's lifetime.
        std::unordered_map<uint64_t, RPC::ClientIdentity> _peerIdentities;

        // The connection request read last from each client, until it is refused, given up or connected.
        struct SessionRequest {
            uint64_t number   = 0;
            uint64_t accepted = 0; // the number AcceptSession or AcceptRequest answered, 0 for none
        };
        std::unordered_map<uint64_t, SessionRequest> _sessionRequests;
        uint64_t _lastSessionRequest = 0;
        // Whether the connection that just came up is the request that was accepted; forgets the request.
        bool TakeAcceptedRequest(MafiaNet::RakNetGUID guid);

        // Set when a packet thread starts on this server: the handler table and the world's
        // registered states are read there without a lock, so nothing is added to them afterwards.
        std::atomic<bool> _registrationsClosed {false};
        void OnPacketThreadStarting() override;

        std::atomic<int32_t> _slowHandlerWarnMs {10};
        // The draining thread's own: slow handlers since the last warning, and when the next may be written.
        uint64_t _slowHandlers = 0;
        std::chrono::steady_clock::time_point _nextSlowHandlerWarning {};
        void NoteHandlerTime(RPC::Identifier identifier, std::chrono::steady_clock::duration elapsed);
        // RPCs dropped for a payload that was cut short, in all and since the last warning, which is written
        // at most once a second: a peer can send them as fast as it likes. The draining thread's own.
        std::atomic<uint64_t> _shortPayloadsDropped {0};
        uint64_t _shortPayloads = 0;
        std::chrono::steady_clock::time_point _nextShortPayloadWarning {};
        void NoteShortPayload(RPC::Identifier identifier, MafiaNet::RakNetGUID guid);

        // The limit on what each connection may send (SetMessageLimit), and its accounting for RPCs, which
        // MafiaNet does not count itself. The draining thread's own, but for the total.
        struct MessageBudget {
            MafiaNet::InboundRateLimiter limiter;
            // Being closed for a flood: what it had already sent is still in the queue, and gets nowhere.
            bool closing = false;
        };
        MafiaNet::InboundRateLimit _messageLimit;
        std::unordered_map<uint64_t, MessageBudget> _messageBudgets;
        std::atomic<uint64_t> _rpcsRateLimited {0};
        uint64_t _rpcsRateLimitedSinceWarning = 0;
        std::chrono::steady_clock::time_point _nextRateLimitWarning {};
        bool AdmitRPC(RPC::Identifier identifier, MafiaNet::RakNetGUID guid, bool keepOverRate);

        void ClearClientState(MafiaNet::RakNetGUID guid);
        // Whether a session payload carries this server's build token.
        bool BuildTokenMatches(std::string_view sessionPayload) const;

      public:
        NetworkServer(): NetworkPeer() {}

        [[nodiscard]] Utils::Result<void, Error> Init(const std::string &host, int32_t port, int32_t maxPlayers, const std::string &password = "", const AdmissionSettings &admission = {});
        // Any thread, once started. Room for this many connections and, beside them, this many requests
        // waiting to be let in; nobody is disconnected. Neither may be below what it is now. An error
        // changes nothing.
        [[nodiscard]] Utils::Result<void, Error> RaiseLimits(int32_t maxPlayers, int32_t pendingConnections);
        void Shutdown() override;

        // The tick's share of networking: one pass of the replicated world (ReplicationManager::Update). It receives nothing: packets are handled by whoever calls DrainPackets,
        // a PacketThread on a running server.
        void Update() override;

        // Typed RPCs dropped since the server started because their payload was cut short.
        uint64_t ShortPayloadsDropped() const {
            return _shortPayloadsDropped.load(std::memory_order_relaxed);
        }

        // What each connection may send: `rate` messages a second with bursts of `burst` (0: the rate), and
        // more than `floodRate` within a second, dropped ones included, closes the connection. Over the rate a
        // message is dropped before it is decoded, without a word to the client. A rate of 0 turns that part
        // off. Applied to RPCs here and, by MafiaNet, to ecs::Message messages and to raw application packets,
        // each counted on its own. A payload that declares it (RPC::kKeptOverRate) is counted but never dropped for
        // the rate, only for a flood. Replication and voice are not counted. After Init, before packets are drained; off
        // until called.
        void SetMessageLimit(uint32_t rate, uint32_t burst, uint32_t floodRate);

        // RPCs dropped by that limit since the server started.
        uint64_t RPCsRateLimited() const {
            return _rpcsRateLimited.load(std::memory_order_relaxed);
        }

        // A handler that takes at least this long is logged, at most once a second, with the digest
        // of its RPC identifier (the name is not in the binary). 0 turns the warning off.
        void SetSlowHandlerWarnMs(int32_t ms) {
            _slowHandlerWarnMs.store(ms, std::memory_order_relaxed);
        }

        bool HandlePacket(uint8_t packetID, MafiaNet::Packet *packet) override;

        // Register a handler for RPC payload type T. It receives the decoded payload, the connection
        // that sent it and the world, through which it reaches entities by handle (see
        // replication/world.h). A payload whose Serialize read past the end of what the client sent
        // (see RPC::ReadChecked) is dropped before the handler, counted (ShortPayloadsDropped) and
        // logged at most once a second. Handlers run where packets are drained, on a server its packet
        // thread, one at a time; register them before it starts (an instance's PostInit or
        // PostScriptInit), since the table they go in is read there without a lock: registering
        // once a packet thread has started logs critical and aborts.
        template <RPC::Payload T>
        void RegisterRPC(fu2::function<void(const T &payload, Sender sender, Replication::World &world) const> handler) {
            RegisterRawRPC(
                T::kIdentifier,
                [this, cb = std::move(handler)](MafiaNet::BitStream *bs, Sender sender, Replication::World &world) {
                    T payload {};
                    if (!RPC::ReadChecked(bs, payload)) {
                        NoteShortPayload(T::kIdentifier, sender.Connection());
                        return;
                    }
                    cb(payload, sender, world);
                },
                RPC::kKeptOverRate<T>);
        }

        // Raw variant for handlers that decode the bitstream themselves, and so answer for what a short
        // or hostile one decodes to: every BitStream read says whether it got its bits. `keepOverRate`: see
        // RPC::kKeptOverRate.
        void RegisterRawRPC(RPC::Identifier identifier, fu2::function<void(MafiaNet::BitStream *, Sender, Replication::World &)> handler, bool keepOverRate = false);

        int GetPing(MafiaNet::RakNetGUID guid) const override;
        std::string GetAddress(MafiaNet::RakNetGUID guid) const override;

        // Answer a connection request. Accepting sends the session payload (SetSessionConfig) and
        // makes the connection real on both sides; refusing ends the attempt, and the client reads
        // the reason as written. Either is ignored for a request that is no longer waiting. Accepting
        // claims a slot at once: Full leaves the request waiting (for a status, a retry or a refusal),
        // Expired means it is gone. Reserved may take any free slot.
        MafiaNet::SessionAcceptResult AcceptSession(MafiaNet::RakNetGUID guid, MafiaNet::ConnectionSlot slot = MafiaNet::ConnectionSlot::Public);
        void RejectSession(MafiaNet::RakNetGUID guid, const std::string &reason);

        // The same for an answer that took time. A client keeps its guid while it runs, so by then it may
        // have given up and asked again, and the answer is not for that request. GetSessionRequest, read in
        // the request callback, numbers the request (0: none is waiting); one that is no longer the
        // client's latest is Expired to AcceptRequest, and false to RejectRequest, which does nothing.
        uint64_t GetSessionRequest(MafiaNet::RakNetGUID guid) const;
        MafiaNet::SessionAcceptResult AcceptRequest(MafiaNet::RakNetGUID guid, uint64_t request);
        bool RejectRequest(MafiaNet::RakNetGUID guid, uint64_t request, const std::string &reason);

        // A line for a client whose request is still waiting; restarts its session timeout on both
        // ends. Ignored once the request is decided or gone.
        void SendSessionStatus(MafiaNet::RakNetGUID guid, const std::string &status);

        // Connections, which is what the peer's slots bound: joined players and those still
        // downloading. Waiting requests are not among them.
        uint32_t GetPlayerCount() const;

        // MafiaNet's roster of game joins (RakPeerInterface::AcceptPlayer): a connection becomes a
        // player when it joins the world, and stops being one when it disconnects. maxPlayers bounds
        // the roster. AcceptPlayer returns the existing id for a connection already on it, and
        // nullopt for one that is gone or closing.
        std::optional<MafiaNet::PlayerId> AcceptPlayer(MafiaNet::RakNetGUID guid);
        bool IsPlayer(MafiaNet::RakNetGUID guid) const;
        uint32_t GetJoinedPlayerCount() const;

        // Payload MafiaNet answers every connection request with, before either side reports a
        // connection. Opaque bytes; set it before the first client connects. False (and unpublished)
        // if it exceeds MAXIMUM_SESSION_CONFIG_SIZE.
        bool SetSessionConfig(std::string payload);

        // Send a Kick RPC then close the connection.
        void KickPlayer(MafiaNet::RakNetGUID guid, DisconnectionReason reason, const std::string &customReason = "") override;

        void SetPeerIdentity(MafiaNet::RakNetGUID guid, const RPC::ClientIdentity &identity) {
            const std::lock_guard guard(_clientsMutex);
            _peerIdentities[guid.g] = identity;
        }

        std::optional<RPC::ClientIdentity> GetPeerIdentity(MafiaNet::RakNetGUID guid) const override {
            const std::lock_guard guard(_clientsMutex);
            const auto it = _peerIdentities.find(guid.g);
            return it != _peerIdentities.end() ? std::optional<RPC::ClientIdentity>(it->second) : std::nullopt;
        }

        // A client whose build token matched asked to join (a mismatch is refused with
        // kWrongVersionRefusal before this). The request waits, holding no player slot, until AcceptSession or
        // RejectSession answers it -- or until it is abandoned.
        void SetOnSessionRequestCallback(SessionRequestCallback callback) {
            _onSessionRequestCallback = std::move(callback);
        }

        // A request that was waiting went away unanswered: the client left, or the session timed out.
        void SetOnSessionAbandonedCallback(ClientGuidCallback callback) {
            _onSessionAbandonedCallback = std::move(callback);
        }

        // An admitted connection is up: its build token matched and the session was accepted.
        void SetOnPlayerConnectCallback(PacketCallback callback) {
            _onPlayerConnectCallback = std::move(callback);
        }

        void SetOnPlayerDisconnectCallback(DisconnectPacketCallback callback) {
            _onPlayerDisconnectCallback = std::move(callback);
        }

    };

    template <RPC::Payload T>
    void Sender::Reply(T payload, MafiaNet::Priority priority, MafiaNet::Reliability reliability) const {
        _server->SendRPC(payload, _guid, priority, reliability);
    }
} // namespace Framework::Networking
