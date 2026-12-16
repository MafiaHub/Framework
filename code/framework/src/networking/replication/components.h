/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <mafianet/ecs.h>
#include <mafianet/types.h>

#include <flecs.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace Framework::Networking::Replication {
    // The replicated state is the flecs::world a ReplicationManager owns. A replicated entity is a
    // flecs entity with these components; a game adds its own with the MafiaNet traits
    // (ecs::Replicate, ecs::Interpolate, ...) from the components callback of its entity types
    // (EntityRegistry) or from ReplicationManager::RegisterProtocol. Every component below travels
    // through a hand-written ecs::Codec, so none needs Flecs reflection.
    //
    // The wire name of a component is its C++ name: keep them in this named namespace.

    // The id of a replicated entity: the server's flecs entity id, sent once with the spawn so both
    // peers name an entity by the same number (RPC payloads, state changes, attachments). 0 is none.
    using EntityId = uint64_t;

    struct ServerId {
        EntityId value = 0;
    };

    // The registered type of the entity (EntityRegistry, CRC32 of the type's kTypeName). Sent once.
    struct EntityType {
        uint32_t id = 0;
    };

    // The common pose. Written by the entity's owner (the server for unowned entities) and
    // interpolated on the other clients: read Interpolated<Transform> there for what to draw.
    struct Transform {
        glm::vec3 position = glm::vec3(0.0f);
        glm::vec3 velocity = glm::vec3(0.0f);
        glm::quat rotation = glm::identity<glm::quat>();
    };
    template <typename T>
    using Interpolated = MafiaNet::ecs::Interpolated<T>;

    // Who owns the entity, as every peer sees it. The server keeps it in step with
    // (ecs::OwnedBy, client); on the owning client the entity also has ecs::Controlled.
    struct Ownership {
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
    };

    // The entity is the avatar of a player: the entity the server centres that player's interest on
    // and the one proximity voice keys the player's position on.
    struct Avatar {
        MafiaNet::PeerGuid player = MafiaNet::UNASSIGNED_PEER_GUID;
    };

    // Server only: what interest management reads of the entity besides its Transform.
    // Mirrored into ecs::Spatial / ecs::InterestScope / ecs::AlwaysRelevant every pass.
    struct Streaming {
        float range                        = 100.0f; // a viewer's reach, and the entity's own streaming range
        MafiaNet::VirtualWorldId dimension = MafiaNet::VIRTUAL_WORLD_DEFAULT;
        bool alwaysVisible                 = false;
        // Hidden from every client but its owner, without leaving the world.
        bool visible = true;
        // Another entity this one makes no sense without (a seated ped needs its car): seen wherever it
        // is seen. 0 is none.
        EntityId dependency = 0;
    };

    // Server only: which connections may be sent the entity (range and visibility still apply). Every
    // connected client it does not admit gets (ecs::HiddenFrom, client) each pass, those that join
    // later included. Set it with ReplicationManager::SetViewerFilter, which lifts every HiddenFrom pair
    // of the entity when the filter changes; an open filter admits everyone. An entity type that
    // edits it while holding pointers to its other components adds it in Init, so that setting it
    // never moves the entity to another table.
    struct ViewerFilter {
        // Set: just these, and empty means nobody.
        std::optional<std::vector<MafiaNet::PeerGuid>> only;
        std::vector<MafiaNet::PeerGuid> except;
        // The player the entity follows (a label attached to an avatar), kept apart from except.
        MafiaNet::PeerGuid exceptFollowed = MafiaNet::UNASSIGNED_PEER_GUID;

        bool Admits(MafiaNet::PeerGuid guid) const {
            const auto in = [guid](const std::vector<MafiaNet::PeerGuid> &list) {
                return std::find(list.begin(), list.end(), guid) != list.end();
            };
            return (!only || in(*only)) && !in(except) && exceptFollowed != guid;
        }
        bool Open() const {
            return !only && except.empty() && exceptFollowed == MafiaNet::UNASSIGNED_PEER_GUID;
        }
        bool operator==(const ViewerFilter &) const = default;
    };

    // Interpolation between two Transforms, for ecs::Interpolate.
    Transform LerpTransform(const Transform &from, const Transform &to, float fraction);

    // The Framework's protocol: the components above (and the state bag's, nametag's and text
    // label's) with their traits. Both peers import it; ReplicationManager does so on Init.
    struct FrameworkProtocol {
        explicit FrameworkProtocol(flecs::world &world);
    };
} // namespace Framework::Networking::Replication
