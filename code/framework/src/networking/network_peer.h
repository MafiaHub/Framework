/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "channels.h"
#include "connection.h"
#include "rpc/client_identity.h"
#include "rpc/rpc.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <logging/logger.h>
#include <mafianet/message_identifiers.h>
#include <mafianet/packet_priority.h>
#include <mafianet/peer_interface.h>
#include <mafianet/remote_procedure_call.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <utils/hashing.h>
#include <utils/lifecycle.h>
#include <utils/version.h>
#include <vector>

namespace Framework::Networking::Replication {
    class ReplicationManager;
} // namespace Framework::Networking::Replication

namespace Framework::Networking {
    // Framework's own message ids. MafiaNet 1.0 starts application ids at ID_USER_PACKET_ENUM;
    // anything a project defines starts at kFirstProjectMessageId. The Framework defines none at
    // present: its traffic is RPCs and the session handshake.
    enum FrameworkMessageId : uint8_t {
        ID_FRAMEWORK_MESSAGE_END = ID_USER_PACKET_ENUM
    };
    inline constexpr uint8_t kFirstProjectMessageId = ID_FRAMEWORK_MESSAGE_END;

    class NetworkPeer: public Lifecycle {
      protected:
        friend class Replication::ReplicationManager;

        MafiaNet::RakPeerInterface *_peer = nullptr;
        MafiaNet::Packet *_packet         = nullptr;
        int _packetDataOffset             = 0; // Offset to skip timestamp prefix if present
        // Control packets dropped behind a timestamp since the last warning, which is written at most
        // once a second: a peer can send them as fast as it likes.
        uint64_t _droppedBehindTimestamp = 0;
        std::chrono::steady_clock::time_point _nextTimestampDropWarning {};
        fu2::function<bool(MafiaNet::Packet *) const> _onUnknownPacketCallback;

        // Build gate: the client sends its build token in its session request (ClientIdentity), and
        // the server refuses a mismatch before the admission gate (NetworkServer::HandlePacket).
        // RPC is built into the MafiaNet peer (_peer->GetRPC()).
        std::string _buildToken;

        // Owns the replicated entity world. The concrete peer's Init() attaches it and sets its role.
        std::unique_ptr<Replication::ReplicationManager> _replicationManager;
        // Shutdown's last step, once replication let go of the peer (ReplicationManager::ReleasePeer).
        void DestroyPeer();

        // Decoded RPC handlers registered via RegisterRPC<T>. Each is kept alive here for the peer's
        // lifetime; its address is the context MafiaNet's RPC hands back to DispatchRPC, so handlers can capture.
        // The identifier rides along so a salt change can re-key the slot (see SetIdentifierSalt).
        using RPCSlot = fu2::function<void(MafiaNet::BitStream *, MafiaNet::Packet *)>;
        struct RegisteredRPC {
            RPC::Identifier identifier;
            std::unique_ptr<RPCSlot> slot;
        };
        std::vector<RegisteredRPC> _rpcHandlers;

        // Deployment salt mixed into every RPC slot key (see rpc/rpc_identifier.h), and the tokens
        // derived from it so a send costs a lookup, not a hash. Keyed by digest; node-stable, so the
        // C strings handed to the RPC service stay valid for the peer's lifetime. Any thread that sends resolves
        // one, hence the mutex around the map.
        std::uint64_t _identifierSalt = RPC::kDefaultIdentifierSalt;
        std::mutex _identifierTokensMutex;
        std::unordered_map<std::uint64_t, RPC::Token> _identifierTokens;

        // See SetImmediateEvents.
        std::atomic<bool> _immediateEvents {false};

        static void DispatchRPC(MafiaNet::BitStream *bs, MafiaNet::Packet *packet, void *context) {
            auto *slot = static_cast<RPCSlot *>(context);
            if (slot && *slot) {
                (*slot)(bs, packet);
            }
        }

        MafiaNet::RPC &Rpc() const noexcept {
            return _peer->GetRPC();
        }

        // Whether the drain in progress was told to stop. One Receive() hands every RPC it finds to
        // its handler before it returns, so a dispatcher asks this to leave the rest unhandled.
        bool DrainStopped() const {
            return _drainStop != nullptr && _drainStop->load(std::memory_order_acquire);
        }

      private:
        // Handles the packet DrainPackets has just received.
        void Dispatch();
        // The draining thread's own, for the length of a drain.
        const std::atomic<bool> *_drainStop = nullptr;

      public:
        // Fixed token both peers use when verifyBuildToken is off; the check still passes.
        static constexpr const char *kBuildVerificationDisabledToken = "Framework::BuildVerificationDisabled";

        // The reason a server refuses a session request whose build token does not match. The client
        // reads it as DisconnectionReason::WRONG_VERSION rather than as a refusal to show as written.
        static constexpr const char *kWrongVersionRefusal = "Framework::WrongVersion";

        // Longest build token a server reads off the wire.
        static constexpr std::size_t kMaxBuildTokenLength = 1024;

        NetworkPeer();
        ~NetworkPeer();

        // Single source of truth for the gated build identity — must produce the same string on both
        // peers or the session request is refused.
        //
        // The Framework and mod versions are reduced to their major component: by the documented
        // semantics only a major bump moves the wire format, so a patch or minor release on either
        // must not lock out peers that have not rebuilt. The game version is kept whole — it tracks
        // the game executable, not our release cadence, and a different game build shifts the
        // pattern addresses the mod is compiled against.
        //
        // The RPC identifier salt rides along (see rpc/rpc_identifier.h): peers running different
        // salts derive different slot keys, and a mismatch has no other error path.
        //
        // `protocolTag` names a protocol choice both peers must share that is not in their versions,
        // such as the Transform codec (Replication::TransformCodecTag). Empty adds nothing, so the
        // token stays the one peers without such a choice compute.
        static std::string BuildToken(const std::string &gameName, const std::string &gameVersion, const std::string &fwVersion, const std::string &modVersion, std::uint64_t identifierSalt, const std::string &protocolTag = {}) {
            std::string token = gameName + '|' + gameVersion + '|' + Utils::Version::Major(fwVersion) + '|' + Utils::Version::Major(modVersion) + '|' + RPC::IdentifierSaltTag(identifierSalt).c_str();
            if (!protocolTag.empty()) {
                token += '|' + protocolTag;
            }
            return token;
        }

        // Set the local build token (see BuildToken). Call before connecting/accepting. A client sends
        // it in its session request (the integration copies it into ClientIdentity::buildToken).
        void SetBuildToken(const std::string &token);

        const std::string &GetBuildToken() const noexcept {
            return _buildToken;
        }

        // Set the deployment salt every RPC slot key is derived from. Slots already registered are
        // re-keyed, so the order against RegisterRPC does not matter; call before any peer connects.
        void SetIdentifierSalt(std::uint64_t salt);

        std::uint64_t GetIdentifierSalt() const {
            return _identifierSalt;
        }

        // The RPC slot key for an identifier under the current salt, valid for the peer's lifetime.
        const char *ResolveIdentifier(RPC::Identifier identifier);

        // RPCs sent at Priority::High on Channel::Events (SendRPC, BroadcastRPC, SendRawRPC) go at
        // Priority::Immediate instead: they leave at the next send rather than behind what else is
        // queued for that connection, such as the replication stream. Ordering on the channel is
        // unchanged. Off by default (NetworkTuning::immediateEvents); any thread may send meanwhile.
        void SetImmediateEvents(bool immediate) {
            _immediateEvents.store(immediate, std::memory_order_relaxed);
        }

        bool GetImmediateEvents() const {
            return _immediateEvents.load(std::memory_order_relaxed);
        }

        // The priority an RPC asked to go at `priority` on `channel` is sent at (SetImmediateEvents).
        MafiaNet::Priority SendPriority(MafiaNet::Priority priority, Channel channel) const {
            return priority == MafiaNet::Priority::High && channel == Channel::Events && GetImmediateEvents() ? MafiaNet::Priority::Immediate : priority;
        }

        // How long an unreliable message may wait in a connection's send queue before it is dropped
        // unsent (RakPeerInterface::SetUnreliableTimeout; 0 never drops it). False once the peer is
        // destroyed.
        bool SetUnreliableTimeout(uint32_t timeoutMs);

      protected:
        // Register a handler for RPC payload type T (see networking/rpc/rpc.h). The handler receives
        // the already-decoded payload and the raw packet, and may capture (e.g. the owning instance).
        // A decode wrapper around RegisterRawRPC below, which owns the slot mechanics. Matches the
        // Signal() send below.
        //
        // The client's form: NetworkClient makes this and RegisterRawRPC public. A server registers on
        // NetworkServer, whose handlers are given the sender and the world, and behind which sit the
        // short-payload check, the shutdown check and the timing. Protected here so that a server
        // mod holding a NetworkPeer * cannot register a handler that skips all three.
        template <RPC::Payload T>
        void RegisterRPC(fu2::function<void(const T &payload, MafiaNet::Packet *packet) const> handler) {
            RegisterRawRPC(T::kIdentifier, [cb = std::move(handler)](MafiaNet::BitStream *bs, MafiaNet::Packet *packet) {
                cb(RPC::Read<T>(bs), packet);
            });
        }

      public:
        // Send an RPC payload to every connected system, optionally excluding one (in broadcast mode
        // RakNet treats the guid as the system to SKIP — e.g. don't echo a client's own update back).
        // `channel` is the ordering channel: Events, the construction channel, unless the message
        // belongs to a stream that must not queue behind unrelated traffic.
        template <RPC::Payload T>
        void BroadcastRPC(T &payload, MafiaNet::Priority priority = MafiaNet::Priority::High, MafiaNet::Reliability reliability = MafiaNet::Reliability::ReliableOrdered, MafiaNet::RakNetGUID except = MafiaNet::UNASSIGNED_RAKNET_GUID, Channel channel = Channel::Events) {
            MafiaNet::BitStream bs;
            payload.Serialize(&bs, true);
            Rpc().Signal(ResolveIdentifier(T::kIdentifier), &bs, SendPriority(priority, channel), reliability, ToOrderingChannel(channel), except, true, false);
        }

        // Send an RPC payload to a single system, on the ordering channel `channel`.
        template <RPC::Payload T>
        void SendRPC(T &payload, MafiaNet::RakNetGUID guid, MafiaNet::Priority priority = MafiaNet::Priority::High, MafiaNet::Reliability reliability = MafiaNet::Reliability::ReliableOrdered, Channel channel = Channel::Events) {
            MafiaNet::BitStream bs;
            payload.Serialize(&bs, true);
            Rpc().Signal(ResolveIdentifier(T::kIdentifier), &bs, SendPriority(priority, channel), reliability, ToOrderingChannel(channel), guid, false, false);
        }

      protected:
        // Raw variant of RegisterRPC for handlers that decode the bitstream themselves (e.g. a
        // polymorphic tail). Prefer the typed RegisterRPC<T> for fixed-shape payloads. The callable
        // is stored for the peer's lifetime and reached through the RPC service's per-slot context, so no
        // file-static handler pointers are needed. Public on NetworkClient; see RegisterRPC.
        void RegisterRawRPC(RPC::Identifier identifier, fu2::function<void(MafiaNet::BitStream *, MafiaNet::Packet *)> handler) {
            auto slot     = std::make_unique<RPCSlot>(std::move(handler));
            void *context = slot.get();
            _rpcHandlers.push_back(RegisteredRPC {identifier, std::move(slot)});
            Rpc().RegisterSlot(ResolveIdentifier(identifier), &NetworkPeer::DispatchRPC, context, 0);
        }

      public:
        // Send a pre-encoded bitstream under a raw identifier (pairs with RegisterRawRPC).
        void SendRawRPC(RPC::Identifier identifier, MafiaNet::BitStream &bs, MafiaNet::RakNetGUID guid, MafiaNet::Priority priority = MafiaNet::Priority::High, MafiaNet::Reliability reliability = MafiaNet::Reliability::ReliableOrdered) {
            Rpc().Signal(ResolveIdentifier(identifier), &bs, SendPriority(priority, Channel::Events), reliability, ToOrderingChannel(Channel::Events), guid, false, false);
        }

        void Update() override;
        // Receives until nothing waits, handling each packet as it comes: plugins, RPC handlers,
        // HandlePacket, in arrival order. One thread calls it. Once `stop`, when given, is raised, no
        // further packet is handled: a server's RPCs still in the queue are dropped unhandled, and
        // the rest is left in the peer.
        void DrainPackets(const std::atomic<bool> *stop = nullptr);
        // Told by a PacketThread as it starts on this peer: from here on another thread reads what
        // was registered. A server closes its registrations (NetworkServer).
        virtual void OnPacketThreadStarting() {}
        virtual bool HandlePacket(uint8_t packetID, MafiaNet::Packet *packet) = 0;

        // Byte offset of the packet id in a datagram, skipping an optional ID_TIMESTAMP + 8-byte
        // MafiaNet::Time prefix. Returns -1 if too short. Pure + tested so the skip width can't drift
        // from what RakNet writes (a wrong width reads the id mid-timestamp — phantom control packets).
        static int ResolvePacketDataOffset(const uint8_t *data, uint32_t length);

        // Whether a packet whose id sits behind an ID_TIMESTAMP prefix may be dispatched. MafiaNet
        // refuses the ids it generates locally (connection, session and authentication events)
        // from a remote peer only when they are the first byte, so behind a prefix they would reach HandlePacket as if the library had raised them. Nothing legitimate
        // timestamps one: only application-defined packets carry a prefix (replication takes its own
        // packets off a shared peer before they are dispatched).
        static bool IsAllowedBehindTimestamp(uint8_t packetID);

        // Server-only; base no-op lets shared code kick through a NetworkPeer* without a cast.
        virtual void KickPlayer(MafiaNet::RakNetGUID, DisconnectionReason, const std::string & = "") {}

        // Server-only; the identity the peer announced via ClientIdentity (unverified), if it is
        // connected. A copy: the connection may go, on another thread, while the caller reads it.
        virtual std::optional<RPC::ClientIdentity> GetPeerIdentity(MafiaNet::RakNetGUID) const {
            return std::nullopt;
        }

        // Server-only; the connection's average round-trip time in ms, or -1 if unavailable.
        virtual int GetPing(MafiaNet::RakNetGUID) const {
            return -1;
        }

        // Server-only; the connection's remote IP address (no port), or empty if unavailable.
        virtual std::string GetAddress(MafiaNet::RakNetGUID) const {
            return "";
        }

        // Handles packets not claimed by the peer or replication plugin. Return true when the
        // packet id is recognized; only packets declined by this handler are logged as unknown.
        void SetUnknownPacketHandler(fu2::function<bool(MafiaNet::Packet *) const> callback) {
            _onUnknownPacketCallback = std::move(callback);
        }

        MafiaNet::Packet *GetPacket() const noexcept {
            return _packet;
        }

        int GetPacketDataOffset() const noexcept {
            return _packetDataOffset;
        }

        // --- Escape hatches ---
        // The accessors below hand out the raw MafiaNet objects for features the framework doesn't
        // wrap. Prefer the typed RPC API above (RegisterRPC<T>/BroadcastRPC<T>/SendRPC<T>) and
        // ReplicationManager's typed entity accessors; reach for these only when those don't cover it.
        MafiaNet::RakPeerInterface *GetPeer() const noexcept {
            return _peer;
        }

        static const char *GetStartupResultString(uint8_t id);
        static const char *GetConnectionAttemptString(uint8_t id);

        MafiaNet::RPC *GetRPC() noexcept {
            return &_peer->GetRPC();
        }

        Replication::ReplicationManager *GetReplicationManager() const noexcept {
            return _replicationManager.get();
        }
    };
} // namespace Framework::Networking
