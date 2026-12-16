/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "replication_manager.h"

#include <logging/logger.h>

#include <algorithm>
#include <chrono>
#include <utility>

namespace Framework::Networking::Replication {
    namespace ecs = MafiaNet::ecs;

    namespace {
        bool SamePoint(const MafiaNet::SpatialPoint &a, const MafiaNet::SpatialPoint &b) {
            return a.x == b.x && a.y == b.y;
        }

        bool SameScope(const ecs::InterestScope &a, const ecs::InterestScope &b) {
            return a.dimension == b.dimension && a.category == b.category && a.range == b.range && a.priority == b.priority;
        }
    } // namespace

    bool IsLocallyOwned(flecs::entity entity) {
        if (entity.world().has<ecs::Client>()) {
            return entity.has<ecs::Controlled>();
        }
        return !entity.has<ecs::OwnedBy>(flecs::Wildcard);
    }

    ReplicationManager::ReplicationManager() = default;

    ReplicationManager::~ReplicationManager() {
        // Connection and entity teardown while the world goes away is not a disconnect to report.
        _started = false;
        _onClientDisconnect = nullptr;
        _onOwnerChanged     = nullptr;
        _world.reset();
        _flecs.reset();
    }

    void ReplicationManager::Init(MafiaNet::RakPeerInterface *peer, bool isServer) {
        _peer     = peer;
        _isServer = isServer;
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
        if (_started) {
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
            }
        }

        if (_isServer) {
            _flecs->set(ecs::Server {_peer, _serverConfig});
        }
        else {
            _flecs->set(ecs::Client {_peer, _clientConfig});
        }
        _started = true;

        if (const ecs::ProtocolError *error = _flecs->try_get<ecs::ProtocolError>()) {
            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->critical("ReplicationManager: the protocol cannot be built: {}", error->message);
        }
    }

    void ReplicationManager::Stop() {
        if (!_started) {
            return;
        }
        Detail::WorldHold hold(_world.get(), true);
        _started = false;
        if (_isServer) {
            _flecs->remove<ecs::Server>();
        }
        else {
            _flecs->remove<ecs::Client>();
        }
    }

    void ReplicationManager::Update() {
        if (!_started) {
            return;
        }
        const auto begin = std::chrono::steady_clock::now();
        {
            Detail::WorldHold hold(_world.get(), true);
            _flecs->progress();
            if (_isServer && !_categoriesApplied) {
                ApplyCategoryLimits();
            }
        }
        _lastPassMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }

    void ReplicationManager::ConfigureServer(const std::function<void(ecs::ServerConfig &)> &edit) {
        Detail::WorldHold hold(_world.get(), true);
        edit(_serverConfig);
        _serverConfig.sharedPeer = true;
        if (_started && _isServer) {
            _flecs->set(ecs::Server {_peer, _serverConfig});
        }
    }

    void ReplicationManager::ConfigureClient(const std::function<void(ecs::ClientConfig &)> &edit) {
        Detail::WorldHold hold(_world.get(), true);
        edit(_clientConfig);
        _clientConfig.sharedPeer = true;
        if (_started && !_isServer) {
            _flecs->set(ecs::Client {_peer, _clientConfig});
        }
    }

    MafiaNet::PeerGuid ReplicationManager::GetMyGUID() const {
        return _peer != nullptr ? MafiaNet::ToPeerGuid(_peer->GetMyGUID()) : MafiaNet::UNASSIGNED_PEER_GUID;
    }

    flecs::entity ReplicationManager::FindClient(MafiaNet::PeerGuid guid) {
        if (!_isServer || guid == MafiaNet::UNASSIGNED_PEER_GUID) {
            return flecs::entity();
        }
        const flecs::entity_t client = ecs::FindClient(*_flecs, guid);
        return client != 0 ? flecs::entity(*_flecs, client) : flecs::entity();
    }

    bool ReplicationManager::HasConnection(MafiaNet::PeerGuid guid) {
        Detail::WorldHold hold(_world.get(), false);
        const flecs::entity client = FindClient(guid);
        return client && client.has<ecs::AuthorizedClient>();
    }

    MafiaNet::PeerGuid ReplicationManager::GuidOfClient(flecs::entity_t client) const {
        if (client == 0) {
            return MafiaNet::UNASSIGNED_PEER_GUID;
        }
        const ecs::ConnectedClient *connected = flecs::entity(*_flecs, client).try_get<ecs::ConnectedClient>();
        return connected != nullptr ? connected->guid : MafiaNet::UNASSIGNED_PEER_GUID;
    }

    MafiaNet::SpatialPoint ReplicationManager::PointOf(const glm::vec3 &position) const {
        return _groundXY ? MafiaNet::SpatialPoint {position.x, position.y} : MafiaNet::SpatialPoint {position.x, position.z};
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
        if (guid == MafiaNet::UNASSIGNED_PEER_GUID) {
            entity.remove<ecs::OwnedBy>(flecs::Wildcard);
        }
        else {
            const flecs::entity client = FindClient(guid);
            if (!client) {
                // Connected at the transport but not yet in the world: applied when it arrives.
                const ServerId *id = entity.try_get<ServerId>();
                if (id == nullptr || _peer == nullptr || _peer->GetConnectionState(MafiaNet::ToGuid(guid)) != MafiaNet::IS_CONNECTED) {
                    return false;
                }
                _pendingOwners[guid].push_back(id->value);
                return true;
            }
            entity.add<ecs::OwnedBy>(client);
        }

        const Ownership *ownership            = entity.try_get<Ownership>();
        const MafiaNet::PeerGuid previous = ownership != nullptr ? ownership->owner : MafiaNet::UNASSIGNED_PEER_GUID;
        if (previous != guid) {
            entity.set<Ownership>({guid});
            const ServerId *id = entity.try_get<ServerId>();
            NotifyOwnerChanged(id != nullptr ? id->value : 0, previous, guid);
        }
        return true;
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
        if (_isServer && entity.has<ecs::OwnedBy>(flecs::Wildcard)) {
            Detail::WorldHold hold(_world.get(), true);
            entity.add<ecs::CorrectOwner>();
        }
    }

    void ReplicationManager::NotifyOwnerChanged(EntityId id, MafiaNet::PeerGuid previous, MafiaNet::PeerGuid current) {
        if (_onOwnerChanged) {
            _onOwnerChanged(id, previous, current);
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
            client.remove<ecs::InterestObserver>();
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

    void ReplicationManager::SetHiddenFrom(EntityId id, MafiaNet::PeerGuid guid, bool hidden) {
        Detail::WorldHold hold(_world.get(), true);
        const flecs::entity entity = _world->Find(id);
        const flecs::entity client = FindClient(guid);
        if (!entity || !client) {
            return;
        }
        if (hidden) {
            entity.add<ecs::HiddenFrom>(client);
        }
        else {
            entity.remove<ecs::HiddenFrom>(client);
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
            entity.add<ecs::VisibleTo>(client);
        }
        else {
            entity.remove<ecs::VisibleTo>(client);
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
        // The system below re-adds the pairs the filter still calls for at the next pass.
        entity.remove<ecs::HiddenFrom>(flecs::Wildcard);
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

    std::vector<MafiaNet::PeerGuid> ReplicationManager::StreamingPeers(EntityId id) {
        std::vector<MafiaNet::PeerGuid> peers;
        if (!_isServer) {
            return peers;
        }
        Detail::WorldHold hold(_world.get(), false);
        const flecs::entity entity = _world->Find(id);
        if (!entity || !entity.has<ecs::Replicated>()) {
            return peers;
        }
        const flecs::entity_t owner      = entity.target<ecs::OwnedBy>().id();
        const ecs::Spatial *spatial      = entity.try_get<ecs::Spatial>();
        const ecs::InterestScope *scope  = entity.try_get<ecs::InterestScope>();
        const bool always                = entity.has<ecs::AlwaysRelevant>();
        const bool interest              = _serverConfig.interest.cellSize > 0.0f;
        const MafiaNet::VirtualWorldId dim = scope != nullptr ? scope->dimension : MafiaNet::VIRTUAL_WORLD_DEFAULT;

        _flecs->each([&](flecs::entity client, const ecs::ConnectedClient &connected) {
            if (!client.has<ecs::AuthorizedClient>()) {
                return;
            }
            bool sees = client.id() == owner || entity.has<ecs::VisibleTo>(client);
            if (!sees && !entity.has<ecs::HiddenFrom>(client)) {
                if (spatial == nullptr || !interest) {
                    sees = _serverConfig.visibility == ecs::VisibilityPolicy::All;
                }
                else if (const ecs::InterestObserver *observer = client.try_get<ecs::InterestObserver>()) {
                    if (observer->dimension == dim) {
                        const float reach = std::max(scope != nullptr ? scope->range : 0.0f, observer->leaveRadius);
                        const float dx    = spatial->position.x - observer->position.x;
                        const float dy    = spatial->position.y - observer->position.y;
                        sees              = always || dx * dx + dy * dy <= reach * reach;
                    }
                }
            }
            if (sees) {
                peers.push_back(connected.guid);
            }
        });
        return peers;
    }

    // --- Delegation ---

    void ReplicationManager::SetDelegation(EntityId id, std::optional<MafiaNet::DelegationPolicy> policy) {
        Detail::WorldHold hold(_world.get(), true);
        const flecs::entity entity = _world->Find(id);
        if (!entity) {
            return;
        }
        if (policy) {
            entity.set<ecs::Delegated>({policy->Normalized()});
        }
        else {
            entity.remove<ecs::Delegated>();
        }
    }

    void ReplicationManager::SetSimulationCapacity(MafiaNet::PeerGuid guid, uint32_t maxWeight) {
        Detail::WorldHold hold(_world.get(), true);
        if (const flecs::entity client = FindClient(guid)) {
            client.set<ecs::SimulationCapacity>({maxWeight});
        }
    }

    // --- Interest ---

    void ReplicationManager::ConfigureGrid(float cellSize, float worldMin, float worldMax) {
        ConfigureServer([&](ecs::ServerConfig &config) {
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
        MafiaNet::InterestGrid *grid = ecs::GetInterestGrid(*_flecs);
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

    void ReplicationManager::SetRateBands(std::vector<ecs::RateBand> bands) {
        std::sort(bands.begin(), bands.end(), [](const ecs::RateBand &a, const ecs::RateBand &b) {
            return a.distance < b.distance;
        });
        ConfigureServer([&](ecs::ServerConfig &config) {
            config.rateBands = std::move(bands);
        });
    }

    // --- Server systems: the Framework's components onto MafiaNet's ---

    void ReplicationManager::RegisterServerSystems() {
        flecs::world &world = *_flecs;

        // An avatar that is destroyed stops being its player's viewer, so nothing answers to its id.
        world.observer<const ServerId>("fw::Replication::ViewerGone").event(flecs::OnRemove).each([this](flecs::entity, const ServerId &id) {
            std::lock_guard lock(_viewersMutex);
            for (auto it = _viewers.begin(); it != _viewers.end();) {
                it = it->second == id.value ? _viewers.erase(it) : std::next(it);
            }
        });

        // Owners named before their connection reached the world.
        world.observer<const ecs::ConnectedClient>("fw::Replication::PendingOwners").event(flecs::OnSet).each([this](flecs::entity, const ecs::ConnectedClient &connected) {
            const auto it = _pendingOwners.find(connected.guid);
            if (it == _pendingOwners.end()) {
                return;
            }
            const std::vector<EntityId> ids = std::move(it->second);
            _pendingOwners.erase(it);
            for (const EntityId id : ids) {
                if (const flecs::entity entity = _world->Find(id)) {
                    SetOwner(entity, connected.guid);
                }
            }
        });

        // Streaming and Transform onto the interest components, and the visibility switch onto
        // Replicated. Before SendPhase, so the pass sends what this frame decided.
        world.system<const ServerId, const Transform, const Streaming, const EntityType>("fw::Replication::Streaming")
            .kind(flecs::OnStore)
            .each([this](flecs::entity entity, const ServerId &, const Transform &transform, const Streaming &streaming, const EntityType &type) {
                const bool replicated = entity.has<ecs::Replicated>();
                if (streaming.visible != replicated) {
                    if (streaming.visible) {
                        entity.add<ecs::Replicated>();
                    }
                    else {
                        entity.remove<ecs::Replicated>();
                    }
                }

                const MafiaNet::SpatialPoint point = PointOf(transform.position);
                const ecs::Spatial *spatial        = entity.try_get<ecs::Spatial>();
                if (spatial == nullptr || !SamePoint(spatial->position, point)) {
                    entity.set<ecs::Spatial>({point});
                }

                ecs::InterestScope scope;
                scope.dimension     = streaming.dimension;
                const auto category = _categories.find(type.id);
                if (category != _categories.end()) {
                    scope.category       = category->second;
                    const auto usesRange = _categoryUsesEntityRange.find(category->second);
                    if (usesRange != _categoryUsesEntityRange.end() && usesRange->second) {
                        scope.range = streaming.range;
                    }
                }
                const ecs::InterestScope *current = entity.try_get<ecs::InterestScope>();
                if (current == nullptr || !SameScope(*current, scope)) {
                    entity.set<ecs::InterestScope>(scope);
                }

                if (streaming.alwaysVisible != entity.has<ecs::AlwaysRelevant>()) {
                    if (streaming.alwaysVisible) {
                        entity.add<ecs::AlwaysRelevant>();
                    }
                    else {
                        entity.remove<ecs::AlwaysRelevant>();
                    }
                }

                const flecs::entity parent  = streaming.dependency != 0 ? _world->Find(streaming.dependency) : flecs::entity();
                const flecs::entity currentParent = entity.target<ecs::RelevantWith>();
                if (parent.id() != currentParent.id()) {
                    if (parent) {
                        entity.add<ecs::RelevantWith>(parent);
                    }
                    else {
                        entity.remove<ecs::RelevantWith>(flecs::Wildcard);
                    }
                }
            });

        // A viewer filter hides the entity from every connection it does not admit, those that joined
        // since included.
        world.system<const ViewerFilter>("fw::Replication::ViewerFilter")
            .kind(flecs::OnStore)
            .each([](flecs::entity entity, const ViewerFilter &filter) {
                if (filter.Open()) {
                    return;
                }
                entity.world().each([&](flecs::entity client, const ecs::ConnectedClient &connected) {
                    const bool hide = !filter.Admits(connected.guid);
                    if (hide != entity.has<ecs::HiddenFrom>(client)) {
                        if (hide) {
                            entity.add<ecs::HiddenFrom>(client);
                        }
                        else {
                            entity.remove<ecs::HiddenFrom>(client);
                        }
                    }
                });
            });

        // A player's interest follows its avatar.
        world.system<const Avatar, const Transform, const Streaming>("fw::Replication::Observers")
            .kind(flecs::OnStore)
            .each([this](flecs::entity, const Avatar &avatar, const Transform &transform, const Streaming &streaming) {
                const flecs::entity client = FindClient(avatar.player);
                if (!client) {
                    return;
                }
                ecs::InterestObserver observer;
                if (const ecs::InterestObserver *current = client.try_get<ecs::InterestObserver>()) {
                    observer = *current;
                }
                const MafiaNet::SpatialPoint point = PointOf(transform.position);
                const float leave                  = streaming.range * (1.0f + _streamOutMargin);
                if (client.has<ecs::InterestObserver>() && SamePoint(observer.position, point) && observer.enterRadius == streaming.range && observer.leaveRadius == leave && observer.dimension == streaming.dimension) {
                    return;
                }
                observer.position    = point;
                observer.enterRadius = streaming.range;
                observer.leaveRadius = leave;
                observer.dimension   = streaming.dimension;
                client.set<ecs::InterestObserver>(observer);
            });

        // Ownership mirrors (OwnedBy, client), which delegation and disconnects change too.
        world.system<const ServerId, Ownership>("fw::Replication::Ownership")
            .kind(flecs::OnStore)
            .each([this](flecs::entity entity, const ServerId &id, Ownership &ownership) {
                const MafiaNet::PeerGuid owner = GuidOfClient(entity.target<ecs::OwnedBy>().id());
                if (owner == ownership.owner) {
                    return;
                }
                const MafiaNet::PeerGuid previous = ownership.owner;
                ownership.owner                   = owner;
                entity.modified<Ownership>();
                NotifyOwnerChanged(id.value, previous, owner);
            });

        // A connection closed: tell the game, then take its avatar down.
        world.observer<const ecs::ConnectedClient>("fw::Replication::ClientClosed").event(flecs::OnRemove).each([this](flecs::entity, const ecs::ConnectedClient &connected) {
            if (!_started) {
                return;
            }
            _pendingOwners.erase(connected.guid);
            if (_onClientDisconnect) {
                _onClientDisconnect(connected.guid);
            }
            EntityId avatar = 0;
            {
                std::lock_guard lock(_viewersMutex);
                const auto it = _viewers.find(connected.guid);
                if (it != _viewers.end()) {
                    avatar = it->second;
                    _viewers.erase(it);
                }
            }
            if (const flecs::entity entity = _world->Find(avatar)) {
                entity.destruct();
            }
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
