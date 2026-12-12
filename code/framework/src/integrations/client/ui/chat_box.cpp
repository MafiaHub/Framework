/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "chat_box.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace Framework::Integrations::Client::UI {
    namespace {
        // Idle lines stay solid for kFadeDelay seconds, then fade out over kFadeFade seconds.
        constexpr double kFadeDelay = 12.0;
        constexpr double kFadeFade  = 2.0;

        constexpr float kInputPadY = 6.0f; // the input frame's vertical padding

        ImVec4 WithAlpha(ImVec4 c, float a) {
            c.w *= a;
            return c;
        }

        // Unpack 0xRRGGBBAA; a zero alpha byte reads as opaque so a bare 0xRRGGBB still shows.
        ImVec4 FromPacked(uint32_t c) {
            const float r     = static_cast<float>((c >> 24) & 0xFF) / 255.0f;
            const float g     = static_cast<float>((c >> 16) & 0xFF) / 255.0f;
            const float b     = static_cast<float>((c >> 8) & 0xFF) / 255.0f;
            const uint32_t a8 = c & 0xFF;
            const float a     = (a8 == 0) ? 1.0f : static_cast<float>(a8) / 255.0f;
            return ImVec4(r, g, b, a);
        }

        // A theme color: 0xRRGGBBAA exactly as written.
        ImVec4 FromRgba(uint32_t c) {
            return ImVec4(static_cast<float>((c >> 24) & 0xFF) / 255.0f, static_cast<float>((c >> 16) & 0xFF) / 255.0f, static_cast<float>((c >> 8) & 0xFF) / 255.0f, static_cast<float>(c & 0xFF) / 255.0f);
        }

        void DrawStockPanel(ImDrawList *dl, const ChatBox::PanelLayout &layout) {
            const bool typing = layout.typing;
            const ImVec2 p0(layout.window.x0, layout.window.y0);
            const ImVec2 p1(layout.window.x1, layout.window.y1);
            const int a8 = typing ? 239 : 117;
            dl->AddRectFilled(p0, p1, IM_COL32(18, 19, 26, a8), 8.0f);
            dl->AddRect(p0, p1, IM_COL32(255, 255, 255, typing ? 40 : 18), 8.0f, 0, 1.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + 3.0f, p1.y), IM_COL32(92, 168, 255, a8), 8.0f, ImDrawFlags_RoundCornersLeft);
        }

        // "HH:MM  name: body" (stamp dim, name accented, body in color or theme); empty author = a
        // notice line. alpha drives the idle fade.
        void DrawLine(const ChatBox::Theme &theme, const std::string &author, const std::string &text, uint32_t color, const std::string &stamp, float alpha) {
            if (!stamp.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(FromRgba(theme.stamp), alpha));
                ImGui::TextUnformatted(stamp.c_str());
                ImGui::PopStyleColor();
                ImGui::SameLine(0.0f, 8.0f);
            }

            if (!author.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(FromRgba(theme.author), alpha));
                ImGui::TextUnformatted(author.c_str());
                ImGui::PopStyleColor();
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(FromRgba(theme.text), alpha));
                ImGui::TextUnformatted(": ");
                ImGui::PopStyleColor();
                ImGui::SameLine(0.0f, 0.0f);
                const ImVec4 body = (color != 0) ? FromPacked(color) : FromRgba(theme.text);
                ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(body, alpha));
                ImGui::TextWrapped("%s", text.c_str());
                ImGui::PopStyleColor();
            }
            else {
                const ImVec4 body = (color != 0) ? FromPacked(color) : FromRgba(theme.notice);
                ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(body, alpha));
                ImGui::TextWrapped("%s", text.c_str());
                ImGui::PopStyleColor();
            }
        }
    } // namespace

    void ChatBox::AddMessage(const std::string &author, const std::string &text, uint32_t color) {
        if (text.empty()) {
            return;
        }
        char stamp[8] = "";
        std::time_t t = std::time(nullptr);
        std::tm lt {};
        if (localtime_s(&lt, &t) == 0) {
            std::snprintf(stamp, sizeof(stamp), "%02d:%02d", lt.tm_hour, lt.tm_min);
        }
        // A message can arrive before the renderer creates the ImGui context (the connect handshake); Render stamps it.
        _messages.push_back({author, text, color, stamp, ImGui::GetCurrentContext() ? ImGui::GetTime() : kUnstamped});
        while (_messages.size() > kMaxMessages) {
            if (_inputActive) {
                _removedHeight += _messages.front().height;
            }
            _messages.pop_front();
        }
    }

    void ChatBox::OpenInput() {
        if (!_sessionActive || _inputActive) {
            return;
        }
        _inputActive    = true;
        _focusInput     = true;
        _inputBuf[0]    = '\0';
        _historyPos     = -1;
        _scrollToBottom = true;
        _removedHeight  = 0.0f;
    }

    void ChatBox::CloseInput(bool send) {
        if (send) {
            Submit();
        }
        _inputActive    = false;
        _inputBuf[0]    = '\0';
        _scrollToBottom = true;
    }

    void ChatBox::Submit() {
        std::string text = _inputBuf;
        const auto first = text.find_first_not_of(" \t");
        if (first == std::string::npos) {
            return;
        }
        const auto last = text.find_last_not_of(" \t");
        text            = text.substr(first, last - first + 1);
        if (text.empty()) {
            return;
        }
        // Record for recall, skipping an immediate repeat.
        if (_history.empty() || _history.back() != text) {
            _history.push_back(text);
            while (_history.size() > kMaxHistory) {
                _history.pop_front();
            }
        }
        if (_submit) {
            _submit(text);
        }
    }

    int ChatBox::TextEditCallbackStub(ImGuiInputTextCallbackData *data) {
        return static_cast<ChatBox *>(data->UserData)->TextEditCallback(data);
    }

    int ChatBox::TextEditCallback(ImGuiInputTextCallbackData *data) {
        if (data->EventFlag != ImGuiInputTextFlags_CallbackHistory || _history.empty()) {
            return 0;
        }
        const int prev = _historyPos;
        if (data->EventKey == ImGuiKey_UpArrow) {
            if (_historyPos == -1) {
                _historyPos = static_cast<int>(_history.size()) - 1;
            }
            else if (_historyPos > 0) {
                _historyPos--;
            }
        }
        else if (data->EventKey == ImGuiKey_DownArrow) {
            if (_historyPos != -1 && ++_historyPos >= static_cast<int>(_history.size())) {
                _historyPos = -1; // past newest -> empty line
            }
        }
        if (prev != _historyPos) {
            const char *replace = (_historyPos >= 0) ? _history[_historyPos].c_str() : "";
            data->DeleteChars(0, data->BufTextLen);
            data->InsertChars(0, replace);
        }
        return 0;
    }

    void ChatBox::SetSessionActive(bool active) {
        _sessionActive = active;
        if (!active) {
            _inputActive = false;
            _inputBuf[0] = '\0';
            _messages.clear();
            _removedHeight  = 0.0f;
            _scrollToBottom = true;
        }
    }

    void ChatBox::Render() {
        if (!_sessionActive) {
            return;
        }
        const bool typing = _inputActive;
        const double now  = ImGui::GetTime();
        for (auto &m : _messages) {
            if (m.time == kUnstamped) {
                m.time = now;
            }
        }

        // When idle, suppress the whole window once every line has faded.
        if (!typing) {
            bool anyVisible = false;
            for (const auto &m : _messages) {
                if (now - m.time < kFadeDelay + kFadeFade) {
                    anyVisible = true;
                    break;
                }
            }
            if (!anyVisible) {
                return;
            }
        }

        ImGui::SetNextWindowPos(ImVec2(_theme.margin, _theme.margin), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(_theme.width, _theme.height), ImGuiCond_Always);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(_theme.paddingX, _theme.paddingY));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 5.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, _theme.scrollbarSize);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, _theme.scrollbarSize * 0.5f);

        ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing
                                 | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBackground;
        if (!typing) {
            flags |= ImGuiWindowFlags_NoInputs; // log-only: clicks pass through to the game
        }

        // Decided once: a submit handler may call SetTheme before the matching pop.
        const bool pushFont = _theme.font || _theme.fontSize > 0.0f;
        if (pushFont) {
            ImGui::PushFont(_theme.font, _theme.fontSize);
        }
        if (ImGui::Begin("##fw_chat", nullptr, flags)) {
            ImDrawList *dl  = ImGui::GetWindowDrawList();
            const ImVec2 p0 = ImGui::GetWindowPos();
            const ImVec2 p1 = ImVec2(p0.x + ImGui::GetWindowSize().x, p0.y + ImGui::GetWindowSize().y);

            // Reserved while idle too, so opening the input does not move the lines above it.
            const float inputHeight = ImGui::GetTextLineHeight() + kInputPadY * 2.0f;
            const float footer      = inputHeight + ImGui::GetStyle().ItemSpacing.y * 2.0f;

            PanelLayout layout;
            layout.window = {p0.x, p0.y, p1.x, p1.y};
            layout.log    = {p0.x + _theme.paddingX, p0.y + _theme.paddingY, p1.x - _theme.paddingX, p1.y - _theme.paddingY - footer};
            layout.input  = {layout.log.x0, p1.y - _theme.paddingY - inputHeight, layout.log.x1, p1.y - _theme.paddingY};
            layout.typing = typing;
            if (_theme.drawPanel) {
                _theme.drawPanel(dl, layout);
            }
            else {
                DrawStockPanel(dl, layout);
            }

            ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, FromRgba(_theme.scrollbar));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, FromRgba(_theme.scrollbarHover));
            // The cursor stays hidden while typing, so the wheel scrolls the open chat wherever it points, as
            // Page Up/Page Down do; ImGui's own wheel scrolling, which follows the cursor, stays off.
            // The scrollbar's width is kept out of the text in every state, so opening the input
            // never rewraps a line: idle, or with nothing to scroll, the log is narrowed by it
            // instead. Whether the backlog overflows comes from last frame's line heights.
            float backlog = 0.0f;
            for (const auto &m : _messages) {
                backlog += m.height;
            }
            const bool scrollbar = typing && backlog > layout.log.y1 - layout.log.y0;
            ImGui::BeginChild("##fw_chat_log", ImVec2(scrollbar ? 0.0f : -_theme.scrollbarSize, -footer), false, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse | (scrollbar ? ImGuiWindowFlags_AlwaysVerticalScrollbar : ImGuiWindowFlags_NoScrollbar));
            float scrollDelta = 0.0f;
            if (typing) {
                const float page       = ImGui::GetContentRegionAvail().y;
                const bool chatFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
                if (chatFocused && ImGui::IsKeyPressed(ImGuiKey_PageUp)) {
                    scrollDelta -= page;
                }
                if (chatFocused && ImGui::IsKeyPressed(ImGuiKey_PageDown)) {
                    scrollDelta += page;
                }
                if (chatFocused) {
                    scrollDelta -= ImGui::GetIO().MouseWheel * ImGui::GetTextLineHeightWithSpacing() * 3.0f;
                }
            }

            const float scrollY = ImGui::GetScrollY();
            const bool atBottom = scrollY >= ImGui::GetScrollMaxY() - 1.0f;
            // Lines sit on the bottom of the log, the newest nearest the input, idle or typing alike.
            // Heights are last frame's; a new line settles a frame later.
            float shown = 0.0f;
            for (const auto &m : _messages) {
                if (typing || now - m.time <= kFadeDelay + kFadeFade) {
                    shown += m.height;
                }
            }
            // A Dummy, not SetCursorPos: moving the cursor with no item after it (an empty log) is
            // an error since ImGui 1.89.
            if (const float gap = ImGui::GetContentRegionAvail().y - shown; gap > 0.0f) {
                ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, gap - ImGui::GetStyle().ItemSpacing.y)));
            }
            for (auto &m : _messages) {
                float alpha = 1.0f;
                if (!typing) {
                    const double age = now - m.time;
                    if (age > kFadeDelay + kFadeFade) {
                        continue;
                    }
                    if (age > kFadeDelay) {
                        alpha = 1.0f - static_cast<float>((age - kFadeDelay) / kFadeFade);
                    }
                }
                const float lineStart = ImGui::GetCursorPosY();
                DrawLine(_theme, m.author, m.text, m.color, m.stamp, alpha);
                m.height = ImGui::GetCursorPosY() - lineStart;
            }
            // Explicit scrolling wins over following new messages, even when starting at the bottom.
            if (scrollDelta != 0.0f) {
                ImGui::SetScrollY(std::clamp(scrollY - _removedHeight + scrollDelta, 0.0f, ImGui::GetScrollMaxY()));
            }
            else if (_scrollToBottom || atBottom || !typing) {
                ImGui::SetScrollHereY(1.0f);
            }
            else if (_removedHeight > 0.0f) {
                ImGui::SetScrollY(std::max(0.0f, scrollY - _removedHeight));
            }
            _scrollToBottom = false;
            _removedHeight  = 0.0f;
            ImGui::EndChild();
            ImGui::PopStyleColor(4);

            if (typing) {
                ImGui::Spacing();
                if (_focusInput) {
                    ImGui::SetKeyboardFocusHere();
                    _focusInput = false;
                }
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, _theme.inputRounding);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f, kInputPadY));
                ImGui::PushStyleColor(ImGuiCol_FrameBg, FromRgba(_theme.inputBg));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, FromRgba(_theme.inputBgActive));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, FromRgba(_theme.inputBgActive));
                ImGui::PushStyleColor(ImGuiCol_Text, FromRgba(_theme.inputText));
                ImGui::PushItemWidth(-1.0f);
                const ImGuiInputTextFlags inputFlags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory;
                if (ImGui::InputTextWithHint("##fw_chat_input", _theme.inputHint.c_str(), _inputBuf, sizeof(_inputBuf), inputFlags, &ChatBox::TextEditCallbackStub, this)) {
                    CloseInput(true);
                }
                ImGui::PopItemWidth();
                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar(2);
                if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                    CloseInput(false);
                }
            }
        }
        ImGui::End();
        if (pushFont) {
            ImGui::PopFont();
        }

        ImGui::PopStyleVar(5);
    }
} // namespace Framework::Integrations::Client::UI
