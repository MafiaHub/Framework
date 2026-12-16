/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "network_client.h"

#include "replication/replication_manager.h"

#include <logging/logger.h>

#include <mafianet/bit_stream.h>
#include <mafianet/defines.h>
#include <mafianet/ecs.h>
#include <mafianet/message_identifiers.h>

#include <algorithm>

namespace Framework::Networking {
    namespace {
        // How long Shutdown() blocks to flush the disconnection notification to the server, in ms.
        // Short because it is a single Immediate-priority packet to one peer.
        constexpr unsigned int kShutdownBlockDurationMs = 100;

        // The client talks to one server at a time, so the peer reserves a single slot.
        constexpr unsigned short kMaxConnections = 1;

        // Longer than any server's admission window (30 s by default, restarted by every status), so it
        // is always the server that answers; this only catches a server that stopped answering at all.
        constexpr MafiaNet::TimeMS kSessionTimeoutMs = 120000;
    } // namespace

    NetworkClient::NetworkClient(): NetworkPeer(), _state(PeerState::DISCONNECTED) {}

    NetworkClient::NetworkClient(std::string bindHost): NetworkPeer(), _bindHost(std::move(bindHost)), _state(PeerState::DISCONNECTED) {}

    NetworkClient::~NetworkClient() {
        Shutdown();
    }

    Utils::Result<void, Error> NetworkClient::Init() {
        MafiaNet::SocketDescriptor sd(0, _bindHost.empty() ? nullptr : _bindHost.c_str());
        const MafiaNet::StartupResult result = _peer->Startup(kMaxConnections, &sd, 1);
        if (result != MafiaNet::RAKNET_STARTED && result != MafiaNet::RAKNET_ALREADY_STARTED) {
            return Error(std::string("Failed to start networking peer: ") + GetStartupResultString(result));
        }

        // Run replication as a client over this peer. Once only: Connect() calls Init() again after a
        // disconnect shut the peer down, and the world (with its frozen protocol) outlives that.
        if (!_initialized) {
            _replicationManager->Init(_peer, false);
        }

        _initialized = true;
        return {};
    }

    void NetworkClient::Shutdown() {
        if (!_peer) {
            return;
        }

        // Replication stops here; the peer itself is destroyed after the world (ReleasePeer).
        _replicationManager->Stop();

        // DestroyInstance only deletes the peer. Without this the notification
        // never goes out and the server waits out its connection-lost timeout.
        _peer->Shutdown(kShutdownBlockDurationMs, 0, MafiaNet::Priority::Immediate);

        ReleasePeer();

        Lifecycle::Shutdown();
    }

    Utils::Result<void, Error> NetworkClient::Connect(const std::string &host, int32_t port, const std::string &password, const std::string &sessionPayload) {
        if (_state != PeerState::DISCONNECTED) {
            return Error("Cannot connect: the client is already connected");
        }

        if (!_peer) {
            return Error("Cannot connect: network peer is null");
        }

        // RakNet reports Connect() as started even when no slot is free, so a connection still
        // occupying one (CloseConnection is asynchronous) would fail this attempt silently.
        if (_peer->IsActive() && _peer->NumberOfConnections() > 0) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("A previous connection was still open; resetting the networking peer before connecting");
            _peer->Shutdown(kShutdownBlockDurationMs, 0, MafiaNet::Priority::Immediate);
        }

        if (!_peer->IsActive()) {
            if (auto initResult = Init(); !initResult) {
                return initResult;
            }
        }

        _initialReplicationDownloadComplete = false;
        _buildVerified                      = false;
        _state                              = PeerState::CONNECTING;

        // The server decides on this before it reports the connection. How long it may take is its own
        // business -- a queue keeps restarting the clock with status -- so the client waits generously
        // and leaves a dead server to the transport's own timeout.
        _peer->SetSessionConfig(sessionPayload.data(), static_cast<unsigned int>(std::min<size_t>(sessionPayload.size(), MAXIMUM_SESSION_CONFIG_SIZE)));
        _peer->SetSessionTimeout(kSessionTimeoutMs);

        const MafiaNet::ConnectionAttemptResult result = _peer->Connect(host.c_str(), port, password.c_str(), password.length());
        if (result != MafiaNet::CONNECTION_ATTEMPT_STARTED) {
            _state = PeerState::DISCONNECTED;
            return Error(std::string("Failed to connect to ") + host + ":" + std::to_string(port) + ": " + GetConnectionAttemptString(result));
        }

        // Replication begins once the server accepts the connection and the protocol hash.
        _replicationManager->Start();
        return {};
    }

    Utils::Result<void, Error> NetworkClient::Disconnect() {
        if (!_peer) {
            return Error("Cannot disconnect: network peer is null");
        }

        if (_state == PeerState::DISCONNECTED) {
            return {};
        }

        _peer->Shutdown(kShutdownBlockDurationMs, 0, MafiaNet::Priority::Immediate);
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Disconnecting from the server...");

        if (_onPlayerDisconnectedCallback) {
            // Locally initiated: there is no inbound packet, so pass null rather than a stale _packet.
            _onPlayerDisconnectedCallback(nullptr, DisconnectionReason::GRACEFUL_SHUTDOWN, "");
        }
        ResetConnectionState();

        return {};
    }

    void NetworkClient::ResetConnectionState() {
        if (_peer) {
            MafiaNet::SystemAddress systems[kMaxConnections];
            unsigned short count = kMaxConnections;
            if (_peer->GetConnectionList(systems, &count)) {
                for (unsigned short i = 0; i < count; ++i) {
                    _peer->CloseConnection(systems[i], true);
                }
            }
        }

        // Destroys the remote entities; the next Connect() starts replication again.
        _replicationManager->Stop();

        _state                              = PeerState::DISCONNECTED;
        _initialReplicationDownloadComplete = false;
        _buildVerified                      = false;
    }

    void NetworkClient::NotifyInitialReplicationDownloaded() {
        if (_initialReplicationDownloadComplete) {
            return;
        }
        _initialReplicationDownloadComplete = true;
        if (_onInitialReplicationDownloadedCallback) {
            _onInitialReplicationDownloadedCallback();
        }
    }

    void NetworkClient::CheckInitialReplication() {
        if (_initialReplicationDownloadComplete || _state != PeerState::CONNECTED || !_replicationManager->IsStarted()) {
            return;
        }
        // MafiaNet sends no "initial snapshot" marker: the first server update applied after the
        // protocol was accepted carries every entity in view, so a server tick received while
        // authorized is that snapshot applied.
        flecs::world &world                        = _replicationManager->Flecs();
        const MafiaNet::ecs::ClientStatus *status  = world.try_get<MafiaNet::ecs::ClientStatus>();
        const MafiaNet::ecs::ReplicationTick *tick = world.try_get<MafiaNet::ecs::ReplicationTick>();
        if (status != nullptr && status->state == MafiaNet::ecs::ClientStatus::State::Authorized && tick != nullptr && tick->value != 0) {
            NotifyInitialReplicationDownloaded();
        }
    }

    void NetworkClient::SendBuildToken(const MafiaNet::RakNetGUID &server) {
        MafiaNet::BitStream bs;
        bs.Write(static_cast<MafiaNet::MessageID>(ID_FRAMEWORK_BUILD_TOKEN));
        bs.WriteString(_buildToken);
        _peer->Send(&bs, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, ToOrderingChannel(Channel::Events), server, false);
        _buildVerificationDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kBuildVerificationTimeoutMs);
    }

    void NetworkClient::CheckBuildVerificationTimeout() {
        if (_state != PeerState::CONNECTED || _buildVerified || std::chrono::steady_clock::now() < _buildVerificationDeadline) {
            return;
        }
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Build verification timed out, disconnecting");
        if (_onPlayerDisconnectedCallback) {
            _onPlayerDisconnectedCallback(nullptr, DisconnectionReason::BUILD_VERIFICATION_TIMEOUT, "");
        }
        ResetConnectionState();
    }

    void NetworkClient::DrainStalePackets() {
        if (!_peer) {
            return;
        }

        // Receive() runs the plugin update pass, so the plugins still see what we discard.
        MafiaNet::Packet *packet = _peer->Receive();
        while (packet) {
            _peer->DeallocatePacket(packet);
            packet = _peer->Receive();
        }
        _packet = nullptr;
    }

    void NetworkClient::Update() {
        if (_state != PeerState::CONNECTING && _state != PeerState::CONNECTED) {
            // The peer keeps running, so its queue still has to be emptied: anything left in it is
            // dispatched by the next Connect() and read as an event of the new session.
            DrainStalePackets();
            return;
        }

        NetworkPeer::Update();
        CheckInitialReplication();
        CheckBuildVerificationTimeout();
    }

    bool NetworkClient::HandlePacket(uint8_t packetID, MafiaNet::Packet *packet) {
        switch (packetID) {
        case ID_SESSION_CONFIG_STATUS: {
            const unsigned int offset = static_cast<unsigned int>(_packetDataOffset) + 1;
            if (_state == PeerState::CONNECTING && _onSessionStatusCallback) {
                _onSessionStatusCallback(_packet->length > offset ? std::string(reinterpret_cast<const char *>(_packet->data) + offset, _packet->length - offset) : std::string());
            }
            return true;
        };

        case ID_CONNECTION_REQUEST_ACCEPTED: {
            _state = PeerState::CONNECTED;
            if (_onPlayerConnectedCallback) {
                _onPlayerConnectedCallback(_packet);
            }
            // Prove our build matches before anything else; the server sends ServerResources only
            // after this passes. A mismatch is handled by ID_FRAMEWORK_BUILD_VERDICT below.
            if (_buildToken.empty()) {
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Cannot verify server build: local build token is not set");
                if (_onPlayerDisconnectedCallback) {
                    _onPlayerDisconnectedCallback(_packet, DisconnectionReason::WRONG_VERSION, "");
                }
                ResetConnectionState();
                return true;
            }
            SendBuildToken(_packet->guid);
            return true;
        };

        case ID_NO_FREE_INCOMING_CONNECTIONS: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                _onPlayerDisconnectedCallback(_packet, DisconnectionReason::NO_FREE_SLOT, "");
            }
            ResetConnectionState();
            return true;
        };

        case ID_DISCONNECTION_NOTIFICATION: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                // A kick carries a reason payload after the id; a plain disconnect has none.
                DisconnectionReason reason = DisconnectionReason::GRACEFUL_SHUTDOWN;
                std::string customReason;
                if (_packet->length - _packetDataOffset > sizeof(MafiaNet::MessageID)) {
                    MafiaNet::BitStream bs(_packet->data + _packetDataOffset, _packet->length - _packetDataOffset, false);
                    bs.IgnoreBytes(sizeof(MafiaNet::MessageID));
                    DisconnectPayload payload;
                    payload.Serialize(&bs, false);
                    reason       = static_cast<DisconnectionReason>(payload.reason);
                    customReason = payload.customReason;
                }
                _onPlayerDisconnectedCallback(_packet, reason, customReason);
            }
            ResetConnectionState();
            return true;
        };

        case ID_CONNECTION_LOST: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                _onPlayerDisconnectedCallback(_packet, DisconnectionReason::LOST, "");
            }
            ResetConnectionState();
            return true;
        };

        case ID_CONNECTION_ATTEMPT_FAILED: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                // A server that refused the session request says why after the id; a plain failure to
                // reach it, or a session that timed out, carries nothing.
                const unsigned int offset = static_cast<unsigned int>(_packetDataOffset) + 1;
                if (_packet->length > offset) {
                    _onPlayerDisconnectedCallback(_packet, DisconnectionReason::CONNECTION_REFUSED, std::string(reinterpret_cast<const char *>(_packet->data) + offset, _packet->length - offset));
                }
                else {
                    _onPlayerDisconnectedCallback(_packet, DisconnectionReason::FAILED, "");
                }
            }
            ResetConnectionState();
            return true;
        };

        case ID_INVALID_PASSWORD: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                _onPlayerDisconnectedCallback(_packet, DisconnectionReason::INVALID_PASSWORD, "");
            }
            ResetConnectionState();
            return true;
        };

        case ID_CONNECTION_BANNED: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                _onPlayerDisconnectedCallback(_packet, DisconnectionReason::BANNED, "");
            }
            ResetConnectionState();
            return true;
        };

        // Build gate: verified -> wait for the server's ServerResources RPC; mismatch -> disconnect.
        // The server kicks a mismatch with WRONG_VERSION as well; whichever arrives first wins.
        case ID_FRAMEWORK_BUILD_VERDICT: {
            const unsigned int offset = static_cast<unsigned int>(_packetDataOffset) + 1;
            const bool matches        = _packet->length > offset && _packet->data[offset] == 1;
            if (matches) {
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Build verified by server");
                _buildVerified = true;
                return true;
            }
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Build mismatch with server, disconnecting");
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                _onPlayerDisconnectedCallback(_packet, DisconnectionReason::WRONG_VERSION, "");
            }
            ResetConnectionState();
            return true;
        };
        case ID_FRAMEWORK_BUILD_TOKEN: return true;

        // Transport refusals specific to MafiaNet 1.0's encrypted handshake: the peers disagree on
        // EncryptionMode, or the server failed the identity pin.
        case ID_REMOTE_SYSTEM_REQUIRES_ENCRYPTION:
        case ID_OUR_SYSTEM_REQUIRES_SECURITY:
        case ID_PUBLIC_KEY_MISMATCH:
        case ID_INCOMPATIBLE_PROTOCOL_VERSION: {
            if (_state != PeerState::DISCONNECTED && _onPlayerDisconnectedCallback) {
                _onPlayerDisconnectedCallback(_packet, packetID == ID_INCOMPATIBLE_PROTOCOL_VERSION ? DisconnectionReason::WRONG_VERSION : DisconnectionReason::FAILED, "");
            }
            ResetConnectionState();
            return true;
        };

        case ID_READY_EVENT_ALL_SET: {
            // Payload: message id then int eventId (ReadyEvent::PushCompletionPacket).
            MafiaNet::BitStream bs(_packet->data + _packetDataOffset, _packet->length - _packetDataOffset, false);
            bs.IgnoreBytes(sizeof(MafiaNet::MessageID));
            int eventId = 0;
            bs.Read(eventId);
            if (_onConnectionReadyCallback) {
                _onConnectionReadyCallback(eventId);
            }
            return true;
        };
        case ID_READY_EVENT_SET:
        case ID_READY_EVENT_UNSET:
        case ID_READY_EVENT_QUERY:
        case ID_READY_EVENT_FORCE_ALL_SET: return true;
        }
        return false;
    }

    std::string_view NetworkClient::GetRemoteSessionConfig(MafiaNet::RakNetGUID guid) const {
        if (!_peer) {
            return {};
        }
        unsigned int length = 0;
        const char *raw     = _peer->GetRemoteSessionConfig(guid, &length);
        return raw && length > 0 ? std::string_view(raw, length) : std::string_view {};
    }

    int NetworkClient::GetPing() const {
        if (!_peer || _state != PeerState::CONNECTED) {
            return 0;
        }

        return _peer->GetAveragePing(_peer->GetSystemAddressFromIndex(0));
    }
} // namespace Framework::Networking
