/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "core_modules.h"
#include "networking/replication/components.h"
#include "networking/replication/entities/text_label_entity.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "scripting/builtins/entity.h"
#include "scripting/builtins/text_label.h"

#include <algorithm>
#include <string>

// A server replication manager on an unstarted peer, published to the scripting builtins.
class TextLabelWorld {
  public:
    TestWorld::Server server;

    TextLabelWorld() {
        Framework::Networking::Replication::EntityRegistry::Get().Register<Framework::Networking::Replication::Entities::TextLabelEntity>();
        Framework::CoreModules::SetReplication(Manager());
    }

    ~TextLabelWorld() {
        Framework::CoreModules::SetReplication(nullptr);
    }

    Framework::Networking::Replication::ReplicationManager *Manager() {
        return server.manager;
    }

    uint64_t MakeTarget() {
        return server.Make();
    }
    uint64_t MakeLabel() {
        return server.Make<Framework::Networking::Replication::Entities::TextLabelEntity>();
    }

    // Read without a handle: these tests run on one thread, between steps.
    flecs::entity Entity(uint64_t id) {
        return server.Entity(id);
    }
    const Framework::Networking::Replication::Entities::TextLabelEntity &Label(uint64_t id) {
        return *Entity(id).try_get<Framework::Networking::Replication::Entities::TextLabelEntity>();
    }
    const Framework::Networking::Replication::ViewerFilter &Viewers(uint64_t id) {
        return *Entity(id).try_get<Framework::Networking::Replication::ViewerFilter>();
    }
    glm::vec3 Position(uint64_t id) {
        return Entity(id).try_get<Framework::Networking::Replication::Transform>()->position;
    }
    uint32_t Dimension(uint64_t id) {
        return Entity(id).try_get<Framework::Networking::Replication::Streaming>()->dimension;
    }
    void Move(uint64_t id, const glm::vec3 &position) {
        auto entity = server.world.Write(id);
        entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
            transform.position = position;
        });
    }
    void SetOwnPosition(uint64_t id, const glm::vec3 &position) {
        auto entity = server.world.Write(id);
        entity.Modify<Framework::Networking::Replication::Entities::TextLabelEntity>([&](Framework::Networking::Replication::Entities::TextLabelEntity &label) {
            label.position = position;
        });
        entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
            transform.position = position;
        });
    }
};

MODULE(text_label, {
    const auto contains = [](const std::vector<MafiaNet::PeerGuid> &list, MafiaNet::PeerGuid guid) {
        return std::find(list.begin(), list.end(), guid) != list.end();
    };

    IT("a preset sets the parts DrawWorldText draws for it and turns the rest off", {
        Framework::Networking::Replication::Entities::TextLabelEntity label;
        label.backgroundColor = 0xFF00FF00;
        label.shadowBlur      = 5.0f;

        ApplyTextLabelStylePreset(label, Framework::Networking::Replication::Entities::TextLabelStyle::Outline);
        EQUALS((label.style == Framework::Networking::Replication::Entities::TextLabelStyle::Outline), true);
        EQUALS((label.outlineWidth == 1.0f), true);
        UEQUALS(label.outlineColor, 0xFF000000u);
        UEQUALS(label.shadowColor, 0u);
        UEQUALS(label.backgroundColor, 0u);
        EQUALS((label.shadowBlur == 0.0f), true);

        ApplyTextLabelStylePreset(label, Framework::Networking::Replication::Entities::TextLabelStyle::Box);
        UEQUALS(label.backgroundColor, 0x99000000u);
        EQUALS((label.backgroundPadding == 4.0f && label.backgroundRadius == 4.0f), true);
        EQUALS((label.outlineWidth == 0.0f), true);

        ApplyTextLabelStylePreset(label, Framework::Networking::Replication::Entities::TextLabelStyle::Shadow);
        UEQUALS(label.shadowColor, 0xFF000000u);
        EQUALS((label.shadowOffsetX == 1.0f && label.shadowOffsetY == 1.0f), true);
        UEQUALS(label.backgroundColor, 0u);

        ApplyTextLabelStylePreset(label, Framework::Networking::Replication::Entities::TextLabelStyle::None);
        EQUALS((NearestTextLabelStylePreset(label) == Framework::Networking::Replication::Entities::TextLabelStyle::None), true);
    });

    IT("the nearest preset prefers a plate, then an outline, then a shadow", {
        Framework::Networking::Replication::Entities::TextLabelEntity label;
        ApplyTextLabelStylePreset(label, Framework::Networking::Replication::Entities::TextLabelStyle::None);
        label.shadowColor = 0x80000000;
        EQUALS((NearestTextLabelStylePreset(label) == Framework::Networking::Replication::Entities::TextLabelStyle::Shadow), true);
        label.outlineWidth = 2.0f;
        EQUALS((NearestTextLabelStylePreset(label) == Framework::Networking::Replication::Entities::TextLabelStyle::Outline), true);
        label.outlineColor = 0x00000000; // invisible outline
        EQUALS((NearestTextLabelStylePreset(label) == Framework::Networking::Replication::Entities::TextLabelStyle::Shadow), true);
        label.backgroundColor = 0x40FFFFFF;
        EQUALS((NearestTextLabelStylePreset(label) == Framework::Networking::Replication::Entities::TextLabelStyle::Box), true);
    });

    IT("a new label's look matches its default Shadow preset", {
        Framework::Networking::Replication::Entities::TextLabelEntity label;
        EQUALS((label.style == Framework::Networking::Replication::Entities::TextLabelStyle::Shadow), true);
        EQUALS((NearestTextLabelStylePreset(label) == Framework::Networking::Replication::Entities::TextLabelStyle::Shadow), true);
    });

    IT("a new label carries the label component and an open viewer filter from the start", {
        TextLabelWorld world;
        const uint64_t label = world.MakeLabel();
        EQUALS(world.Entity(label).has<Framework::Networking::Replication::Entities::TextLabelEntity>(), true);
        EQUALS(world.Entity(label).has<Framework::Networking::Replication::ViewerFilter>(), true);
        EQUALS(world.Viewers(label).Open(), true);
        EQUALS(world.Label(label) == Framework::Networking::Replication::Entities::TextLabelEntity {}, true);
    });

    IT("the draw distance is the label's streaming range", {
        TextLabelWorld world;
        const uint64_t label = world.MakeLabel();
        Framework::Scripting::Builtins::TextLabel handle(label);
        handle.SetDrawDistance(250.0f);
        EQUALS(world.Label(label).drawDistance, 250.0f);
        EQUALS(world.Entity(label).try_get<Framework::Networking::Replication::Streaming>()->range, 250.0f);
        handle.SetText("Gryffindor");
        STREQUALS(handle.GetText().c_str(), "Gryffindor");
        STREQUALS(world.Label(label).text.c_str(), "Gryffindor");
    });

    IT("attaching needs another live entity; the label follows it and returns when detached", {
        TextLabelWorld world;
        const uint64_t target = world.MakeTarget();
        const uint64_t label  = world.MakeLabel();
        world.Move(target, glm::vec3(50.0f, 0.0f, 0.0f));
        world.Manager()->SetVirtualWorld(target, 3);
        world.SetOwnPosition(label, glm::vec3(1.0f, 2.0f, 3.0f));
        Framework::Scripting::Builtins::TextLabel handle(label);

        EQUALS(handle.AttachTo(label, glm::vec3(0.0f)), false);
        EQUALS(handle.AttachTo(target + 1000, glm::vec3(0.0f)), false);
        EQUALS(handle.CanAttachTo(label), false);
        EQUALS(handle.CanAttachTo(target), true);
        UEQUALS(world.Label(label).attachNetworkId, 0u);

        EQUALS(handle.AttachTo(target, glm::vec3(0.0f, 0.0f, 10.0f), "head"), true);
        UEQUALS(world.Label(label).attachNetworkId, target);
        STREQUALS(world.Label(label).attachBone.c_str(), "head");
        EQUALS((world.Position(label) == world.Position(target)), true);
        UEQUALS(world.Dimension(label), 3u);
        // The label's own place is kept to return to.
        EQUALS((world.Label(label).position == glm::vec3(1.0f, 2.0f, 3.0f)), true);

        world.Move(target, glm::vec3(60.0f, 0.0f, 0.0f));
        world.Manager()->SetVirtualWorld(target, 4);
        Framework::Scripting::Builtins::TextLabel::FollowTargets(*world.Manager());
        EQUALS((world.Position(label) == glm::vec3(60.0f, 0.0f, 0.0f)), true);
        UEQUALS(world.Dimension(label), 4u);

        handle.Detach();
        UEQUALS(world.Label(label).attachNetworkId, 0u);
        EQUALS((world.Position(label) == glm::vec3(1.0f, 2.0f, 3.0f)), true);
        UEQUALS(world.Dimension(label), 0u);
    });

    IT("an attached label is destroyed with its target", {
        TextLabelWorld world;
        const uint64_t target = world.MakeTarget();
        const uint64_t label  = world.MakeLabel();
        Framework::Scripting::Builtins::TextLabel handle(label);
        EQUALS(handle.AttachTo(target, glm::vec3(0.0f)), true);

        EQUALS(world.server.world.Destroy(target), true);
        Framework::Scripting::Builtins::TextLabel::FollowTargets(*world.Manager());
        EQUALS(world.server.world.Exists(label), false);
        EQUALS(static_cast<bool>(handle.ResolveLabel()), false);
    });

    IT("a label's viewer filter keeps the players it is hidden from, and hideForTarget the one it follows", {
        TextLabelWorld world;
        auto *manager = world.Manager();
        const MafiaNet::PeerGuid guids[] {MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(81)), MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(82))};
        uint64_t players[2];
        for (int i = 0; i < 2; ++i) {
            players[i] = world.MakeTarget();
            manager->SetViewer(guids[i], players[i]);
        }
        const uint64_t label = world.MakeLabel();
        Framework::Scripting::Builtins::TextLabel handle(label);
        EQUALS(world.Viewers(label).Admits(guids[0]) && world.Viewers(label).Admits(guids[1]), true);

        handle.SetVisibleFor(guids[1], false);
        EQUALS(contains(world.Viewers(label).except, guids[1]), true);
        EQUALS(world.Viewers(label).Admits(guids[1]), false);
        EQUALS(world.Viewers(label).Admits(guids[0]), true);
        handle.SetVisibleFor(guids[1], true);
        EQUALS(world.Viewers(label).Open(), true);

        EQUALS(handle.AttachTo(players[0], glm::vec3(0.0f)), true);
        handle.SetHideForTarget(true);
        EQUALS(world.Viewers(label).exceptFollowed == guids[0], true);
        EQUALS(world.Viewers(label).Admits(guids[0]), false);
        EQUALS(world.Viewers(label).Admits(guids[1]), true);
        handle.SetHideForTarget(false);
        EQUALS(world.Viewers(label).Open(), true);

        // Following another player moves the exception with it.
        handle.SetHideForTarget(true);
        EQUALS(handle.AttachTo(players[1], glm::vec3(0.0f)), true);
        EQUALS(world.Viewers(label).Admits(guids[0]), true);
        EQUALS(world.Viewers(label).Admits(guids[1]), false);
        handle.Detach();
        EQUALS(world.Viewers(label).Open(), true);
    });

    IT("SetViewerFilter replaces the filter, and an open one on an entity without it adds nothing", {
        TextLabelWorld world;
        auto *manager            = world.Manager();
        const MafiaNet::PeerGuid first  = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(91));
        const MafiaNet::PeerGuid second = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(92));
        const uint64_t label     = world.MakeLabel();
        const uint64_t prop      = world.MakeTarget();

        manager->SetViewerFilter(prop, Framework::Networking::Replication::ViewerFilter {});
        EQUALS(world.Entity(prop).has<Framework::Networking::Replication::ViewerFilter>(), false);

        Framework::Networking::Replication::ViewerFilter hideSecond;
        hideSecond.except.push_back(second);
        manager->SetViewerFilter(label, hideSecond);
        EQUALS(world.Viewers(label) == hideSecond, true);

        Framework::Networking::Replication::ViewerFilter onlyFirst;
        onlyFirst.only = std::vector<MafiaNet::PeerGuid> {first};
        manager->SetViewerFilter(label, onlyFirst);
        EQUALS(world.Viewers(label).Admits(first), true);
        EQUALS(world.Viewers(label).Admits(second), false);

        // Open again, the component stays: the label holds its other components by pointer.
        manager->SetViewerFilter(label, Framework::Networking::Replication::ViewerFilter {});
        EQUALS(world.Entity(label).has<Framework::Networking::Replication::ViewerFilter>(), true);
        EQUALS(world.Viewers(label).Open(), true);

        // A stream target is a filter of one.
        manager->SetStreamTarget(prop, second);
        EQUALS(world.Entity(prop).try_get<Framework::Networking::Replication::ViewerFilter>()->Admits(second), true);
        EQUALS(world.Entity(prop).try_get<Framework::Networking::Replication::ViewerFilter>()->Admits(first), false);
        manager->SetStreamTarget(prop, MafiaNet::UNASSIGNED_PEER_GUID);
        EQUALS(world.Entity(prop).try_get<Framework::Networking::Replication::ViewerFilter>()->Open(), true);
    });

    IT("Entity.setVisibleTo streams an entity to one player alone, and to everyone again", {
        TextLabelWorld world;
        const MafiaNet::PeerGuid first  = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(95));
        const MafiaNet::PeerGuid second = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(96));
        const uint64_t label            = world.MakeLabel();
        Framework::Scripting::Builtins::TextLabel handle(label);

        handle.SetVisibleTo(second);
        EQUALS(world.Viewers(label).Admits(first), false);
        EQUALS(world.Viewers(label).Admits(second), true);
        handle.SetVisibleTo(first);
        EQUALS(world.Viewers(label).Admits(first), true);
        EQUALS(world.Viewers(label).Admits(second), false);
        handle.SetVisibleTo(MafiaNet::UNASSIGNED_PEER_GUID);
        EQUALS(world.Viewers(label).Open(), true);
    });
});
