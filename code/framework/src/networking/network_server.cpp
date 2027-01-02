/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "network_server.h"

#include "channels.h"
#include "replication/replication_manager.h"
#include "replication/world.h"

#include <logging/logger.h>
#include <mafianet/bit_stream.h>
#include <mafianet/defines.h>
#include <mafianet/get_time.h>
#include <mafianet/guid_util.h>
#include <mafianet/message_identifiers.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <string>
#include <string_view>
#include <utility>

namespace Framework::Networking {
    namespace {
        // How long Shutdown() blocks to flush the disconnection notification to connected peers, in
        // ms. Larger than the client's because the server broadcasts to every connection.
        constexpr unsigned int kShutdownBlockDurationMs = 1000;

        // What a client dropped for flooding is told.
        constexpr const char *kMessageFloodReason = "Too many messages sent to the server.";

        // What a client let in on the answer to its earlier request is told.
        constexpr const char *kStaleRequestRefusal = "Your connection request was replaced by a newer one. Try again.";
    } // namespace

    uint64_t Sender::Avatar() const {
        return _server->GetReplicationManager()->GetViewerId(Guid());
    }

    void Sender::Drop(std::string_view reason) const {
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Dropping {}: {}", MafiaNet::to_string(_guid), reason);
        _server->KickPlayer(_guid, reason.empty() ? DisconnectionReason::KICKED : DisconnectionReason::KICKED_CUSTOM, std::string(reason));
    }

    void NetworkServer::OnPacketThreadStarting() {
        _registrationsClosed.store(true, std::memory_order_release);
    }

    void NetworkServer::RegisterRawRPC(RPC::Identifier identifier, fu2::function<void(MafiaNet::BitStream *, Sender, Replication::World &)> handler, bool keepOverRate) {
        if (_registrationsClosed.load(std::memory_order_acquire)) {
            // The packet thread is reading the table this would change. Fatal like other misuse: the
            // alternative is a handler that is sometimes there.
            const auto logger = Logging::GetLogger(FRAMEWORK_INNER_NETWORKING);
            logger->critical("An RPC handler ({:016x}) was registered after the packet thread started; register in PostInit or PostScriptInit", identifier.digest);
            logger->flush();
            std::abort();
        }
        NetworkPeer::RegisterRawRPC(identifier, [this, identifier, keepOverRate, cb = std::move(handler)](MafiaNet::BitStream *bs, MafiaNet::Packet *packet) mutable {
            // Shutting down: no handler starts once the drain was told to stop.
            if (DrainStopped()) {
                return;
            }
            if (!AdmitRPC(identifier, packet->guid, keepOverRate)) {
                return;
            }
            const auto start = std::chrono::steady_clock::now();
            // A handler that throws loses its own packet and nothing else: left to unwind through
            // RakPeer::Receive it would end the packet thread, and the process with it. Its handles
            // are let go by the unwinding; the sender is not dropped.
            try {
                cb(bs, Sender(*this, packet->guid), _replicationManager->GetWorld());
            }
            catch (const std::exception &error) {
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Handler of RPC {:016x} threw on a packet from {}: {}", identifier.digest, packet->guid.g, error.what());
            }
            catch (...) {
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Handler of RPC {:016x} threw on a packet from {}", identifier.digest, packet->guid.g);
            }
            NoteHandlerTime(identifier, std::chrono::steady_clock::now() - start);
        });
    }

    void NetworkServer::SetMessageLimit(uint32_t rate, uint32_t burst, uint32_t floodRate) {
        MafiaNet::InboundRateLimit limit;
        limit.messages_per_second = rate;
        // A burst without a rate to refill it is not a valid limit.
        limit.burst            = rate != 0 ? burst : 0;
        limit.flood_per_second = floodRate;
        limit.flood_action     = MafiaNet::FloodAction::Disconnect;
        // MafiaNet sends the reason as it is given: encoded as KickPlayer does, the client reads it as a kick.
        DisconnectPayload payload;
        payload.reason       = static_cast<uint32_t>(DisconnectionReason::KICKED_CUSTOM);
        payload.customReason = kMessageFloodReason;
        MafiaNet::BitStream reason;
        payload.Serialize(&reason, true);
        limit.flood_reason.assign(reinterpret_cast<const char *>(reason.GetData()), reason.GetNumberOfBytesUsed());

        _messageLimit = limit;
        _peer->SetInboundRateLimit(limit);
        _replicationManager->ConfigureServer([&limit](MafiaNet::ecs::ServerConfig &config) {
            config.messageRateLimit = limit;
        });
    }

    bool NetworkServer::AdmitRPC(RPC::Identifier identifier, MafiaNet::RakNetGUID guid, bool keepOverRate) {
        if (!_messageLimit.enabled()) {
            return true;
        }
        MessageBudget &budget = _messageBudgets[guid.g];
        if (budget.closing) {
            _rpcsRateLimited.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const auto verdict = budget.limiter.OnMessage(_messageLimit, MafiaNet::GetTimeUS());
        if (verdict == MafiaNet::InboundRateLimiter::Verdict::Accept || (verdict == MafiaNet::InboundRateLimiter::Verdict::Drop && keepOverRate)) {
            return true;
        }
        _rpcsRateLimited.fetch_add(1, std::memory_order_relaxed);
        if (verdict == MafiaNet::InboundRateLimiter::Verdict::Flood) {
            budget.closing = true;
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Dropping {}: it sent more than {} RPCs within a second, last one RPC {:016x}", MafiaNet::to_string(guid), _messageLimit.flood_per_second, identifier.digest);
            _peer->CloseConnectionForFlood(guid, _messageLimit.flood_reason);
            return false;
        }
        ++_rpcsRateLimitedSinceWarning;
        const auto now = std::chrono::steady_clock::now();
        if (now >= _nextRateLimitWarning) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Dropped {} RPC(s) over the message limit, last one RPC {:016x} from {}", _rpcsRateLimitedSinceWarning, identifier.digest, guid.g);
            _rpcsRateLimitedSinceWarning = 0;
            _nextRateLimitWarning        = now + std::chrono::seconds(1);
        }
        return false;
    }

    void NetworkServer::NoteHandlerTime(RPC::Identifier identifier, std::chrono::steady_clock::duration elapsed) {
        const int32_t warnMs = _slowHandlerWarnMs.load(std::memory_order_relaxed);
        if (warnMs <= 0 || elapsed < std::chrono::milliseconds(warnMs)) {
            return;
        }
        // A slow handler holds up the packets behind it and nothing else; one that is always slow
        // would otherwise write a line per packet.
        ++_slowHandlers;
        const auto now = std::chrono::steady_clock::now();
        if (now < _nextSlowHandlerWarning) {
            return;
        }
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Packet handler for RPC {:016x} took {:.0f} ms against a {} ms budget ({} slow handler(s) since the last warning)", identifier.digest, std::chrono::duration<double, std::milli>(elapsed).count(), warnMs, _slowHandlers);
        _slowHandlers           = 0;
        _nextSlowHandlerWarning = now + std::chrono::seconds(1);
    }

    void NetworkServer::NoteShortPayload(RPC::Identifier identifier, MafiaNet::RakNetGUID guid) {
        ++_shortPayloads;
        _shortPayloadsDropped.fetch_add(1, std::memory_order_relaxed);
        const auto now = std::chrono::steady_clock::now();
        if (now < _nextShortPayloadWarning) {
            return;
        }
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Dropped {} RPC(s) whose payload was cut short, last one RPC {:016x} from {}", _shortPayloads, identifier.digest, guid.g);
        _shortPayloads           = 0;
        _nextShortPayloadWarning = now + std::chrono::seconds(1);
    }

    void NetworkServer::Update() {
        if (!_peer) {
            return;
        }
        // One pass of the replicated world: receive, the game's systems, send. Interest, delegation
        // and state bags are MafiaNet's systems inside it.
        _replicationManager->Update();
        // What the pass put off while it held an entity: a destruction or a state change made from
        // inside one of its callbacks.
        Replication::World::Settle();
    }

    Utils::Result<void, Error> NetworkServer::Init(const std::string &host, int32_t port, int32_t maxPlayers, const std::string &password, const AdmissionSettings &admission) {
        if (port <= 0 || port > 65535) {
            return Error("Invalid server port: " + std::to_string(port));
        }
        if (maxPlayers <= 0 || maxPlayers > 65535) {
            return Error("Invalid maxPlayers: " + std::to_string(maxPlayers));
        }
        // The peer is started with both, and MafiaNet numbers its peers in 16 bits.
        if (admission.pendingConnections == 0 || maxPlayers + admission.pendingConnections > 65535) {
            return Error("Invalid pendingConnections: " + std::to_string(admission.pendingConnections) + " beside " + std::to_string(maxPlayers) + " connection slots");
        }
        // Every connection request waits for the admission gate (MafiaNet 1.0 always holds a session
        // request for AcceptSession/RejectSession). Waiting ones are MafiaNet pending sessions: a pool
        // beside the players' slots, so the peer is started with room for both.
        _pendingConnectionsPerAddress = admission.pendingConnectionsPerAddress;
        _peer->SetMaximumPendingSessions(admission.pendingConnections, admission.pendingConnectionsPerAddress);
        _peer->SetSessionTimeout(admission.sessionTimeoutMs);

        auto newSocketSd                     = MafiaNet::SocketDescriptor((uint16_t)port, host.c_str());
        const MafiaNet::StartupResult result = _peer->Startup(static_cast<unsigned int>(maxPlayers) + admission.pendingConnections, &newSocketSd, 1);
        if (result != MafiaNet::RAKNET_STARTED) {
            return Error(std::string("Failed to start networking peer: ") + GetStartupResultString((uint8_t)result));
        }

        if (!password.empty()) {
            _peer->SetIncomingPassword(password.c_str(), (uint32_t)password.length());
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Applying incoming password to networking peer");
        }

        _peer->SetMaximumIncomingConnections((uint16_t)maxPlayers);

        // Run replication as the authoritative server over the started peer. Replication shares the
        // peer with the packet loop (sharedPeer): it takes ID_ECS_REPLICATION before DrainPackets
        // sees it, and authorizes a connection once its protocol hash matches.
        _replicationManager->Init(_peer, true);

        _initialized = true;
        return {};
    }

    Utils::Result<void, Error> NetworkServer::RaiseLimits(int32_t maxPlayers, int32_t pendingConnections) {
        // MafiaNet numbers its peers in 16 bits.
        constexpr int64_t kMaxPeers = 65535;
        const int64_t total         = static_cast<int64_t>(maxPlayers) + pendingConnections;
        if (maxPlayers <= 0 || pendingConnections <= 0 || total > kMaxPeers) {
            return Error("connections and those waiting to be let in must add up to at most " + std::to_string(kMaxPeers) + " (got " + std::to_string(maxPlayers) + " and " + std::to_string(pendingConnections) + ")");
        }
        // The slots first: the two limits below never promise one that does not exist.
        if (!_peer->RaiseMaximumNumberOfPeers(static_cast<unsigned int>(total))) {
            return Error("no room could be made for " + std::to_string(total) + " connections: not enough memory, or the server is stopping");
        }
        _peer->SetMaximumPendingSessions(static_cast<uint16_t>(pendingConnections), _pendingConnectionsPerAddress);
        _peer->SetMaximumIncomingConnections(static_cast<uint16_t>(maxPlayers));
        return {};
    }

    bool NetworkServer::SetSessionConfig(std::string payload) {
        if (payload.size() > MAXIMUM_SESSION_CONFIG_SIZE) {
            // Truncating would hand clients a payload that doesn't parse; refuse instead.
            Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Session payload is {} bytes, over the {} byte handshake limit; not published", payload.size(), MAXIMUM_SESSION_CONFIG_SIZE);
            return false;
        }

        _sessionConfig = std::move(payload);
        if (_peer) {
            _peer->SetSessionConfig(_sessionConfig.c_str(), static_cast<unsigned int>(_sessionConfig.size()));
        }
        return true;
    }

    bool NetworkServer::HandlePacket(uint8_t packetID, MafiaNet::Packet *packet) {
        switch (packetID) {
        // A client asks to join. MafiaNet holds the connection unreported on both sides until it is
        // answered; the payload after the id is the client's identity.
        case ID_SESSION_CONFIG_REQUEST: {
            const unsigned int offset                         = static_cast<unsigned int>(_packetDataOffset) + 1;
            const std::string_view payload                    = packet->length > offset ? std::string_view(reinterpret_cast<const char *>(packet->data) + offset, packet->length - offset) : std::string_view();
            Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Connection request from {}", MafiaNet::to_string(packet->guid));
            {
                const std::lock_guard guard(_clientsMutex);
                _sessionRequests[packet->guid.g] = {.number = ++_lastSessionRequest};
            }
            // Build gate, before anything reads the rest: a client of another build is refused with
            // the reason its UI shows as a version mismatch. The request came over the encrypted
            // handshake, so the token was not readable on the way.
            if (!BuildTokenMatches(payload)) {
                Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Build mismatch from {}, refusing the connection request", MafiaNet::to_string(packet->guid));
                RejectSession(packet->guid, kWrongVersionRefusal);
                return true;
            }
            const std::optional<RPC::ClientIdentity> identity = RPC::ClientIdentity::Decode(payload);
            if (_onSessionRequestCallback) {
                _onSessionRequestCallback(packet->guid, identity);
            }
            else {
                AcceptSession(packet->guid);
            }
            return true;
        };
        case ID_SESSION_CONFIG_ABANDONED: {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Connection request from {} abandoned", MafiaNet::to_string(packet->guid));
            {
                const std::lock_guard guard(_clientsMutex);
                _peerIdentities.erase(packet->guid.g);
                _sessionRequests.erase(packet->guid.g);
            }
            if (_onSessionAbandonedCallback) {
                _onSessionAbandonedCallback(packet->guid);
            }
            return true;
        };

        case ID_NEW_INCOMING_CONNECTION: {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Incoming connection request {}", MafiaNet::to_string(packet->guid));
            // MafiaNet accepts by guid: a client that asked again just as its last request was accepted
            // is let in on that answer. Its new request was read before this, so it shows here.
            if (!TakeAcceptedRequest(packet->guid)) {
                Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Dropping {}: it connected on the answer to an earlier request", MafiaNet::to_string(packet->guid));
                // The connection used up the new request, which nobody can answer anymore. MafiaNet does not
                // report it abandoned, so whoever is still deciding on it is told here.
                if (_onSessionAbandonedCallback) {
                    _onSessionAbandonedCallback(packet->guid);
                }
                KickPlayer(packet->guid, DisconnectionReason::CONNECTION_REFUSED, kStaleRequestRefusal);
                return true;
            }
            if (_onPlayerConnectCallback) {
                _onPlayerConnectCallback(packet);
            }
            return true;
        };

        case ID_DISCONNECTION_NOTIFICATION: {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Disconnection from {}", MafiaNet::to_string(packet->guid));
            if (_onPlayerDisconnectCallback) {
                _onPlayerDisconnectCallback(_packet, DisconnectionReason::GRACEFUL_SHUTDOWN, "");
            }
            ClearClientState(packet->guid);
            _replicationManager->ConnectionClosed(MafiaNet::ToPeerGuid(packet->guid));
            return true;
        };
        case ID_CONNECTION_LOST: {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Connection lost for {}", MafiaNet::to_string(packet->guid));
            if (_onPlayerDisconnectCallback) {
                _onPlayerDisconnectCallback(_packet, DisconnectionReason::LOST, "");
            }
            ClearClientState(packet->guid);
            _replicationManager->ConnectionClosed(MafiaNet::ToPeerGuid(packet->guid));
            return true;
        };

        default: break;
        }
        return false;
    }

    bool NetworkServer::BuildTokenMatches(std::string_view sessionPayload) const {
        const std::optional<std::string> token = RPC::ClientIdentity::DecodeBuildToken(sessionPayload);
        return token.has_value() && !_buildToken.empty() && *token == _buildToken;
    }

    void NetworkServer::Shutdown() {
        if (!_peer) {
            return;
        }

        // MafiaNet lets go of the peer when the replication role is removed.
        _replicationManager->ReleasePeer();
        _peer->Shutdown(kShutdownBlockDurationMs);
        DestroyPeer();
        Lifecycle::Shutdown();
    }

    int NetworkServer::GetPing(MafiaNet::RakNetGUID guid) const {
        return _peer->GetAveragePing(guid);
    }
    std::string NetworkServer::GetAddress(MafiaNet::RakNetGUID guid) const {
        const auto address = _peer->GetSystemAddressFromGuid(guid);
        if (address == MafiaNet::UNASSIGNED_SYSTEM_ADDRESS) {
            return "";
        }
        return MafiaNet::to_string(address, false);
    }
    MafiaNet::SessionAcceptResult NetworkServer::AcceptSession(MafiaNet::RakNetGUID guid, MafiaNet::ConnectionSlot slot) {
        {
            const std::lock_guard guard(_clientsMutex);
            if (const auto it = _sessionRequests.find(guid.g); it != _sessionRequests.end()) {
                it->second.accepted = it->second.number;
            }
        }
        return _peer->AcceptSession(guid, _sessionConfig.data(), static_cast<unsigned int>(_sessionConfig.size()), slot);
    }

    void NetworkServer::RejectSession(MafiaNet::RakNetGUID guid, const std::string &reason) {
        {
            const std::lock_guard guard(_clientsMutex);
            _peerIdentities.erase(guid.g);
            _sessionRequests.erase(guid.g);
        }
        _peer->RejectSession(guid, reason.c_str());
    }

    uint64_t NetworkServer::GetSessionRequest(MafiaNet::RakNetGUID guid) const {
        const std::lock_guard guard(_clientsMutex);
        const auto it = _sessionRequests.find(guid.g);
        return it != _sessionRequests.end() ? it->second.number : 0;
    }

    MafiaNet::SessionAcceptResult NetworkServer::AcceptRequest(MafiaNet::RakNetGUID guid, uint64_t request) {
        {
            const std::lock_guard guard(_clientsMutex);
            const auto it = _sessionRequests.find(guid.g);
            if (it == _sessionRequests.end() || it->second.number != request) {
                return MafiaNet::SessionAcceptResult::Expired;
            }
            it->second.accepted = request;
        }
        return _peer->AcceptSession(guid, _sessionConfig.data(), static_cast<unsigned int>(_sessionConfig.size()), MafiaNet::ConnectionSlot::Public);
    }

    bool NetworkServer::RejectRequest(MafiaNet::RakNetGUID guid, uint64_t request, const std::string &reason) {
        {
            const std::lock_guard guard(_clientsMutex);
            const auto it = _sessionRequests.find(guid.g);
            if (it == _sessionRequests.end() || it->second.number != request) {
                return false;
            }
            _sessionRequests.erase(it);
            _peerIdentities.erase(guid.g);
        }
        _peer->RejectSession(guid, reason.c_str());
        return true;
    }

    bool NetworkServer::TakeAcceptedRequest(MafiaNet::RakNetGUID guid) {
        const std::lock_guard guard(_clientsMutex);
        const auto it = _sessionRequests.find(guid.g);
        if (it == _sessionRequests.end()) {
            return false;
        }
        const bool accepted = it->second.accepted == it->second.number;
        _sessionRequests.erase(it);
        return accepted;
    }

    void NetworkServer::SendSessionStatus(MafiaNet::RakNetGUID guid, const std::string &status) {
        _peer->SendSessionStatus(guid, status.data(), static_cast<unsigned int>(std::min<size_t>(status.size(), MAXIMUM_SESSION_CONFIG_SIZE)));
    }

    uint32_t NetworkServer::GetPlayerCount() const {
        return _peer->NumberOfConnections();
    }

    std::optional<MafiaNet::PlayerId> NetworkServer::AcceptPlayer(MafiaNet::RakNetGUID guid) {
        return _peer->AcceptPlayer(MafiaNet::ToPeerGuid(guid));
    }

    bool NetworkServer::IsPlayer(MafiaNet::RakNetGUID guid) const {
        return _peer->GetPlayerId(MafiaNet::ToPeerGuid(guid)).has_value();
    }

    uint32_t NetworkServer::GetJoinedPlayerCount() const {
        std::vector<std::pair<MafiaNet::PlayerId, MafiaNet::PeerGuid>> players;
        _peer->GetPlayerList(players);
        return static_cast<uint32_t>(players.size());
    }

    void NetworkServer::KickPlayer(MafiaNet::RakNetGUID guid, DisconnectionReason reason, const std::string &customReason) {
        DisconnectPayload payload;
        payload.reason       = static_cast<uint32_t>(reason);
        payload.customReason = customReason;

        // Reason rides the disconnect notification, so no separate message races the close.
        MafiaNet::BitStream reasonData;
        payload.Serialize(&reasonData, true);
        // What is kept for the connection stays until its disconnection is handled (HandlePacket),
        // as for a player who leaves: whoever is told it left can still read who it was.
        _peer->CloseConnection(guid, true, 0, MafiaNet::Priority::Low, &reasonData);
    }

    void NetworkServer::ClearClientState(MafiaNet::RakNetGUID guid) {
        _messageBudgets.erase(guid.g);
        const std::lock_guard guard(_clientsMutex);
        _peerIdentities.erase(guid.g);
    }
} // namespace Framework::Networking
