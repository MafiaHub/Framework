/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// Windows only: ImGui comes from a Windows-only vcpkg port.

#include "external/imgui/font_fallback.h"
#include "external/imgui/widgets/world_text_layout.h"
#include "integrations/client/ui/text_label_imgui.h"

#include <imgui.h>

#include <cmath>
#include <string>
#include <vector>

namespace WorldTextLayoutTest {

    // A headless frame: layout needs a current font and baked sizes, never a renderer.
    struct Frame {
        ImGuiContext *context = nullptr;
        Frame() {
            context        = ImGui::CreateContext();
            ImGuiIO &io    = ImGui::GetIO();
            io.DisplaySize = ImVec2(1280.0f, 720.0f);
            io.DeltaTime   = 1.0f / 60.0f;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            io.Fonts->AddFontDefault();
            ImGui::NewFrame();
        }
        ~Frame() {
            ImGui::EndFrame();
            ImGui::DestroyContext(context);
        }
    };

    // No fonts and no frame yet, so a test adds its own before the first NewFrame.
    struct FontFrame {
        ImGuiContext *context = nullptr;
        bool started          = false;
        FontFrame() {
            context        = ImGui::CreateContext();
            ImGuiIO &io    = ImGui::GetIO();
            io.DisplaySize = ImVec2(1280.0f, 720.0f);
            io.DeltaTime   = 1.0f / 60.0f;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        }
        void Start() {
            ImGui::NewFrame();
            started = true;
        }
        ~FontFrame() {
            if (started) {
                ImGui::EndFrame();
            }
            ImGui::DestroyContext(context);
        }
    };

    inline std::vector<Framework::External::ImGUI::Widgets::WorldTextRun> Plain(const char *text) {
        return {Framework::External::ImGUI::Widgets::WorldTextRun {text}};
    }

    inline int LineCount(const Framework::External::ImGUI::Widgets::WorldTextLaidOut &layout, float lineHeight) {
        return static_cast<int>(std::lround((layout.height - layout.bakeSize) / lineHeight)) + 1;
    }
} // namespace WorldTextLayoutTest

MODULE(world_text_layout, {
    IT("bake sizes are exact up to 24 px, then a capped ladder", {
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextBakeSize(0.0f), 0.0f);
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextBakeSize(17.4f), 17.0f);
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextBakeSize(24.0f), 24.0f);
        float previous = 24.0f;
        int distinct   = 0;
        for (float size = 24.5f; size < 400.0f; size += 0.5f) {
            const float bake = Framework::External::ImGUI::Widgets::WorldTextBakeSize(size);
            EQUALS((bake >= previous), true);
            EQUALS((bake <= 256.0f), true);
            if (size <= 256.0f) {
                EQUALS((std::abs(bake - size) / size < 0.06f), true);
            }
            distinct += bake != previous ? 1 : 0;
            previous = bake;
        }
        EQUALS((distinct < 40), true);
    });

    // A name up close and "Unknown" past it: the far label fades out across the band the near
    // edge of the other fades in over, so the two always sum to one.
    IT("a label's near edge culls, fades in and leaves the far fade to it", {
        Framework::Networking::Replication::Entities::TextLabelEntity name, unknown;
        name.drawDistance       = 10.0f;
        name.fadeDistance       = 8.0f;
        unknown.minDrawDistance = 8.0f;
        unknown.minFadeDistance = 10.0f;
        unknown.drawDistance    = 50.0f;
        unknown.fadeDistance    = 40.0f;
        for (float d = 0.5f; d < 10.0f; d += 0.5f) {
            EQUALS((std::abs(Framework::Integrations::Client::UI::TextLabels::Alpha(name, d) + Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, d) - 1.0f) < 1e-5f), true);
        }
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 8.0f), 0.0f);
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 9.0f), 0.5f);
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 20.0f), 1.0f);
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 45.0f), 0.5f);
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 50.0f), 0.0f);

        // A fade end at or below the near edge is a hard one; with no near edge the label fades in
        // from the camera, and with neither nothing is culled.
        unknown.minFadeDistance = 0.0f;
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 8.0f), 0.0f);
        UEQUALS(Framework::Integrations::Client::UI::TextLabels::Alpha(unknown, 8.01f), 1.0f);
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextNearAlpha(2.5f, 0.0f, 5.0f), 0.5f);
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextNearAlpha(5.0f, 0.0f, 5.0f), 1.0f);
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextNearAlpha(0.0f, 0.0f, 0.0f), 1.0f);
        UEQUALS(Framework::External::ImGUI::Widgets::WorldTextNearAlpha(3.0f, std::nanf(""), 0.0f), 1.0f);
    });

    IT("layout breaks lines at newlines", {
        WorldTextLayoutTest::Frame frame;
        const auto one = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("Hogwarts"), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Center);
        const auto two = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("Hogwarts\nYear 5"), {}, 20.0f, 0.0f, 1.5f, Framework::External::ImGUI::Widgets::WorldTextAlign::Center);
        UEQUALS(one.height, 20.0f);
        EQUALS((one.width > 0.0f), true);
        UEQUALS(two.height, 20.0f + 30.0f);
        UEQUALS(one.glyphs.size(), 8u);
        UEQUALS(two.glyphs.size(), 14u);
    });

    IT("layout wraps after spaces and never counts trailing ones", {
        WorldTextLayoutTest::Frame frame;
        const auto full    = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("aaa bbb"), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        const auto word    = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("aaa"), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        const auto wrapped = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("aaa bbb ccc"), {}, 20.0f, full.width + 1.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        UEQUALS(WorldTextLayoutTest::LineCount(wrapped, 20.0f), 2);
        UEQUALS(wrapped.width, full.width);
        // "ccc" starts its own line at the left edge.
        UEQUALS(wrapped.glyphs.back().x + wrapped.glyphs.back().advance, word.width);
        UEQUALS(wrapped.glyphs.back().y, 20.0f);

        const auto trailing = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("aaa   "), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        UEQUALS(trailing.width, word.width);
    });

    IT("layout splits a word wider than the line", {
        WorldTextLayoutTest::Frame frame;
        const auto word    = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("abcdefgh"), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        const auto wrapped = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("abcdefgh"), {}, 20.0f, word.width * 0.5f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        EQUALS((WorldTextLayoutTest::LineCount(wrapped, 20.0f) >= 2), true);
        EQUALS((wrapped.width <= word.width * 0.5f + 0.01f), true);
    });

    IT("layout aligns shorter lines", {
        WorldTextLayoutTest::Frame frame;
        const auto left  = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("long line\nab"), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Left);
        const auto right = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("long line\nab"), {}, 20.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Right);
        const auto &b    = right.glyphs.back();
        UEQUALS(left.glyphs.back().y, 20.0f);
        EQUALS((left.glyphs[left.glyphs.size() - 2].x == 0.0f), true);
        UEQUALS(b.x + b.advance, right.width);
    });

    IT("faux bold widens and markup colours reach their spans", {
        WorldTextLayoutTest::Frame frame;
        const auto plain = Framework::External::ImGUI::Widgets::LayoutWorldText(WorldTextLayoutTest::Plain("Name"), {}, 24.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Center);
        const auto bold  = Framework::External::ImGUI::Widgets::LayoutWorldText(Framework::External::ImGUI::Widgets::ParseWorldTextMarkup("{b}Name"), {}, 24.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Center);
        EQUALS((bold.width > plain.width), true);
        EQUALS((bold.spans[0].fauxBold), true);

        const auto coloured = Framework::External::ImGUI::Widgets::LayoutWorldText(Framework::External::ImGUI::Widgets::ParseWorldTextMarkup("{#ff0000}Red{#} base"), {}, 24.0f, 0.0f, 1.0f, Framework::External::ImGUI::Widgets::WorldTextAlign::Center);
        UEQUALS(coloured.spans.size(), 2u);
        UEQUALS(*coloured.spans[coloured.glyphs.front().span].color, 0xFFFF0000u);
        EQUALS((!coloured.spans[coloured.glyphs.back().span].color.has_value()), true);
    });

    IT("a family face draws what it lacks in the default font, and its own glyphs first", {
        WorldTextLayoutTest::FontFrame frame;
        ImGuiIO &io      = ImGui::GetIO();
        ImFont *fallback = io.Fonts->AddFontDefaultBitmap();
        // Faces without A-Z, standing in for a family file that lacks a character.
        static const ImWchar kNoCapitals[] = {'A', 'Z', 0};
        ImFontConfig cfg;
        cfg.GlyphExcludeRanges = kNoCapitals;
        ImFont *face           = io.Fonts->AddFontDefaultVector(&cfg);
        ImFont *bare           = io.Fonts->AddFontDefaultVector(&cfg);
        Framework::External::ImGUI::MergeFontFallback(*io.Fonts, face, fallback);
        UEQUALS(face->Sources.Size, 1 + fallback->Sources.Size);
        frame.Start();

        ImFontBaked *baked          = face->GetFontBaked(26.0f);
        const ImFontGlyph *own      = baked->FindGlyphNoFallback('a');
        const ImFontGlyph *borrowed = baked->FindGlyphNoFallback('A');
        EQUALS((own != nullptr && own->SourceIdx == 0), true);
        EQUALS((borrowed != nullptr && borrowed->SourceIdx == 1), true);
        EQUALS((bare->GetFontBaked(26.0f)->FindGlyphNoFallback('A') == nullptr), true);
    });
});
