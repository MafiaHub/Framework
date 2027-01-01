/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "gui/media_access.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

struct ImFont;

namespace Framework::Integrations::Client::UI {
    // Asks the player when a server's page wants their microphone or camera, and shows a sign while one is on
    // (docs/media_permissions.md). Inert until a mod calls Update and Render: pages are refused until then.
    //
    // Restyle it with SetTheme. To draw it your own way, override DrawQuestion or DrawIndicator and return yours from
    // Instance::CreateMediaPrompt(). What keeps a server from answering for the player stays here: an answer counts
    // only once the question has been on screen for a moment, only for that question, and only from the mouse.
    class MediaPrompt {
      public:
        struct Question {
            uint32_t id = 0;
            std::string resource;
            std::string server; // its name, empty when it has none
            std::string site;   // where the page is from, when not the server's own
            GUI::MediaDevices devices;
        };

        // Colors are 0xRRGGBBAA. The defaults are the stock look.
        struct Theme {
            uint32_t backdrop    = 0x05070B9E; // over the game while it asks
            uint32_t panel       = 0x0F131BF7;
            uint32_t border      = 0xFFFFFF1E;
            uint32_t accent      = 0x5CA8FFFF; // lines, icons, the resource's name and the Allow button
            uint32_t accentHover = 0x85BEFFFF;
            uint32_t onAccent    = 0x0A1018FF;
            uint32_t text        = 0xEBEDF2FF;
            uint32_t textSoft    = 0xB4BAC8FF;
            uint32_t live        = 0xE25442FF; // the sign's dot and border

            // nullptr = the current font.
            ImFont *title  = nullptr;
            ImFont *body   = nullptr;
            ImFont *strong = nullptr;

            std::string recording = "Recording...";
            std::string settings  = "the settings"; // where the mod lets the player change an answer
        };

        MediaPrompt()                               = default;
        MediaPrompt(const MediaPrompt &)            = delete;
        MediaPrompt &operator=(const MediaPrompt &) = delete;
        virtual ~MediaPrompt()                      = default;

        // Call on the thread that calls Render: the theme is read there without a lock.
        void SetTheme(Theme theme) {
            _theme = std::move(theme);
        }

        // Each tick, on the main thread, once ImGui can draw. The question waits while |mayAsk| is false, such as
        // behind a loading screen. |serverName| is what the player knows the server by, or empty.
        void Update(GUI::MediaAccess &access, bool mayAsk, const std::string &serverName);

        // "Not now", for the mod's own key. A script that posts it only refuses itself.
        void Dismiss();

        // The question is up. Meanwhile hold back every web view and overlay, show the cursor, and give mouse
        // messages to ImGui and none to a page.
        bool IsAsking() const {
            return _asking;
        }

        // Inside an ImGui frame, after every other widget.
        void Render();

      protected:
        // Inside a window over the whole screen that takes the mouse and no keys, and is disabled until |ready|.
        // Widgets of your own go straight into it; call Answer from theirs.
        virtual void DrawQuestion(const Question &question, bool ready);
        // Each frame a page has one of |devices| on. Never leave it empty: once allowed, a page starts without asking.
        virtual void DrawIndicator(GUI::MediaDevices devices);

        // For the question being drawn. Ignored until it is ready.
        void Answer(GUI::MediaAccessAnswer answer);

        const Theme &GetTheme() const {
            return _theme;
        }

      private:
        Theme _theme;
        std::atomic<bool> _asking {false};
        std::atomic<uint32_t> _armed {0}; // the question that takes an answer by now

        // Between the main thread and the one that renders.
        std::mutex _mutex;
        std::optional<Question> _question;
        GUI::MediaDevices _inUse;
        std::optional<std::pair<uint32_t, GUI::MediaAccessAnswer>> _answer;

        // Main thread.
        bool _installed = false;

        // Render's own.
        uint32_t _drawn = 0;
        double _drawnAt = 0.0;
    };
} // namespace Framework::Integrations::Client::UI
