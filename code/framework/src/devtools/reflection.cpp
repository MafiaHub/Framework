/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "world_probe.h"

#include <networking/replication/components.h>
#include <networking/replication/entities/text_label_entity.h>
#include <networking/replication/nametag_state.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <string>

namespace Framework::Devtools {
    void RegisterReflection(flecs::world &world) {
        world.component<std::string>()
            .opaque(flecs::String)
            .serialize([](const flecs::serializer *serializer, const std::string *text) {
                const char *characters = text->c_str();
                return serializer->value(flecs::String, &characters);
            })
            .assign_string([](std::string *text, const char *value) {
                *text = value;
            });
        world.component<glm::vec3>().member(&glm::vec3::x, "x").member(&glm::vec3::y, "y").member(&glm::vec3::z, "z");
        world.component<glm::quat>().member(&glm::quat::x, "x").member(&glm::quat::y, "y").member(&glm::quat::z, "z").member(&glm::quat::w, "w");

        using Networking::Replication::Entities::TextLabelEntity;
        world.component<Networking::Replication::EntityType>().member(&Networking::Replication::EntityType::id, "id");
        world.component<Networking::Replication::Transform>().member(&Networking::Replication::Transform::position, "position").member(&Networking::Replication::Transform::velocity, "velocity").member(&Networking::Replication::Transform::rotation, "rotation");
        // Not as the enum PeerGuid is: any 64-bit number is one.
        world.component<Networking::Replication::Ownership>().member(flecs::U64, "owner", 0, offsetof(Networking::Replication::Ownership, owner));
        world.component<Networking::Replication::Avatar>().member(flecs::U64, "player", 0, offsetof(Networking::Replication::Avatar, player));
        world.component<Networking::Replication::Streaming>()
            .member(&Networking::Replication::Streaming::range, "range")
            .member(&Networking::Replication::Streaming::dimension, "dimension")
            .member(&Networking::Replication::Streaming::alwaysVisible, "alwaysVisible")
            .member(&Networking::Replication::Streaming::visible, "visible")
            .member(&Networking::Replication::Streaming::dependency, "dependency");
        world.component<Networking::Replication::NametagState>().member(&Networking::Replication::NametagState::components, "components").member(&Networking::Replication::NametagState::color, "color").member(&Networking::Replication::NametagState::text, "text");
        world.component<TextLabelEntity>()
            .member(&TextLabelEntity::position, "position")
            .member(&TextLabelEntity::text, "text")
            .member(&TextLabelEntity::color, "color")
            .member(&TextLabelEntity::fontSize, "fontSize")
            .member(&TextLabelEntity::drawDistance, "drawDistance")
            .member(&TextLabelEntity::fadeDistance, "fadeDistance")
            .member(&TextLabelEntity::style, "style")
            .member(&TextLabelEntity::attachNetworkId, "attachNetworkId")
            .member(&TextLabelEntity::attachOffset, "attachOffset")
            .member(&TextLabelEntity::attachBone, "attachBone")
            .member(&TextLabelEntity::markup, "markup")
            .member(&TextLabelEntity::sizeMode, "sizeMode")
            .member(&TextLabelEntity::minSize, "minSize")
            .member(&TextLabelEntity::maxSize, "maxSize")
            .member(&TextLabelEntity::opacity, "opacity")
            .member(&TextLabelEntity::outlineWidth, "outlineWidth")
            .member(&TextLabelEntity::outlineColor, "outlineColor")
            .member(&TextLabelEntity::shadowColor, "shadowColor")
            .member(&TextLabelEntity::shadowOffsetX, "shadowOffsetX")
            .member(&TextLabelEntity::shadowOffsetY, "shadowOffsetY")
            .member(&TextLabelEntity::shadowBlur, "shadowBlur")
            .member(&TextLabelEntity::backgroundColor, "backgroundColor")
            .member(&TextLabelEntity::backgroundPadding, "backgroundPadding")
            .member(&TextLabelEntity::backgroundRadius, "backgroundRadius")
            .member(&TextLabelEntity::align, "align")
            .member(&TextLabelEntity::anchor, "anchor")
            .member(&TextLabelEntity::lineSpacing, "lineSpacing")
            .member(&TextLabelEntity::maxWidth, "maxWidth")
            .member(&TextLabelEntity::occlusion, "occlusion")
            .member(&TextLabelEntity::minDrawDistance, "minDrawDistance")
            .member(&TextLabelEntity::minFadeDistance, "minFadeDistance")
            .member(&TextLabelEntity::font, "font");
    }
} // namespace Framework::Devtools
