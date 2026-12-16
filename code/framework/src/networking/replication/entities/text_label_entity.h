/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../components.h"

#include <flecs.h>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace Framework::Networking::Replication::Entities {
    // Wire values are shared with External::ImGUI::Widgets::WorldTextStyle; keep them in sync.
    enum class TextLabelStyle : uint8_t {
        None    = 0,
        Shadow  = 1,
        Outline = 2,
        Box     = 3,
    };

    enum class TextLabelSizeMode : uint8_t {
        Screen = 0, // fontSize pixels at any distance
        World  = 1, // fontSize pixels at one metre, shrinking with distance
    };

    // Wire values are shared with External::ImGUI::Widgets::WorldTextAlign / WorldTextAnchor.
    enum class TextLabelAlign : uint8_t {
        Left   = 0,
        Center = 1,
        Right  = 2,
    };

    enum class TextLabelAnchor : uint8_t {
        Center = 0,
        Bottom = 1,
        Top    = 2,
    };

    // Limits on a label's look: the scripting API enforces them and the client renderer assumes them.
    inline constexpr float kTextLabelMaxOutlineWidth = 4.0f;
    inline constexpr float kTextLabelMaxShadowBlur   = 8.0f;
    inline constexpr size_t kTextLabelMaxFontBytes   = 64; // a font family's name
    inline constexpr size_t kTextLabelMaxBoneBytes   = 64; // a bone or socket name

    // A server-owned piece of world-space text, interest-streamed and drawn client-side as a screen
    // overlay. Both an entity type (EntityRegistry::Register<TextLabelEntity>()) and the replicated
    // component that type's entities carry. Mods register the type on both peers.
    struct TextLabelEntity {
        static constexpr const char *kTypeName = "Framework::TextLabel";

        // Where peers draw the label when it is not attached. The entity's Transform is where it
        // streams from: the server moves that with the attachment target.
        glm::vec3 position = glm::vec3(0.0f);

        std::string text;                // UTF-8; '\n' splits lines
        uint32_t color     = 0xFFFFFFFF; // 0xAARRGGBB
        float fontSize     = 16.0f;      // pixels
        float drawDistance = 30.0f;      // hard cull (world units)
        float fadeDistance = 0.0f;       // fade start; <=0 derives from drawDistance

        // The preset nearest the look below, for renderers that only draw presets.
        TextLabelStyle style = TextLabelStyle::Shadow;

        // Follow another entity at an offset; 0 keeps the label at its own position.
        EntityId attachNetworkId = 0;
        glm::vec3 attachOffset   = glm::vec3(0.0f);
        // A bone or socket on the target to follow instead of the game's reference point; the client
        // resolves it each frame and adds attachOffset in world space. Empty follows the entity.
        std::string attachBone;

        // Server only, not replicated: the label's own virtual world while it is attached, and
        // whether the player it is attached to is not sent it.
        uint32_t ownVirtualWorld = 0;
        bool hideForTarget       = false;

        // The full look. Colours are 0xAARRGGBB; a colour with zero alpha turns its part off.
        bool markup                = false; // {#RRGGBB[AA]} {#} {b}{/b} {i}{/i}, {{ for a brace
        TextLabelSizeMode sizeMode = TextLabelSizeMode::Screen;
        float minSize              = 0.0f; // world mode clamps; 0 = none
        float maxSize              = 0.0f;
        float opacity              = 1.0f;
        float outlineWidth         = 0.0f;
        uint32_t outlineColor      = 0xFF000000;
        uint32_t shadowColor       = 0xFF000000;
        float shadowOffsetX        = 1.0f;
        float shadowOffsetY        = 1.0f;
        float shadowBlur           = 0.0f;
        uint32_t backgroundColor   = 0;
        float backgroundPadding    = 4.0f;
        float backgroundRadius     = 4.0f;
        TextLabelAlign align       = TextLabelAlign::Center;
        TextLabelAnchor anchor     = TextLabelAnchor::Center;
        float lineSpacing          = 1.0f;
        float maxWidth             = 0.0f; // wrap width in fontSize pixels; 0 = never
        bool occlusion             = true; // hidden behind world geometry

        // The near edge, as fadeDistance is the far one: nothing up to minDrawDistance, opaque from
        // minFadeDistance. A minFadeDistance at or below minDrawDistance is a hard edge.
        float minDrawDistance = 0.0f;
        float minFadeDistance = 0.0f;
        // A family the viewer's client registered; empty, or one it never did, is the default font.
        std::string font;

        // Not replicated: bumped on a client whenever the label arrives or changes, so a renderer can
        // keep its layout until something changes.
        uint32_t revision = 0;

        bool operator==(const TextLabelEntity &) const = default;

        // EntityRegistry hooks: the component and its codec (both peers), and a new label (server).
        static void RegisterComponents(flecs::world &world);
        static void Init(flecs::entity entity) {
            entity.set<TextLabelEntity>({});
            // Present from the start: the scripting API changes it with the label held by pointer.
            entity.set<ViewerFilter>({});
        }
    };

    // Sets the look a preset stands for: the parts DrawWorldText draws for it, the rest off.
    inline void ApplyTextLabelStylePreset(TextLabelEntity &label, TextLabelStyle preset) {
        label.style             = preset;
        label.outlineWidth      = preset == TextLabelStyle::Outline ? 1.0f : 0.0f;
        label.outlineColor      = 0xFF000000;
        label.shadowColor       = preset == TextLabelStyle::Shadow ? 0xFF000000 : 0;
        label.shadowOffsetX     = 1.0f;
        label.shadowOffsetY     = 1.0f;
        label.shadowBlur        = 0.0f;
        label.backgroundColor   = preset == TextLabelStyle::Box ? 0x99000000 : 0;
        label.backgroundPadding = 4.0f;
        label.backgroundRadius  = 4.0f;
    }

    // The preset a look reads closest to: a plate dominates, then an outline, then a shadow.
    inline TextLabelStyle NearestTextLabelStylePreset(const TextLabelEntity &label) {
        if ((label.backgroundColor >> 24) != 0) {
            return TextLabelStyle::Box;
        }
        if (label.outlineWidth > 0.0f && (label.outlineColor >> 24) != 0) {
            return TextLabelStyle::Outline;
        }
        if ((label.shadowColor >> 24) != 0) {
            return TextLabelStyle::Shadow;
        }
        return TextLabelStyle::None;
    }
} // namespace Framework::Networking::Replication::Entities
