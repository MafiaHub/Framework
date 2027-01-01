/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "media_prompt.h"

#include "plain_label.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <numbers>
#include <vector>

namespace Framework::Integrations::Client::UI {
    namespace {
        constexpr const char *kOwnOrigin = "fw://resources";
        // A click aimed at the game or a page as the question comes up answers nothing.
        constexpr double kArmDelay = 0.7;

        // Font sizes are whole line heights, so the letters are about two thirds of this.
        constexpr float kTitle = 32.0f, kWho = 19.0f, kFact = 18.0f, kLabel = 19.0f, kSign = 17.0f;

        // One frame's drawing. Layout units are pixels of a 720p window.
        struct Brush {
            ImDrawList *dl;
            float scale;

            static Brush ForScreen() {
                const ImVec2 size = ImGui::GetMainViewport()->Size;
                return {ImGui::GetForegroundDrawList(), std::clamp(std::min(size.x / 1280.0f, size.y / 720.0f), 0.75f, 3.0f)};
            }

            static ImU32 Color(uint32_t rgba, float opacity = 1.0f) {
                return IM_COL32((rgba >> 24) & 0xFF, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, static_cast<int>(static_cast<float>(rgba & 0xFF) * opacity));
            }
            float Stroke() const {
                return std::max(1.0f, std::floor(scale));
            }
            ImVec2 Measure(ImFont *font, float size, const std::string &text, float wrap = 0.0f) const {
                return font->CalcTextSizeA(size * scale, FLT_MAX, wrap, text.c_str(), text.c_str() + text.size());
            }
            // Returns where the text ends.
            float Text(ImFont *font, float size, ImVec2 at, ImU32 color, const std::string &text, float wrap = 0.0f) const {
                dl->AddText(font, size * scale, ImVec2(std::round(at.x), std::round(at.y)), color, text.c_str(), text.c_str() + text.size(), wrap);
                return at.x + Measure(font, size, text, wrap).x;
            }
            // Cut to |width| with an ellipsis: a long name never runs out of its line.
            std::string Fit(ImFont *font, float size, const std::string &text, float width) const {
                if (Measure(font, size, text).x <= width) {
                    return text;
                }
                std::string fitting;
                for (size_t at = 0; at < text.size();) {
                    External::ImGUI::Widgets::DecodeUtf8(text, at);
                    auto cut = text.substr(0, at) + "...";
                    if (Measure(font, size, cut).x > width) {
                        break;
                    }
                    fitting = std::move(cut);
                }
                return fitting;
            }
            // Fades out at both ends.
            void Hairline(float x0, float x1, float y, uint32_t color, float opacity) const {
                const float mid     = (x0 + x1) * 0.5f;
                const ImU32 full    = Color(color, opacity);
                const ImU32 nothing = Color(color, 0.0f);
                dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(mid, y + Stroke()), nothing, full, full, nothing);
                dl->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(x1, y + Stroke()), full, nothing, nothing, full);
            }
            // Both icons fit a square of |size| around |center|.
            void Microphone(ImVec2 center, float size, ImU32 color) const {
                const float u      = size * scale / 24.0f;
                const float stroke = 1.9f * u;
                dl->AddRectFilled(ImVec2(center.x - 3.4f * u, center.y - 10.0f * u), ImVec2(center.x + 3.4f * u, center.y + 3.0f * u), color, 3.4f * u);
                dl->PathArcTo(ImVec2(center.x, center.y - 0.5f * u), 7.0f * u, 0.0f, std::numbers::pi_v<float>, 24);
                dl->PathStroke(color, 0, stroke);
                dl->AddLine(ImVec2(center.x, center.y + 6.5f * u), ImVec2(center.x, center.y + 10.0f * u), color, stroke);
                dl->AddLine(ImVec2(center.x - 4.0f * u, center.y + 10.0f * u), ImVec2(center.x + 4.0f * u, center.y + 10.0f * u), color, stroke);
            }
            void Camera(ImVec2 center, float size, ImU32 color) const {
                const float u = size * scale / 24.0f;
                dl->AddRectFilled(ImVec2(center.x - 11.0f * u, center.y - 6.5f * u), ImVec2(center.x + 4.0f * u, center.y + 6.5f * u), color, 2.5f * u);
                dl->AddTriangleFilled(ImVec2(center.x + 5.0f * u, center.y), ImVec2(center.x + 11.0f * u, center.y - 5.5f * u), ImVec2(center.x + 11.0f * u, center.y + 5.5f * u), color);
            }
            void Diamond(ImVec2 center, float radius, ImU32 color) const {
                const float r = radius * scale;
                dl->AddQuadFilled(ImVec2(center.x, center.y - r), ImVec2(center.x + r, center.y), ImVec2(center.x, center.y + r), ImVec2(center.x - r, center.y), color);
            }
        };

        // A name in a script the face lacks would show as boxes, which tells the player nothing.
        bool Readable(ImFont *font, const std::string &text) {
            for (size_t at = 0; at < text.size();) {
                const uint32_t c = External::ImGUI::Widgets::DecodeUtf8(text, at);
                if (c > IM_UNICODE_CODEPOINT_MAX || !font->IsGlyphInFont(static_cast<ImWchar>(c))) {
                    return false;
                }
            }
            return !text.empty();
        }

        ImFont *Or(ImFont *font, ImFont *fallback) {
            return font ? font : fallback;
        }
    } // namespace

    void MediaPrompt::Update(GUI::MediaAccess &access, bool mayAsk, const std::string &serverName) {
        if (!_installed) {
            // Having one is what lets pages ask at all. Which question is up is read below.
            access.SetOnPrompt([](const GUI::MediaAccessRequest *) {});
            _installed = true;
        }

        std::optional<std::pair<uint32_t, GUI::MediaAccessAnswer>> answer;
        {
            const std::scoped_lock lock(_mutex);
            answer = std::exchange(_answer, std::nullopt);
        }
        if (answer) {
            access.Answer(answer->first, answer->second);
        }

        std::optional<Question> next;
        if (const auto *request = access.GetPrompt(); request && mayAsk) {
            next = Question {
                .id       = request->id,
                .resource = PlainLabel(request->resource),
                .server   = PlainLabel(serverName),
                .site     = request->origin.starts_with(kOwnOrigin) ? std::string() : PlainLabel(request->origin),
                .devices  = request->devices,
            };
        }
        GUI::MediaDevices inUse;
        for (const auto &capture : access.GetCaptures()) {
            inUse.microphone |= capture.devices.microphone;
            inUse.camera |= capture.devices.camera;
        }

        _asking = next.has_value();
        const std::scoped_lock lock(_mutex);
        _question = std::move(next);
        _inUse    = inUse;
    }

    void MediaPrompt::Answer(GUI::MediaAccessAnswer answer) {
        if (const uint32_t id = _armed; id != 0) {
            const std::scoped_lock lock(_mutex);
            _answer = {id, answer};
        }
    }

    void MediaPrompt::Dismiss() {
        Answer(GUI::MediaAccessAnswer::NotNow);
    }

    void MediaPrompt::Render() {
        std::optional<Question> question;
        GUI::MediaDevices inUse;
        {
            const std::scoped_lock lock(_mutex);
            question = _question;
            inUse    = _inUse;
        }

        if (question) {
            // From the first frame it is drawn in, not from when it was asked: a stalled frame must not arm it unseen.
            const double now = ImGui::GetTime();
            if (_drawn != question->id) {
                _drawn   = question->id;
                _drawnAt = now;
            }
            const bool ready = now - _drawnAt >= kArmDelay;
            _armed           = ready ? question->id : 0;

            // Takes the whole screen's mouse, so a click beside the panel lands nowhere. NoNav keeps Enter and Space,
            // which a script may be able to post, from pressing a button.
            constexpr auto kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav;
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImGui::GetMainViewport()->Size);
            ImGui::SetNextWindowFocus();
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            const bool open = ImGui::Begin("##MediaPrompt", nullptr, kFlags);
            ImGui::PopStyleVar();
            if (open) {
                // The page with the focus had its say on the cursor, and may have hidden it.
                ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
                ImGui::PushID(static_cast<int>(question->id)); // a press begun on one question does not end on the next
                ImGui::BeginDisabled(!ready);
                DrawQuestion(*question, ready);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::End();
        }
        else {
            _drawn = 0;
            _armed = 0;
        }

        if (inUse.Any()) {
            DrawIndicator(inUse);
        }
    }

    void MediaPrompt::DrawQuestion(const Question &question, bool ready) {
        const Brush brush   = Brush::ForScreen();
        const float s       = brush.scale;
        const ImVec2 screen = ImGui::GetMainViewport()->Size;
        ImFont *body        = Or(_theme.body, ImGui::GetFont());
        ImFont *title       = Or(_theme.title, body);
        ImFont *strong      = Or(_theme.strong, body);

        const bool both        = question.devices.microphone && question.devices.camera;
        const std::string what = both ? "microphone and camera" : question.devices.camera ? "camera" : "microphone";
        const std::string verb = both ? "hear and see" : question.devices.camera ? "see" : "hear";

        std::vector<std::string> facts;
        if (!question.site.empty()) {
            facts.push_back("The page that asks is from " + brush.Fit(body, kFact, question.site, 400.0f * s) + ", not from the server.");
        }
        facts.push_back("If you allow it, it can " + verb + " you any time you are on this server, and pass that on.");
        facts.emplace_back("A sign at the top of the screen shows whenever it is on.");
        facts.push_back("Not now lasts until you leave. The other two are kept, and you can change them in " + _theme.settings + ".");

        constexpr float kWidth = 620.0f, kPad = 34.0f, kHead = 64.0f, kFactGap = 10.0f, kIndent = 22.0f, kButton = 46.0f;
        const float wrap = (kWidth - 2.0f * kPad - kIndent) * s;
        std::vector<float> heights;
        float height = (kPad + kHead + 22.0f + 20.0f) * s;
        for (const auto &fact : facts) {
            heights.push_back(brush.Measure(body, kFact, fact, wrap).y);
            height += heights.back() + kFactGap * s;
        }
        height += (13.0f + kButton + kPad) * s;

        const ImVec2 p0(std::round((screen.x - kWidth * s) * 0.5f), std::round((screen.y - height) * 0.5f));
        const ImVec2 p1(p0.x + kWidth * s, p0.y + height);
        const float left  = p0.x + kPad * s;
        const float right = p1.x - kPad * s;

        brush.dl->AddRectFilled(ImVec2(0.0f, 0.0f), screen, Brush::Color(_theme.backdrop));
        brush.dl->AddRectFilled(p0, p1, Brush::Color(_theme.panel));
        brush.dl->AddRect(p0, p1, Brush::Color(_theme.border), 0.0f, 0, brush.Stroke());
        brush.Hairline(p0.x, p1.x, p0.y, _theme.accent, 1.0f);
        brush.Hairline(p0.x, p1.x, p1.y - brush.Stroke(), _theme.accent, 1.0f);

        // The device in a ring, then the question and who asks it.
        float y            = p0.y + kPad * s;
        const ImU32 accent = Brush::Color(_theme.accent);
        const ImVec2 ring(left + 31.0f * s, y + kHead * 0.5f * s);
        brush.dl->AddCircleFilled(ring, 31.0f * s, Brush::Color(_theme.accent, 0.10f), 64);
        brush.dl->AddCircle(ring, 31.0f * s, Brush::Color(_theme.accent, 0.85f), 64, 1.5f * s);
        brush.dl->AddCircle(ring, 27.0f * s, Brush::Color(_theme.accent, 0.25f), 64, s);
        if (both) {
            brush.Microphone(ImVec2(ring.x - 11.0f * s, ring.y), 21.0f, accent);
            brush.Camera(ImVec2(ring.x + 11.0f * s, ring.y), 19.0f, accent);
        }
        else if (question.devices.camera) {
            brush.Camera(ring, 28.0f, accent);
        }
        else {
            brush.Microphone(ring, 30.0f, accent);
        }

        const float textX         = left + 82.0f * s;
        const float room          = right - textX;
        const ImU32 text          = Brush::Color(_theme.text);
        const ImU32 soft          = Brush::Color(_theme.textSoft);
        const std::string heading = "Allow your " + what + "?";
        brush.Text(title, std::min(kTitle, kTitle * room / std::max(1.0f, brush.Measure(title, kTitle, heading).x)), ImVec2(textX, y - 3.0f * s), text, heading);

        const float whoY = y + 38.0f * s;
        float x          = brush.Text(body, kWho, ImVec2(textX, whoY), soft, "Asked by ");
        x                = brush.Text(strong, kWho, ImVec2(x, whoY), accent, brush.Fit(strong, kWho, question.resource, (right - x) * 0.5f));
        if (Readable(body, question.server)) {
            x = brush.Text(body, kWho, ImVec2(x, whoY), soft, " on ");
            brush.Text(strong, kWho, ImVec2(x, whoY), text, brush.Fit(strong, kWho, question.server, right - x));
        }
        else {
            brush.Text(body, kWho, ImVec2(x, whoY), soft, " on this server");
        }

        y += (kHead + 22.0f) * s;
        brush.Hairline(left, right, y, _theme.accent, 0.35f);
        y += 20.0f * s;
        for (size_t i = 0; i < facts.size(); ++i) {
            brush.Diamond(ImVec2(left + 5.0f * s, y + kFact * 0.52f * s), 3.6f, accent);
            brush.Text(body, kFact, ImVec2(left + kIndent * s, y), soft, facts[i], wrap);
            y += heights[i] + kFactGap * s;
        }
        y += 13.0f * s;

        struct Button {
            const char *label;
            GUI::MediaAccessAnswer answer;
        };
        static constexpr std::array kButtons {
            Button {"Allow", GUI::MediaAccessAnswer::Allow},
            Button {"Not now", GUI::MediaAccessAnswer::NotNow},
            Button {"Never allow", GUI::MediaAccessAnswer::Block},
        };
        constexpr float kGap = 10.0f;
        std::array<float, kButtons.size()> widths {};
        widths[0] = right - left;
        for (size_t i = 1; i < kButtons.size(); ++i) {
            widths[i] = brush.Measure(strong, kLabel, kButtons[i].label).x + 44.0f * s;
            widths[0] -= widths[i] + kGap * s;
        }
        x = left;
        for (size_t i = 0; i < kButtons.size(); ++i) {
            const ImVec2 b0(std::round(x), std::round(y));
            const ImVec2 b1(std::round(x + widths[i]), std::round(y + kButton * s));
            ImGui::SetCursorScreenPos(b0);
            if (ImGui::InvisibleButton(kButtons[i].label, ImVec2(b1.x - b0.x, b1.y - b0.y))) {
                Answer(kButtons[i].answer);
            }
            const bool hovered = ImGui::IsItemHovered();
            const float shade  = ready ? 1.0f : 0.45f;
            const float press  = ImGui::IsItemActive() ? 0.82f : 1.0f;
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            ImU32 label = Brush::Color(_theme.text, shade);
            if (i == 0) {
                brush.dl->AddRectFilled(b0, b1, Brush::Color(hovered ? _theme.accentHover : _theme.accent, shade * press));
                label = Brush::Color(_theme.onAccent, ready ? 1.0f : 0.7f);
            }
            else {
                brush.dl->AddRectFilled(b0, b1, Brush::Color(_theme.textSoft, (hovered ? 0.18f : 0.05f) * press));
                brush.dl->AddRect(b0, b1, Brush::Color(_theme.textSoft, (hovered ? 0.8f : 0.4f) * shade), 0.0f, 0, brush.Stroke());
            }
            const ImVec2 size = brush.Measure(strong, kLabel, kButtons[i].label);
            brush.Text(strong, kLabel, ImVec2((b0.x + b1.x - size.x) * 0.5f, (b0.y + b1.y - size.y) * 0.5f), label, kButtons[i].label);
            x += widths[i] + kGap * s;
        }
    }

    void MediaPrompt::DrawIndicator(GUI::MediaDevices devices) {
        constexpr float kHeight = 32.0f, kPad = 14.0f, kIcon = 17.0f, kGap = 8.0f, kDot = 3.5f;
        const Brush brush = Brush::ForScreen();
        const float s     = brush.scale;
        ImFont *font      = Or(_theme.strong, Or(_theme.body, ImGui::GetFont()));
        const ImU32 text  = Brush::Color(_theme.text);

        const ImVec2 size = brush.Measure(font, kSign, _theme.recording);
        const float icons = (devices.microphone ? kIcon + kGap : 0.0f) + (devices.camera ? kIcon + kGap : 0.0f);
        const float width = size.x + (2.0f * kPad + 2.0f * kDot + kGap + icons) * s;
        const ImVec2 p0(std::round((ImGui::GetMainViewport()->Size.x - width) * 0.5f), std::round(12.0f * s));
        const ImVec2 p1(std::round(p0.x + width), std::round(p0.y + kHeight * s));
        const float middle = (p0.y + p1.y) * 0.5f;
        brush.dl->AddRectFilled(p0, p1, Brush::Color(_theme.panel, 0.91f));
        brush.dl->AddRect(p0, p1, Brush::Color(_theme.live, 0.45f), 0.0f, 0, brush.Stroke());
        brush.Hairline(p0.x, p1.x, p0.y, _theme.accent, 0.9f);

        float x           = p0.x + kPad * s;
        const float pulse = 0.65f + 0.35f * std::cos(static_cast<float>(ImGui::GetTime()) * 3.0f);
        brush.dl->AddCircleFilled(ImVec2(x + kDot * s, middle), kDot * s, Brush::Color(_theme.live, pulse), 20);
        x += (2.0f * kDot + kGap) * s;
        if (devices.microphone) {
            brush.Microphone(ImVec2(x + kIcon * 0.5f * s, middle), kIcon, text);
            x += (kIcon + kGap) * s;
        }
        if (devices.camera) {
            brush.Camera(ImVec2(x + kIcon * 0.5f * s, middle), kIcon, text);
            x += (kIcon + kGap) * s;
        }
        brush.Text(font, kSign, ImVec2(x, middle - size.y * 0.5f), text, _theme.recording);
    }
} // namespace Framework::Integrations::Client::UI
