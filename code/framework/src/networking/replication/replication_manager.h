/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "components.h"
#include "entity_registry.h"
#include "state_bag.h"
#include "world.h"

#include <mafianet/ecs.h>
#include <mafianet/peer_interface.h>

#include <flecs.h>

#include <function2/function2.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Framework::Networking::Replication {
    // Identifies one state-change subscription. Zero is never handed out.
    using StateChangeHandle                                      = uint32_t;
    inline constexpr StateChangeHandle kInvalidStateChangeHandle = 0;

    // The replicated world: owns the flecs::world that is the replicated state, imports the
    // Framework's protocol (and the game's) into it, and runs MafiaNet's ECS replication over the
    // peer. MafiaNet does the rest: change detection, spawns and despawns, interest (ecs::Spatial,
    // ecs::InterestObserver), owner authority (ecs::OwnedBy, Writer::Owner components), delegated
    // simulation (ecs::Delegated), interpolation on clients.
    //
    // What this class adds is the Framework's model on top: entity types (EntityRegistry), ids that
    // both peers share (EntityId, MafiaNet's network id), a player's avatar (the entity interest is centred on), the
    // Streaming component mapped onto MafiaNet's interest components, state bags, and the World's
    // thread-safe handles on the server.
    //
    // Lifecycle: Init, then register the game's protocol (RegisterProtocol, EntityRegistry types)
    // before Start; once started the protocol is frozen. Update runs one pass of the world (receive,
    // the game's systems, send) and is the tick thread's. Replication shares the peer with the
    // Framework's packet loop (ecs::ServerConfig::sharedPeer), which keeps polling it.
    class ReplicationManager final {
      public:
        ReplicationManager();
        ~ReplicationManager();
        ReplicationManager(const ReplicationManager &)            = delete;
        ReplicationManager &operator=(const ReplicationManager &) = delete;

        void Init(MafiaNet::RakPeerInterface *peer, bool isServer);

        // Registers components, traits, messages and systems of the game's protocol: run at Start,
        // after the Framework's and every EntityRegistry type's, on both peers in the same order.
        void RegisterProtocol(std::function<void(flecs::world &)> registrar);

        // Server: the peer is started and accepting. Client: the peer is (being) connected; replication
        // begins when the connection is accepted. Freezes the protocol.
        void Start();
        // Stops replicating: a server destroys its connection entities, a client its remote entities.
        void Stop();
        bool IsStarted() const {
            return _started;
        }
        // Stops replicating and forgets the peer, which may then be destroyed (MafiaNet lets go of it
        // when the role is removed). For the peer's own shutdown: nothing starts again afterwards.
        void ReleasePeer();

        // One pass of the world, on the tick thread: ReceivePhase, the game's phases and SimulatePhase,
        // SendPhase. Holds the world for writing throughout.
        //
        // On a server the pass ends with MafiaNet's send (ecs::Send, called here rather than by a system
        // in SendPhase, which is disabled: a server's own system of that phase does not run). Nothing of
        // the game's systems runs in it, and all it reaches is held with the world.
        void Update();
        // Server: `before` is called when the game's phases are over and only the send is left, with the
        // world still held; `after` once the send is over and the world let go, before anything the pass
        // put off (World::WhenNoneHeld) runs. For what the tick thread may give up for the length of the
        // send. Set before the first Update, and from the thread that calls it.
        void SetAroundSend(fu2::function<void()> before, fu2::function<void()> after);
        double LastPassMs() const {
            return _lastPassMs;
        }

        // Configuration of MafiaNet's replication, before or after Start (setting it again updates it).
        void ConfigureServer(const std::function<void(MafiaNet::ecs::ServerConfig &)> &edit);
        void ConfigureClient(const std::function<void(MafiaNet::ecs::ClientConfig &)> &edit);

        bool IsServer() const {
            return _isServer;
        }
        MafiaNet::PeerGuid GetMyGUID() const;

        // --- The world ---
        // Whether Init has made the world yet: GetWorld and Flecs dereference it.
        bool HasWorld() const {
            return _world != nullptr;
        }
        World &GetWorld() {
            return *_world;
        }
        // The flecs world unguarded: on a server only from a thread that holds the World.
        flecs::world &Flecs() {
            return *_flecs;
        }
        // Server: the ConnectedClient entity of a peer, or an empty entity. For a caller holding the world.
        // Empty too from ConnectionClosed until replication has dropped that connection: MafiaNet still
        // gives its entity for the GUID then, and what is asked from there on is asked for the next one.
        flecs::entity FindClient(MafiaNet::PeerGuid guid);
        // Server: the end of the peer's connection has been handled, by whoever polls the peer
        // (NetworkServer, once the mod was told). From here on the GUID stands for its next connection, which
        // may join before the pass that drops this one: the avatar stops being the GUID's viewer, and is
        // destroyed with the connection in that pass; nothing admits, shows to or gives ownership to the
        // connection that ended.
        void ConnectionClosed(MafiaNet::PeerGuid guid);
        // Whether replication to this peer runs (its protocol was accepted).
        bool HasConnection(MafiaNet::PeerGuid guid);
        // Server, with ecs::ServerConfig::requireAdmission: nothing replicates to a connection until it
        // is admitted (ecs::Admitted, the player joined), and withdrawing it despawns everything there.
        // A connection replication has not seen yet (its first receive phase is still to come) is
        // admitted when it arrives. False on a peer that is not a server.
        bool SetAdmitted(MafiaNet::PeerGuid guid, bool admitted);

        // --- Authority (server) ---
        // Hands control of the entity to a client (its Writer::Owner components, Transform included,
        // are then written by that client), or back to the server with UNASSIGNED_PEER_GUID. False if
        // the entity or the client does not resolve.
        bool SetOwner(EntityId id, MafiaNet::PeerGuid guid);
        bool SetOwner(flecs::entity entity, MafiaNet::PeerGuid guid);
        MafiaNet::PeerGuid GetOwner(EntityId id);
        // Pushes the server's values of the owner-written components to the owner, which adopts them
        // (a teleport, a correction): ecs::CorrectOwner. No-op for an unowned entity.
        void ForceState(EntityId id);
        void ForceState(flecs::entity entity);
        // Fired when an entity's owner changes, by SetOwner or by a delegation election. UNASSIGNED on
        // either side means the server.
        void SetOnOwnerChanged(fu2::function<void(EntityId, MafiaNet::PeerGuid previous, MafiaNet::PeerGuid current) const> callback) {
            _onOwnerChanged = std::move(callback);
        }

        // --- Avatars (a connection's entity, e.g. a player's ped) ---
        // Interest for that connection is centred on its avatar, from its Transform and Streaming.
        void SetViewer(MafiaNet::PeerGuid guid, EntityId id);
        EntityId GetViewerId(MafiaNet::PeerGuid guid) const;
        std::vector<std::pair<MafiaNet::PeerGuid, EntityId>> GetViewerIds() const;
        void ClearViewer(MafiaNet::PeerGuid guid);

        // --- Visibility (server) ---
        // Moves the entity to another virtual world (dimension).
        void SetVirtualWorld(EntityId id, MafiaNet::VirtualWorldId virtualWorld);
        // Always sent to this client, whatever interest says: (ecs::VisibleTo, client).
        void SetVisibleTo(EntityId id, MafiaNet::PeerGuid guid, bool visible);
        // Who may be sent the entity (ViewerFilter, applied as MafiaNet's ecs::ViewerFilter, which covers
        // those that join later); an open filter lifts it.
        void SetViewerFilter(EntityId id, const ViewerFilter &filter);
        void SetViewerFilter(flecs::entity entity, const ViewerFilter &filter);
        // Streams the entity to this one connection alone; UNASSIGNED_PEER_GUID lifts it.
        void SetStreamTarget(EntityId id, MafiaNet::PeerGuid guid);

        // --- Delegated simulation (server) ---
        // The server elects a nearby client to simulate the entity (it becomes the owner). nullopt
        // stops electing and keeps the current owner.
        void SetDelegation(EntityId id, std::optional<MafiaNet::DelegationPolicy> policy);

        // --- Interest management (server) ---
        // Turns interest on over a square world extent. Before Start.
        void ConfigureGrid(float cellSize, float worldMin, float worldMax);
        // Per-type cap on entities in view per client (0 = uncapped).
        void SetInterestBudget(uint32_t typeId, uint32_t maxCount);
        void SetInterestBudget(const std::string &typeName, uint32_t maxCount) {
            SetInterestBudget(EntityRegistry::TypeId(typeName), maxCount);
        }
        // Holds a type to each entity's own streaming range instead of the viewer's.
        void SetInterestUsesEntityRange(uint32_t typeId, bool usesEntityRange);
        // How far past its streaming range an entity stays in view, as a fraction of the range.
        void SetInterestStreamOutMargin(float fraction) {
            _streamOutMargin = fraction;
        }
        // The ground plane interest, rates and delegation measure distance on: X/Z of a Y-up world (the
        // default), or X/Y of a Z-up one (Unreal). Read by the tick's systems: set it before Start, or
        // from the tick thread (it takes effect at the next pass).
        void SetInterestGroundPlaneXY(bool groundXY) {
            _groundPlaneXY = groundXY;
        }

        // --- State bags ---
        // Subscribe to bag changes on this peer: the server on write, a client on apply.
        StateChangeHandle AddStateChangeHandler(const StateChangeFilter &filter, fu2::function<void(const StateChange &) const> callback);
        void RemoveStateChangeHandler(StateChangeHandle handle);
        void NotifyStateChanged(const StateChange &change);

        // --- Lifecycle callbacks ---
        // Server: a connection closed, before its avatar is destroyed (it is no longer the GUID's viewer:
        // see ConnectionClosed). Runs inside Update.
        void SetOnClientDisconnect(fu2::function<void(MafiaNet::PeerGuid) const> callback) {
            _onClientDisconnect = std::move(callback);
        }
        void SetOnEntityCreated(fu2::function<void(EntityId) const> callback) {
            _world->SetOnEntityCreated(std::move(callback));
        }
        void SetOnEntityDestroyed(fu2::function<void(EntityId) const> callback) {
            _world->SetOnEntityDestroyed(std::move(callback));
        }

      private:
        void RegisterServerSystems();
        void ApplyCategoryLimits();
        uint16_t CategoryOf(uint32_t typeId);
        MafiaNet::PeerGuid GuidOfClient(flecs::entity_t client) const;
        void MirrorOwner(flecs::entity entity, MafiaNet::PeerGuid owner);
        void SyncViewerFilter(flecs::entity entity, const Streaming &streaming);
        MafiaNet::SpatialPoint PointOf(const glm::vec3 &position) const;

        MafiaNet::RakPeerInterface *_peer = nullptr;
        bool _isServer                    = false;
        bool _started                     = false;
        bool _protocolRegistered          = false;
        void ReleaseWorld();

        std::unique_ptr<flecs::world> _flecs;
        std::unique_ptr<World> _world;
        std::vector<std::function<void(flecs::world &)>> _protocols;

        MafiaNet::ecs::ServerConfig _serverConfig;
        MafiaNet::ecs::ClientConfig _clientConfig;
        float _streamOutMargin = 0.2f;
        bool _groundPlaneXY    = false;

        // Interest categories, one per entity type that has a budget or its own range rule.
        std::unordered_map<uint32_t, uint16_t> _categories;
        std::unordered_map<uint16_t, uint32_t> _categoryLimits;
        std::unordered_map<uint16_t, bool> _categoryUsesEntityRange;
        bool _categoriesApplied = false;

        mutable std::mutex _viewersMutex;
        std::unordered_map<MafiaNet::PeerGuid, EntityId> _viewers;
        // The avatars of connections that ended (ConnectionClosed), until the pass that drops each connection
        // destroys its own. Under _viewersMutex.
        std::vector<std::pair<MafiaNet::PeerGuid, EntityId>> _retiredAvatars;
        // The ConnectedClient entity of a connection that ended and replication has yet to drop, by GUID. Under
        // the world hold.
        std::unordered_map<MafiaNet::PeerGuid, flecs::entity_t> _closedClients;

        // Admitted before replication saw the connection; fw::Replication::Admissions admits them. Under the world hold.
        std::unordered_set<MafiaNet::PeerGuid> _awaitingAdmission;

        std::mutex _handlersMutex;
        struct Handler {
            StateChangeHandle handle;
            StateChangeFilter filter;
            fu2::function<void(const StateChange &) const> callback;
        };
        std::vector<Handler> _stateHandlers;
        StateChangeHandle _nextHandle = 1;

        fu2::function<void(MafiaNet::PeerGuid) const> _onClientDisconnect;
        fu2::function<void(EntityId, MafiaNet::PeerGuid, MafiaNet::PeerGuid) const> _onOwnerChanged;

        fu2::function<void()> _beforeSend;
        fu2::function<void()> _afterSend;

        double _lastPassMs = 0.0;
    };

    // Whether this peer has authority over the entity: the owning client (ecs::Controlled), or the
    // server for an entity no client owns.
    bool IsLocallyOwned(flecs::entity entity);
} // namespace Framework::Networking::Replication
