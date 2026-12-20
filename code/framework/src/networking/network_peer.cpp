/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "network_peer.h"

#include "errors.h"
#include "replication/replication_manager.h"
#include "replication/world.h"

#include <logging/logger.h>
#include <utils/profiler.h>

namespace Framework::Networking {
    NetworkPeer::NetworkPeer() {
        _peer = MafiaNet::RakPeerInterface::GetInstance();

        // RPC is built into the peer. Connections are encrypted by MafiaNet's default
        // (EncryptionMode::Required) on both ends, the session request (ClientIdentity) included.

        _replicationManager = std::make_unique<Replication::ReplicationManager>();
    }

    NetworkPeer::~NetworkPeer() {
        _replicationManager.reset();
        if (_peer) {
            MafiaNet::RakPeerInterface::DestroyInstance(_peer);
        }
    }

    void NetworkPeer::DestroyPeer() {
        MafiaNet::RakPeerInterface::DestroyInstance(_peer);
        _peer = nullptr;
    }

    void NetworkPeer::SetBuildToken(const std::string &token) {
        if (token.size() > kMaxBuildTokenLength) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Networking build token is {} bytes, over the {} byte limit", token.size(), kMaxBuildTokenLength);
        }
        _buildToken = token;
    }

    bool NetworkPeer::SetUnreliableTimeout(uint32_t timeoutMs) {
        if (_peer == nullptr) {
            return false;
        }
        _peer->SetUnreliableTimeout(static_cast<MafiaNet::TimeMS>(timeoutMs));
        return true;
    }

    void NetworkPeer::SetIdentifierSalt(std::uint64_t salt) {
        if (salt == _identifierSalt) {
            return;
        }
        // Slots registered under the old salt would otherwise keep answering to keys no peer sends.
        for (const auto &registered : _rpcHandlers) {
            Rpc().UnregisterSlot(ResolveIdentifier(registered.identifier));
        }
        _identifierSalt = salt;
        {
            const std::lock_guard guard(_identifierTokensMutex);
            _identifierTokens.clear();
        }
        for (const auto &registered : _rpcHandlers) {
            Rpc().RegisterSlot(ResolveIdentifier(registered.identifier), &NetworkPeer::DispatchRPC, registered.slot.get(), 0);
        }
    }

    const char *NetworkPeer::ResolveIdentifier(RPC::Identifier identifier) {
        const std::lock_guard guard(_identifierTokensMutex);
        const auto it = _identifierTokens.find(identifier.digest);
        if (it != _identifierTokens.end()) {
            return it->second.c_str();
        }
        return _identifierTokens.emplace(identifier.digest, RPC::TokenFor(_identifierSalt, identifier)).first->second.c_str();
    }

    void NetworkPeer::Update() {
        if (!_peer) {
            return;
        }

        // A client's whole tick; a server splits it between its tick thread (NetworkServer::Update)
        // and whoever drains its packets. Replication shares the peer (sharedPeer): its packets are
        // taken by MafiaNet as Receive() runs and applied by the pass that follows the drain.
        DrainPackets();
        _replicationManager->Update();
        Replication::World::Settle();
    }

    void NetworkPeer::DrainPackets(const std::atomic<bool> *stop) {
        if (!_peer) {
            return;
        }
        FW_PROFILE_SCOPE_N("Networking::Receive");
        [[maybe_unused]] uint64_t packets = 0; // read by the profiler zone only
        _drainStop                        = stop;
        while (stop == nullptr || !stop->load(std::memory_order_acquire)) {
            _packet = _peer->Receive();
            if (_packet == nullptr) {
                break;
            }
            ++packets;
            Dispatch();
            _peer->DeallocatePacket(_packet);
        }
        _packet    = nullptr;
        _drainStop = nullptr;
        // What the handlers put off while they held an entity: a destruction or a state change made
        // from inside one of their callbacks.
        Replication::World::Settle();
        FW_PROFILE_VALUE(packets);
    }

    void NetworkPeer::Dispatch() {
        if (_packet->length == 0) {
            return;
        }
        const int offset = ResolvePacketDataOffset(_packet->data, _packet->length);
        if (offset < 0) {
            return;
        }
        _packetDataOffset      = offset;
        const uint8_t packetID = _packet->data[_packetDataOffset];
        if (_packetDataOffset != 0 && !IsAllowedBehindTimestamp(packetID)) {
            ++_droppedBehindTimestamp;
            const auto now = std::chrono::steady_clock::now();
            if (now >= _nextTimestampDropWarning) {
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->warn("Dropped {} control packet(s) sent behind a timestamp, last one {} from {}", _droppedBehindTimestamp, packetID, _packet->guid.g);
                _droppedBehindTimestamp   = 0;
                _nextTimestampDropWarning = now + std::chrono::seconds(1);
            }
            return;
        }

        if (!HandlePacket(packetID, _packet)) {
            if (_onUnknownPacketCallback && _onUnknownPacketCallback(_packet)) {
                return;
            }
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->trace("Received unknown packet {}", packetID);
        }
    }

    int NetworkPeer::ResolvePacketDataOffset(const uint8_t *data, uint32_t length) {
        if (length == 0) {
            return -1;
        }
        if (data[0] != ID_TIMESTAMP) {
            return 0;
        }
        // ID_TIMESTAMP is followed by a MafiaNet::Time (8 bytes); a frame too short to also hold a
        // real id is malformed — drop it rather than dispatching ID_TIMESTAMP as the id.
        if (length <= 1 + sizeof(MafiaNet::Time)) {
            return -1;
        }
        return 1 + static_cast<int>(sizeof(MafiaNet::Time));
    }

    bool NetworkPeer::IsAllowedBehindTimestamp(uint8_t packetID) {
        return packetID >= ID_USER_PACKET_ENUM;
    }

    const char *NetworkPeer::GetStartupResultString(uint8_t id) {
        return StartupResultString[id];
    }

    const char *NetworkPeer::GetConnectionAttemptString(uint8_t id) {
        return ConnectionAttemptString[id];
    }
} // namespace Framework::Networking
