/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "replication_manager.h"

#include <logging/logger.h>

#include <chrono>
#include <utility>

namespace Framework::Networking::Replication {

    namespace {
        bool SamePoint(const MafiaNet::SpatialPoint &a, const MafiaNet::SpatialPoint &b) {
            return a.x == b.x && a.y == b.y;
        }

        bool SameScope(const MafiaNet::ecs::InterestScope &a, const MafiaNet::ecs::InterestScope &b) {
            return a.dimension == b.dimension && a.category == b.category && a.range == b.range && a.priority == b.priority;
        }
    } // namespace

    // Interest runs on the ground plane: X and Z of a Y-up world, X and Y of a Z-up one.
    MafiaNet::SpatialPoint ReplicationManager::PointOf(const glm::vec3 &position) const {
        return _groundPlaneXY ? MafiaNet::SpatialPoint {position.x, position.y} : MafiaNet::SpatialPoint {position.x, position.z};
    }

    bool IsLocallyOwned(flecs::entity entity) {
        if (entity.world().has<MafiaNet::ecs::Client>()) {
            return entity.has<MafiaNet::ecs::Controlled>();
        }
        return !entity.has<MafiaNet::ecs::OwnedBy>(flecs::Wildcard);
    }

    ReplicationManager::ReplicationManager() = default;

    ReplicationManager::~ReplicationManager() {
        // Connection and entity teardown while the world goes away is not a disconnect to report.
        _started = false;
        _onClientDisconnect = nullptr;
        _onOwnerChanged     = nullptr;
        ReleaseWorld();
    }

    void ReplicationManager::ReleaseWorld() {
        _world.reset();
        _flecs.reset();
    }

    void ReplicationManager::Init(MafiaNet::RakPeerInterface *peer, bool isServer) {
        _peer     = peer;
        _isServer = isServer;
        ReleaseWorld();
        _flecs    = std::make_unique<flecs::world>();
        _protocolRegistered = false;
        _flecs->import<FrameworkProtocol>();
        _flecs->set<StateChangeSink>({[this](const StateChange &change) {
            NotifyStateChanged(change);
        }});
        _world = std::make_unique<World>(*_flecs, isServer);

        // The Framework's packet loop polls the peer; replication takes its own packets as it does.
        _serverConfig.sharedPeer = true;
        _clientConfig.sharedPeer = true;
    }

    void ReplicationManager::RegisterProtocol(std::function<void(flecs::world &)> registrar) {
        if (_protocolRegistered) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("ReplicationManager: a protocol was registered after replication started; it is ignored");
            return;
        }
        _protocols.push_back(std::move(registrar));
    }

    void ReplicationManager::Start() {
        if (_started || _peer == nullptr) {
            return;
        }
        Detail::WorldHold hold(_world.get(), true);
        // Once per world: a client that reconnects starts again on the same, already frozen, protocol.
        if (!std::exchange(_protocolRegistered, true)) {
            EntityRegistry::Get().RegisterComponents(*_flecs);
            for (const auto &registrar : _protocols) {
                registrar(*_flecs);
            }
            if (_isServer) {
                RegisterServerSystems();
                // Update() calls the send itself, after the pipeline, so nothing of the phase runs: MafiaNet's
                // system is the only one it should have had.
                const flecs::entity sendPhase = _flecs->component<MafiaNet::ecs::SendPhase>();
                _flecs->query_builder().with(flecs::System).with(flecs::DependsOn, sendPhase).build().each([&](flecs::entity system) {
                    if (system.parent() != sendPhase.parent()) {
                        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("ReplicationManager: the system '{}' is in MafiaNet's SendPhase, which a server does not run: it will never be called. Put it in a phase before the send (flecs::OnStore or earlier)", system.path().c_str());
                    }
                });
                sendPhase.disable();
            }
        }

        if (_isServer) {
            _flecs->set(MafiaNet::ecs::Server {_peer, _serverConfig});
        }
        else {
            _flecs->set(MafiaNet::ecs::Client {_peer, _clientConfig});
        }
        _started = true;

        if (const MafiaNet::ecs::ProtocolError *error = _flecs->try_get<MafiaNet::ecs::ProtocolError>()) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->critical("ReplicationManager: the protocol cannot be built: {}", error->message);
        }
    }

    void ReplicationManager::Stop() {
        if (!_started) {
            // An admission made before Start is dropped all the same; before Init there is none.
            if (_world) {
                Detail::WorldHold hold(_world.get(), true);
                _awaitingAdmission.clear();
            }
            return;
        }
        Detail::WorldHold hold(_world.get(), true);
        _started = false;
        _awaitingAdmission.clear();
        _closedClients.clear();
        {
            std::lock_guard lock(_viewersMutex);
            _retiredAvatars.clear();
        }
        if (_isServer) {
            _flecs->remove<MafiaNet::ecs::Server>();
        }
        else {
            _flecs->remove<MafiaNet::ecs::Client>();
        }
    }

    void ReplicationManager::ReleasePeer() {
        Stop();
        _peer = nullptr;
    }

    void ReplicationManager::Update() {
        if (!_started) {
            return;
        }
        const auto begin = std::chrono::steady_clock::now();
        if (!_isServer) {
            Detail::WorldHold hold(_world.get(), true);
            _flecs->progress();
        }
        else {
            // What the pass put off waits until `after` has run: it is the game's, and runs as the rest of
            // the tick does.
            const bool around = _beforeSend && _afterSend;
            {
                // Undone after the world is let go, and when a codec or `after` throws too: what `before`
                // gave up is taken back, and this thread runs what it puts off again.
                struct Lend {
                    fu2::function<void()> *after = nullptr;
                    bool heldBack                = false;
                    ~Lend() {
                        if (after != nullptr) {
                            (*after)();
                        }
                        if (heldBack) {
                            World::HoldBackDeferred(false);
                        }
                    }
                } lend;
                lend.heldBack = around;
                World::HoldBackDeferred(around);
                Detail::WorldHold hold(_world.get(), true);
                _flecs->progress();
                if (!_categoriesApplied) {
                    ApplyCategoryLimits();
                }
                if (around) {
                    _beforeSend();
                    lend.after = &_afterSend;
                }
                MafiaNet::ecs::Send(*_flecs);
            }
            if (around) {
                World::Settle();
            }
        }
        _lastPassMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }

    void ReplicationManager::SetAroundSend(fu2::function<void()> before, fu2::function<void()> after) {
        _beforeSend = std::move(before);
        _afterSend  = std::move(after);
    }

    void ReplicationManager::ConfigureServer(const std::function<void(MafiaNet::ecs::ServerConfig &)> &edit) {
        Detail::WorldHold hold(_world.get(), true);
        edit(_serverConfig);
        _serverConfig.sharedPeer = true;
        if (_started && _isServer) {
            _flecs->set(MafiaNet::ecs::Server {_peer, _serverConfig});
        }
    }

    void ReplicationManager::ConfigureClient(const std::function<void(MafiaNet::ecs::ClientConfig &)> &edit) {
        Detail::WorldHold hold(_world.get(), true);
        edit(_clientConfig);
        _clientConfig.sharedPeer = true;
        if (_started && !_isServer) {
            _flecs->set(MafiaNet::ecs::Client {_peer, _clientConfig});
        }
    }

    MafiaNet::PeerGuid ReplicationManager::GetMyGUID() const {
        return _peer != nullptr ? MafiaNet::ToPeerGuid(_peer->GetMyGUID()) : MafiaNet::UNASSIGNED_PEER_GUID;
    }

    flecs::entity ReplicationManager::FindClient(MafiaNet::PeerGuid guid) {
        if (!_isServer || guid == MafiaNet::UNASSIGNED_PEER_GUID) {
            return flecs::entity();
        }
        const flecs::entity_t client = MafiaNet::ecs::FindClient(*_flecs, guid);
        if (client == 0) {
            return flecs::entity();
        }
        const auto closed = _closedClients.find(guid);
        if (closed != _closedClients.end() && closed->second == client) {
            return flecs::entity();
        }
        return flecs::entity(*_flecs, client);
    }

    void ReplicationManager::ConnectionClosed(MafiaNet::PeerGuid guid) {
        if (!_isServer || !_started || guid == MafiaNet::UNASSIGNED_PEER_GUID) {
            return;
        }
        Detail::WorldHold hold(_world.get(), true);
        // An entity id is never given twice, so this names the connection that ended and no later one.
        if (const flecs::entity_t client = MafiaNet::ecs::FindClient(*_flecs, guid)) {
            _closedClients[guid] = client;
        }
        EntityId avatar = 0;
        {
            std::lock_guard lock(_viewersMutex);
            const auto it = _viewers.find(guid);
            if (it == _viewers.end()) {
                return;
            }
            avatar = it->second;
            _viewers.erase(it);
            _retiredAvatars.emplace_back(guid, avatar);
        }
        if (const flecs::entity entity = _world->Find(avatar)) {
            entity.remove<Avatar>();
        }
    }

    bool ReplicationManager::HasConnection(MafiaNet::PeerGuid guid) {
        Detail::WorldHold hold(_world.get(), false);
        const flecs::entity client = FindClient(guid);
        return client && client.has<MafiaNet::ecs::AuthorizedClient>();
    }

    bool ReplicationManager::SetAdmitted(MafiaNet::PeerGuid guid, bool admitted) {
        if (!_isServer || guid == MafiaNet::UNASSIGNED_PEER_GUID) {
            return false;
        }
        Detail::WorldHold hold(_world.get(), true);
        const flecs::entity client = FindClient(guid);
        if (!admitted) {
            _awaitingAdmission.erase(guid);
            if (client) {
                client.remove<MafiaNet::ecs::Admitted>();
            }
            return true;
        }
        // A join is handled on the packet thread as soon as it arrives; the connection reaches the world
        // only in the next pass's receive phase, which may not have run yet.
        if (!client) {
            _awaitingAdmission.insert(guid);
            return true;
        }
        client.add<MafiaNet::ecs::Admitted>();
        return true;
    }

    MafiaNet::PeerGuid ReplicationManager::GuidOfClient(flecs::entity_t client) const {
        if (client == 0) {
            return MafiaNet::UNASSIGNED_PEER_GUID;
        }
        const MafiaNet::ecs::ConnectedClient *connected = flecs::entity(*_flecs, client).try_get<MafiaNet::ecs::ConnectedClient>();
        return connected != nullptr ? connected->guid : MafiaNet::UNASSIGNED_PEER_GUID;
    }

    // --- Authority ---

    bool ReplicationManager::SetOwner(EntityId id, MafiaNet::PeerGuid guid) {
        Detail::WorldHold hold(_world.get(), true);
        const flecs::entity entity = _world->Find(id);
        return entity && SetOwner(entity, guid);
    }

    bool ReplicationManager::SetOwner(flecs::entity entity, MafiaNet::PeerGuid guid) {
        if (!_isServer) {
            return false;
        }
        Detail::WorldHold hold(_world.get(), true);
        // (OwnedBy, client) at once, or ecs::OwnerGuid for a connection that has not reached the world
        // yet (a connect is handled on the packet thread, replication sees it at the next pass). The
        // Ownership observer mirrors the pair and reports the change.
        const auto closed = _closedClients.find(guid);
        if (closed != _closedClients.end() && closed->second == MafiaNet::ecs::FindClient(*_flecs, guid)) {
            // The GUID's entity is still that of the connection that ended: ownership waits for the next one,
            // as it does for a connection that has not reached the world.
            if (_peer->GetConnectionState(MafiaNet::ToGuid(guid)) != MafiaNet::IS_CONNECTED) {
                return false;
            }
            entity.set(MafiaNet::ecs::OwnerGuid {guid});
            return true;
        }
        return MafiaNet::ecs::SetOwner(*_flecs, entity, guid);
    }

    MafiaNet::PeerGuid ReplicationManager::GetOwner(EntityId id) {
        Detail::WorldHold hold(_world.get(), false);
        const flecs::entity entity = _world->Find(id);
        const Ownership *ownership = entity ? entity.try_get<Ownership>() : nullptr;
        return ownership != nullptr ? ownership->owner : MafiaNet::UNASSIGNED_PEER_GUID;
    }

    void ReplicationManager::ForceState(EntityId id) {
        Detail::WorldHold hold(_world.get(), true);
        if (const flecs::entity entity = _world->Find(id)) {
            ForceState(entity);
        }
    }

    void ReplicationManager::ForceState(flecs::entity entity) {
        if (_isServer && entity.has<MafiaNet::ecs::OwnedBy>(flecs::Wildcard)) {
            Detail::WorldHold hold(_world.get(), true);
            entity.add<MafiaNet::ecs::CorrectOwner>();
        }
    }

    void ReplicationManager::MirrorOwner(flecs::entity entity, MafiaNet::PeerGuid owner) {
        const Ownership *ownership = entity.try_get<Ownership>();
        if (ownership == nullptr || ownership->owner == owner) {
            return;
        }
        const MafiaNet::PeerGuid previous = ownership->owner;
        entity.set<Ownership>({owner});
        // Called from the ownership observer: the game hears of it once the world is let go of.
        if (_onOwnerChanged) {
            World::WhenNoneHeld([this, id = IdOf(entity), previous, owner] {
                if (_onOwnerChanged) {
                    _onOwnerChanged(id, previous, owner);
                }
            });
        }
    }

    // --- Avatars ---

    void ReplicationManager::SetViewer(MafiaNet::PeerGuid guid, EntityId id) {
        Detail::WorldHold hold(_world.get(), true);
        EntityId previous = 0;
        {
            std::lock_guard lock(_viewersMutex);
            const auto it = _viewers.find(guid);
            if (it != _viewers.end()) {
                previous = it->second;
            }
            _viewers[guid] = id;
        }
        if (previous != 0 && previous != id) {
            if (const flecs::entity old = _world->Find(previous)) {
                old.remove<Avatar>();
            }
        }
        if (const flecs::entity entity = _world->Find(id)) {
            const Avatar *avatar = entity.try_get<Avatar>();
            if (avatar != nullptr && avatar->player != guid) {
                // It was another player's avatar: that player has none now.
                std::lock_guard lock(_viewersMutex);
                const auto it = _viewers.find(avatar->player);
                if (it != _viewers.end() && it->second == id) {
                    _viewers.erase(it);
                }
            }
            entity.set<Avatar>({guid});
        }
    }

    EntityId ReplicationManager::GetViewerId(MafiaNet::PeerGuid guid) const {
        std::lock_guard lock(_viewersMutex);
        const auto it = _viewers.find(guid);
        return it != _viewers.end() ? it->second : 0;
    }

    std::vector<std::pair<MafiaNet::PeerGuid, EntityId>> ReplicationManager::GetViewerIds() const {
        std::lock_guard lock(_viewersMutex);
        return {_viewers.begin(), _viewers.end()};
    }

    void ReplicationManager::ClearViewer(MafiaNet::PeerGuid guid) {
        Detail::WorldHold hold(_world.get(), true);
        EntityId id = 0;
        {
            std::lock_guard lock(_viewersMutex);
            const auto it = _viewers.find(guid);
            if (it == _viewers.end()) {
                return;
            }
            id = it->second;
            _viewers.erase(it);
        }
        if (const flecs::entity entity = _world->Find(id)) {
            entity.remove<Avatar>();
        }
        if (const flecs::entity client = FindClient(guid)) {
            client.remove<MafiaNet::ecs::InterestObserver>();
        }
    }

    // --- Visibility ---

    void ReplicationManager::SetVirtualWorld(EntityId id, MafiaNet::VirtualWorldId virtualWorld) {
        Detail::WorldHold hold(_world.get(), true);
        if (const flecs::entity entity = _world->Find(id)) {
            Streaming &streaming = entity.ensure<Streaming>();
            streaming.dimension  = virtualWorld;
            entity.modified<Streaming>();
        }
    }

    void ReplicationManager::SetVisibleTo(EntityId id, MafiaNet::PeerGuid guid, bool visible) {
        Detail::WorldHold hold(_world.get(), true);
        const flecs::entity entity = _world->Find(id);
        const flecs::entity client = FindClient(guid);
        if (!entity || !client) {
            return;
        }
        if (visible) {
            entity.add<MafiaNet::ecs::VisibleTo>(client);
        }
        else {
            entity.remove<MafiaNet::ecs::VisibleTo>(client);
        }
    }

    void ReplicationManager::SetViewerFilter(EntityId id, const ViewerFilter &filter) {
        Detail::WorldHold hold(_world.get(), true);
        if (const flecs::entity entity = _world->Find(id)) {
            SetViewerFilter(entity, filter);
        }
    }

    void ReplicationManager::SetViewerFilter(flecs::entity entity, const ViewerFilter &filter) {
        if (!_isServer) {
            return;
        }
        Detail::WorldHold hold(_world.get(), true);
        const ViewerFilter *current = entity.try_get<ViewerFilter>();
        if (current != nullptr ? *current == filter : filter.Open()) {
            return;
        }
        // The Streaming system turns it into ecs::ViewerFilter before the next SendPhase.
        // An entity that has the component keeps it, open or not: a caller may hold a pointer to
        // another of its components, which adding or removing one would move.
        // (An open filter on an entity without one returned above.)
        entity.set<ViewerFilter>(filter);
    }

    void ReplicationManager::SetStreamTarget(EntityId id, MafiaNet::PeerGuid guid) {
        ViewerFilter filter;
        if (guid != MafiaNet::UNASSIGNED_PEER_GUID) {
            filter.only = std::vector<MafiaNet::PeerGuid> {guid};
        }
        SetViewerFilter(id, filter);
    }

    // --- Delegation ---

    void ReplicationManager::SetDelegation(EntityId id, std::optional<MafiaNet::DelegationPolicy> policy) {
        Detail::WorldHold hold(_world.get(), true);
        const flecs::entity entity = _world->Find(id);
        if (!entity) {
            return;
        }
        if (policy) {
            entity.set<MafiaNet::ecs::Delegated>({policy->Normalized()});
        }
        else {
            entity.remove<MafiaNet::ecs::Delegated>();
        }
    }

    // --- Interest ---

    void ReplicationManager::ConfigureGrid(float cellSize, float worldMin, float worldMax) {
        ConfigureServer([&](MafiaNet::ecs::ServerConfig &config) {
            config.interest.cellSize = cellSize;
            config.interest.minimum  = {worldMin, worldMin};
            config.interest.maximum  = {worldMax, worldMax};
        });
        _categoriesApplied = false;
    }

    uint16_t ReplicationManager::CategoryOf(uint32_t typeId) {
        const auto it = _categories.find(typeId);
        if (it != _categories.end()) {
            return it->second;
        }
        const uint16_t category = static_cast<uint16_t>(_categories.size() + 1);
        _categories.emplace(typeId, category);
        return category;
    }

    void ReplicationManager::SetInterestBudget(uint32_t typeId, uint32_t maxCount) {
        Detail::WorldHold hold(_world.get(), true);
        _categoryLimits[CategoryOf(typeId)] = maxCount;
        _categoriesApplied                  = false;
    }

    void ReplicationManager::SetInterestUsesEntityRange(uint32_t typeId, bool usesEntityRange) {
        Detail::WorldHold hold(_world.get(), true);
        _categoryUsesEntityRange[CategoryOf(typeId)] = usesEntityRange;
        _categoriesApplied                           = false;
    }

    void ReplicationManager::ApplyCategoryLimits() {
        // The grid exists once the server has started, at its first pass.
        MafiaNet::InterestGrid *grid = MafiaNet::ecs::GetInterestGrid(*_flecs);
        if (grid == nullptr) {
            return;
        }
        for (const auto &[category, limit] : _categoryLimits) {
            grid->SetCategoryLimit(category, limit);
        }
        for (const auto &[category, enabled] : _categoryUsesEntityRange) {
            grid->SetCategoryUsesEntityRange(category, enabled);
        }
        _categoriesApplied = true;
    }

    // --- Server systems: the Framework's components onto MafiaNet's ---

    void ReplicationManager::SyncViewerFilter(flecs::entity entity, const Streaming &streaming) {
        const ViewerFilter *rule                   = entity.try_get<ViewerFilter>();
        const MafiaNet::ecs::ViewerFilter *current = entity.try_get<MafiaNet::ecs::ViewerFilter>();
        if (streaming.visible && (rule == nullptr || rule->Open())) {
            if (current != nullptr) {
                entity.remove<MafiaNet::ecs::ViewerFilter>();
            }
            return;
        }
        MafiaNet::ecs::ViewerFilter wanted;
        if (!streaming.visible) {
            // Nobody but the owner, whom a viewer filter never hides from.
            wanted.only.emplace();
        }
        else {
            wanted.only   = rule->only;
            wanted.except = rule->except;
            if (rule->exceptFollowed != MafiaNet::UNASSIGNED_PEER_GUID) {
                wanted.except.push_back(rule->exceptFollowed);
            }
        }
        if (current == nullptr || current->only != wanted.only || current->except != wanted.except) {
            entity.set<MafiaNet::ecs::ViewerFilter>(std::move(wanted));
        }
    }

    void ReplicationManager::RegisterServerSystems() {
        flecs::world &world = *_flecs;

        // An avatar that is destroyed (or stops being one) is no longer its player's viewer, so
        // nothing answers to its id.
        world.observer<const Avatar>("fw::Replication::AvatarGone").event(flecs::OnRemove).each([this](flecs::entity entity, const Avatar &avatar) {
            const EntityId id = IdOf(entity);
            if (id == 0) {
                return;
            }
            std::lock_guard lock(_viewersMutex);
            const auto it = _viewers.find(avatar.player);
            if (it != _viewers.end() && it->second == id) {
                _viewers.erase(it);
            }
        });

        // Streaming and Transform onto the interest components, and the viewer filter and the
        // visibility switch onto ecs::ViewerFilter (the entity stays Replicated, keeping its id).
        // Before SendPhase, so the pass sends what this frame decided.
        world.system<const Transform, const Streaming, const EntityType>("fw::Replication::Streaming")
            .kind(flecs::OnStore)
            .each([this](flecs::entity entity, const Transform &transform, const Streaming &streaming, const EntityType &type) {
                SyncViewerFilter(entity, streaming);

                const MafiaNet::SpatialPoint point = PointOf(transform.position);
                const MafiaNet::ecs::Spatial *spatial        = entity.try_get<MafiaNet::ecs::Spatial>();
                if (spatial == nullptr || !SamePoint(spatial->position, point)) {
                    entity.set<MafiaNet::ecs::Spatial>({point});
                }

                MafiaNet::ecs::InterestScope scope;
                scope.dimension     = streaming.dimension;
                const auto category = _categories.find(type.id);
                if (category != _categories.end()) {
                    scope.category       = category->second;
                    const auto usesRange = _categoryUsesEntityRange.find(category->second);
                    if (usesRange != _categoryUsesEntityRange.end() && usesRange->second) {
                        scope.range = streaming.range;
                    }
                }
                const MafiaNet::ecs::InterestScope *current = entity.try_get<MafiaNet::ecs::InterestScope>();
                if (current == nullptr || !SameScope(*current, scope)) {
                    entity.set<MafiaNet::ecs::InterestScope>(scope);
                }

                if (streaming.alwaysVisible != entity.has<MafiaNet::ecs::AlwaysRelevant>()) {
                    if (streaming.alwaysVisible) {
                        entity.add<MafiaNet::ecs::AlwaysRelevant>();
                    }
                    else {
                        entity.remove<MafiaNet::ecs::AlwaysRelevant>();
                    }
                }

                const flecs::entity parent  = streaming.dependency != 0 ? _world->Find(streaming.dependency) : flecs::entity();
                const flecs::entity currentParent = entity.target<MafiaNet::ecs::RelevantWith>();
                if (parent.id() != currentParent.id()) {
                    if (parent) {
                        entity.add<MafiaNet::ecs::RelevantWith>(parent);
                    }
                    else {
                        entity.remove<MafiaNet::ecs::RelevantWith>(flecs::Wildcard);
                    }
                }
            });

        // A player's interest follows its avatar.
        world.system<const Avatar, const Transform, const Streaming>("fw::Replication::Observers")
            .kind(flecs::OnStore)
            .each([this](flecs::entity entity, const Avatar &avatar, const Transform &transform, const Streaming &streaming) {
                const flecs::entity found = FindClient(avatar.player);
                if (!found) {
                    return;
                }
                // Written through the system's stage, as everything a system changes must be.
                const flecs::entity client(entity.world(), found.id());
                MafiaNet::ecs::InterestObserver observer;
                if (const MafiaNet::ecs::InterestObserver *current = client.try_get<MafiaNet::ecs::InterestObserver>()) {
                    observer = *current;
                }
                const MafiaNet::SpatialPoint point = PointOf(transform.position);
                const float leave                  = streaming.range * (1.0f + _streamOutMargin);
                if (client.has<MafiaNet::ecs::InterestObserver>() && SamePoint(observer.position, point) && observer.enterRadius == streaming.range && observer.leaveRadius == leave && observer.dimension == streaming.dimension) {
                    return;
                }
                observer.position    = point;
                observer.enterRadius = streaming.range;
                observer.leaveRadius = leave;
                observer.dimension   = streaming.dimension;
                client.set<MafiaNet::ecs::InterestObserver>(observer);
            });

        // A connection admitted before it reached the world, admitted now that it has. Before SendPhase,
        // so the pass that sees it starts replicating to it.
        world.system<const MafiaNet::ecs::ConnectedClient>("fw::Replication::Admissions")
            .kind(flecs::OnStore)
            .without<MafiaNet::ecs::Admitted>()
            .each([this](flecs::entity entity, const MafiaNet::ecs::ConnectedClient &connected) {
                if (_awaitingAdmission.erase(connected.guid) != 0) {
                    entity.add<MafiaNet::ecs::Admitted>();
                }
            });

        // Ownership mirrors (OwnedBy, client), which SetOwner, delegation and disconnects change.
        const flecs::entity_t ownedBy = world.component<MafiaNet::ecs::OwnedBy>().id();
        world.observer("fw::Replication::Ownership")
            .with<MafiaNet::ecs::OwnedBy>(flecs::Wildcard)
            .event(flecs::OnAdd)
            .event(flecs::OnRemove)
            .each([this, ownedBy](flecs::iter &it, size_t row) {
                const flecs::entity entity = it.entity(row);
                if (it.event() == flecs::OnAdd) {
                    MirrorOwner(entity, GuidOfClient(entity.target<MafiaNet::ecs::OwnedBy>().id()));
                    return;
                }
                // OwnedBy is exclusive: a pair replaced by another is reported by the OnAdd that
                // follows, and an entity being destroyed (no next table) has no owner to mirror.
                ecs_table_t *next = it.c_ptr()->other_table;
                if (next == nullptr || ecs_search(it.world().c_ptr(), next, ecs_pair(ownedBy, EcsWildcard), nullptr) != -1) {
                    return;
                }
                MirrorOwner(entity, MafiaNet::UNASSIGNED_PEER_GUID);
            });

        // A connection closed: tell the game, then take its avatar down.
        // Once the world is let go of: the game's handler may change anything, and destroying the
        // avatar must not happen while flecs holds the tables locked for this observer.
        world.observer<const MafiaNet::ecs::ConnectedClient>("fw::Replication::ClientClosed").event(flecs::OnRemove).each([this](flecs::entity client, const MafiaNet::ecs::ConnectedClient &connected) {
            const auto closed = _closedClients.find(connected.guid);
            if (closed != _closedClients.end() && closed->second == client.id()) {
                _closedClients.erase(closed);
            }
            if (!_started) {
                return;
            }
            World::WhenNoneHeld([this, guid = connected.guid] {
                if (!_started || !_world) {
                    return;
                }
                if (_onClientDisconnect) {
                    _onClientDisconnect(guid);
                }
                // The avatars of the GUID's connections that ended, not its viewer: by now that may be the
                // avatar of a connection that joined since.
                Detail::WorldHold hold(_world.get(), true);
                std::vector<EntityId> avatars;
                {
                    std::lock_guard lock(_viewersMutex);
                    std::erase_if(_retiredAvatars, [&](const std::pair<MafiaNet::PeerGuid, EntityId> &retired) {
                        if (retired.first != guid) {
                            return false;
                        }
                        avatars.push_back(retired.second);
                        return true;
                    });
                }
                for (const EntityId avatar : avatars) {
                    if (const flecs::entity entity = _world->Find(avatar)) {
                        entity.destruct();
                    }
                }
            });
        });
    }

    // --- State bags ---

    StateChangeHandle ReplicationManager::AddStateChangeHandler(const StateChangeFilter &filter, fu2::function<void(const StateChange &) const> callback) {
        if (!callback) {
            return kInvalidStateChangeHandle;
        }
        std::lock_guard lock(_handlersMutex);
        const StateChangeHandle handle = _nextHandle++;
        _stateHandlers.push_back(Handler {handle, filter, std::move(callback)});
        return handle;
    }

    void ReplicationManager::RemoveStateChangeHandler(StateChangeHandle handle) {
        std::lock_guard lock(_handlersMutex);
        std::erase_if(_stateHandlers, [handle](const Handler &handler) {
            return handler.handle == handle;
        });
    }

    void ReplicationManager::NotifyStateChanged(const StateChange &change) {
        std::vector<fu2::function<void(const StateChange &) const>> matching;
        {
            std::lock_guard lock(_handlersMutex);
            for (const Handler &handler : _stateHandlers) {
                if ((handler.filter.entity == 0 || handler.filter.entity == change.entity) && (handler.filter.key.empty() || handler.filter.key == change.key)) {
                    matching.push_back(handler.callback);
                }
            }
        }
        // Handlers are added at startup and removed with their resource; one removed from inside a
        // callback is still called for this change.
        for (const auto &callback : matching) {
            callback(change);
        }
    }
} // namespace Framework::Networking::Replication
