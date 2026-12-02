/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>

struct ImDrawList;
struct ImFont;
struct ImGuiInputTextCallbackData;

namespace Framework::Integrations::Client::UI {
    // In-game chat overlay (top-left): a fading backlog and a single-line input. Pure UI — the owner
    // supplies the send path via SetSubmitHandler and drives Render/OpenInput/session itself.
    class ChatBox final {
      public:
        // Screen-space rectangles of one frame's layout, handed to Theme::drawPanel.
        struct Rect {
            float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
        };
        struct PanelLayout {
            Rect window;
            Rect log;   // the scrolling backlog; its scrollbar runs down the right edge while typing
            Rect input; // the input row's frame, reserved while idle too
            bool typing = false;
        };

        // Look of the overlay. Colors are 0xRRGGBBAA taken as written (alpha 0 is transparent,
        // unlike AddMessage's color). The defaults are the stock look.
        struct Theme {
            float width    = 440.0f;
            float height   = 264.0f;
            float margin   = 18.0f;
            float paddingX = 14.0f;
            float paddingY = 12.0f;

            uint32_t author = 0x5CA8FFFF; // sender handle
            uint32_t text   = 0xE0E3EDFF; // message body
            uint32_t notice = 0xFAD673FF; // server/system line
            uint32_t stamp  = 0xFFFFFF57; // timestamp

            uint32_t inputBg        = 0xFFFFFF10;
            uint32_t inputBgActive  = 0xFFFFFF1E; // hovered or focused
            uint32_t inputText      = 0xEBEDF2FF;
            uint32_t scrollbar      = 0xFFFFFF26;
            uint32_t scrollbarHover = 0xFFFFFF46;
            float scrollbarSize     = 9.0f; // shown only while typing
            float inputRounding     = 5.0f;
            std::string inputHint   = "Press Enter to send, Up/Down for history, Esc to cancel";

            // nullptr = the current font; fontSize 0 = its current size.
            ImFont *font   = nullptr;
            float fontSize = 0.0f;

            // Draws the panel behind the text; empty = the stock slab.
            std::function<void(ImDrawList *, const PanelLayout &)> drawPanel;
        };

        // Call on the thread that calls Render: the theme is read there without a lock.
        void SetTheme(Theme theme) {
            _theme = std::move(theme);
        }

        // author empty = notice line; color packed 0xRRGGBBAA on the body (0 = theme default).
        void AddMessage(const std::string &author, const std::string &text, uint32_t color = 0);

        // Invoked with the line when the user presses Enter.
        void SetSubmitHandler(std::function<void(const std::string &)> handler) {
            _submit = std::move(handler);
        }

        // Begin/stop typing. CloseInput(true) submits the current buffer.
        void OpenInput();
        void CloseInput(bool send);

        bool IsInputActive() const {
            return _inputActive;
        }

        void SetVisible(bool visible) {
            _visible = visible;
        }
        bool IsVisible() const {
            return _visible;
        }

        // Gate on the session lifecycle; clears the log + input when leaving.
        void SetSessionActive(bool active);
        bool IsSessionActive() const {
            return _sessionActive;
        }

        // Draw the overlay (call from inside the ImGui widget pass).
        void Render();

      private:
        struct Line {
            std::string author;  // sender handle; empty = notice line
            std::string text;    // message body
            uint32_t color = 0;  // packed 0xRRGGBBAA for the body; 0 = theme default
            std::string stamp;   // "HH:MM" wall-clock, shown dimmed
            double time  = 0.0;  // ImGui::GetTime() when added, for idle fade-out
            float height = 0.0f; // last rendered height, including spacing, while input is open
        };

        // Line::time of a message added before ImGui had a context; Render gives it the time it is first drawn.
        static constexpr double kUnstamped = -1.0;

        void Submit();

        // Up/Down recall of sent lines (ImGui CallbackHistory).
        static int TextEditCallbackStub(ImGuiInputTextCallbackData *data);
        int TextEditCallback(ImGuiInputTextCallbackData *data);

        std::function<void(const std::string &)> _submit;
        Theme _theme;

        std::deque<Line> _messages;
        char _inputBuf[256]  = "";
        bool _inputActive    = false;
        bool _focusInput     = false;
        bool _scrollToBottom = false;
        bool _sessionActive  = false;
        bool _visible        = true;
        float _removedHeight = 0.0f; // compensate the viewport when old lines leave the backlog

        std::deque<std::string> _history; // sent lines, oldest at front
        int _historyPos = -1;             // -1: editing new line; else index into _history for recall

        static constexpr size_t kMaxMessages = 100;
        static constexpr size_t kMaxHistory  = 50;
    };
} // namespace Framework::Integrations::Client::UI
