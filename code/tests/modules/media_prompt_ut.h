/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// Windows only: ImGui comes from a Windows-only vcpkg port.

#include "integrations/client/ui/media_prompt.h"
#include "integrations/client/ui/plain_label.h"

#include <imgui.h>

#include <optional>
#include <string>

namespace MediaPromptTest {
    // A prompt of a mod's own, drawn with a stock ImGui button.
    struct Custom: Framework::Integrations::Client::UI::MediaPrompt {
        int questions  = 0;
        int indicators = 0;
        bool readySeen = false;
        bool eager     = false; // answers every frame, ready or not
        std::string resource;
        std::string server;
        std::string site;

        void DrawQuestion(const Question &question, bool ready) override {
            ++questions;
            readySeen = ready;
            resource  = question.resource;
            server    = question.server;
            site      = question.site;
            ImGui::SetCursorScreenPos(ImVec2(100.0f, 100.0f));
            if (ImGui::Button("Yes", ImVec2(200.0f, 100.0f)) || eager) {
                Answer(Framework::GUI::MediaAccessAnswer::Allow);
            }
        }
        void DrawIndicator(Framework::GUI::MediaDevices) override {
            ++indicators;
        }
    };

    struct Stage {
        ImGuiContext *context = nullptr;
        Framework::GUI::MediaAccess access;
        std::optional<bool> reply;

        Stage() {
            context        = ImGui::CreateContext();
            ImGuiIO &io    = ImGui::GetIO();
            io.DisplaySize = ImVec2(1280.0f, 720.0f);
            io.IniFilename = nullptr;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            io.Fonts->AddFontDefault();
            access.SetServer("127.0.0.1", 27015);
        }
        ~Stage() {
            ImGui::DestroyContext(context);
        }
        Stage(const Stage &)            = delete;
        Stage &operator=(const Stage &) = delete;

        void Ask(const std::string &resource = "owlpost", const std::string &origin = "fw://resources") {
            access.Request(1, resource, origin, {.microphone = true}, [this](bool allowed) {
                reply = allowed;
            });
        }
        void Frame(Framework::Integrations::Client::UI::MediaPrompt &prompt, float seconds = 0.1f, bool mayAsk = true) {
            prompt.Update(access, mayAsk, "Castle");
            ImGui::GetIO().DeltaTime = seconds;
            ImGui::NewFrame();
            prompt.Render();
            ImGui::Render();
        }
        void Click(Framework::Integrations::Client::UI::MediaPrompt &prompt, float x, float y) {
            ImGui::GetIO().AddMousePosEvent(x, y);
            Frame(prompt);
            ImGui::GetIO().AddMouseButtonEvent(0, true);
            Frame(prompt);
            ImGui::GetIO().AddMouseButtonEvent(0, false);
            Frame(prompt);
            Frame(prompt); // takes the answer
        }
    };
} // namespace MediaPromptTest

MODULE(media_prompt, {
    IT("refuses every page until a mod updates it", {
        MediaPromptTest::Stage stage;
        stage.Ask();
        EQUALS(stage.reply == false, true);
    });

    IT("asks with the stock look and takes a click on Allow", {
        MediaPromptTest::Stage stage;
        Framework::Integrations::Client::UI::MediaPrompt prompt;
        stage.Frame(prompt);
        EQUALS(prompt.IsAsking(), false);
        stage.Ask();
        for (int i = 0; i < 10; ++i) {
            stage.Frame(prompt);
        }
        EQUALS(prompt.IsAsking(), true);
        // The buttons are the panel's last row; Allow is the widest, on the left.
        for (float y = 360.0f; y < 560.0f && !stage.reply; y += 20.0f) {
            stage.Click(prompt, 480.0f, y);
        }
        EQUALS(stage.reply == true, true);
        EQUALS(prompt.IsAsking(), false);
    });

    IT("takes no answer before it was on screen for a moment", {
        MediaPromptTest::Stage stage;
        MediaPromptTest::Custom prompt;
        prompt.eager = true;
        stage.Frame(prompt);
        stage.Ask();
        for (int i = 0; i < 6; ++i) {
            stage.Frame(prompt);
        }
        prompt.Dismiss();
        stage.Frame(prompt);
        EQUALS(prompt.readySeen, false);
        EQUALS(stage.reply.has_value(), false);
        for (int i = 0; i < 4; ++i) {
            stage.Frame(prompt);
        }
        EQUALS(stage.reply == true, true);
    });

    IT("does not count a stalled frame as time on screen", {
        MediaPromptTest::Stage stage;
        MediaPromptTest::Custom prompt;
        stage.Frame(prompt);
        stage.Ask();
        stage.Frame(prompt, 5.0f);
        EQUALS(prompt.questions, 1);
        EQUALS(prompt.readySeen, false);
    });

    IT("lets a mod draw both parts itself, with ImGui's own widgets", {
        MediaPromptTest::Stage stage;
        MediaPromptTest::Custom prompt;
        stage.Frame(prompt);
        stage.Ask("owl\npost", "https://example.org");
        for (int i = 0; i < 10; ++i) {
            stage.Frame(prompt);
        }
        EQUALS(prompt.resource, std::string("owl post"));
        EQUALS(prompt.server, std::string("Castle"));
        EQUALS(prompt.site, std::string("https://example.org"));
        stage.Click(prompt, 600.0f, 500.0f);
        EQUALS(stage.reply.has_value(), false);
        stage.Click(prompt, 200.0f, 150.0f);
        EQUALS(stage.reply == true, true);

        EQUALS(prompt.indicators, 0);
        stage.access.SetCapture(1, "owl\npost", {.microphone = true});
        stage.Frame(prompt);
        EQUALS(prompt.indicators, 1);
        stage.access.SetCapture(1, "owl\npost", {});
        stage.Frame(prompt);
        EQUALS(prompt.indicators, 1);
    });

    IT("presses nothing on Enter or Space", {
        MediaPromptTest::Stage stage;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        MediaPromptTest::Custom prompt;
        stage.Frame(prompt);
        stage.Ask();
        for (int i = 0; i < 10; ++i) {
            stage.Frame(prompt);
        }
        for (const ImGuiKey key : {ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_Space}) {
            ImGui::GetIO().AddKeyEvent(key, true);
            stage.Frame(prompt);
            ImGui::GetIO().AddKeyEvent(key, false);
            stage.Frame(prompt);
            stage.Frame(prompt);
        }
        EQUALS(stage.reply.has_value(), false);
        prompt.Dismiss();
        stage.Frame(prompt);
        EQUALS(stage.reply == false, true);
    });

    IT("waits while the mod holds it back", {
        MediaPromptTest::Stage stage;
        MediaPromptTest::Custom prompt;
        stage.Frame(prompt, 0.1f, false);
        stage.Ask();
        stage.Frame(prompt, 0.1f, false);
        EQUALS(prompt.IsAsking(), false);
        EQUALS(prompt.questions, 0);
        EQUALS(stage.reply.has_value(), false);
        stage.Frame(prompt);
        EQUALS(prompt.questions, 1);
    });

    IT("keeps a name in any script, on one line and with nothing hidden", {
        EQUALS(Framework::Integrations::Client::UI::PlainLabel("B\xC3\xBCy\xC3\xBC"), std::string("B\xC3\xBCy\xC3\xBC"));
        EQUALS(Framework::Integrations::Client::UI::PlainLabel("  a\r\n\n b\t\xC2\xA0 c \xE3\x80\x80"), std::string("a b c"));
        EQUALS(Framework::Integrations::Client::UI::PlainLabel("a\xE2\x80\xAE"
                                                               "b\xE2\x80\x8B"
                                                               "c\xEF\xBB\xBF"),
            std::string("abc"));
        EQUALS(Framework::Integrations::Client::UI::PlainLabel("a\xFF"
                                                               "b\xC3"),
            std::string("ab"));
    });
});
