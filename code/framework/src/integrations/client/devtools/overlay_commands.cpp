/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "../instance.h"
#include "../ui/nametag_notes.h"
#include "client_commands.h"

#include <devtools/dev_server.h>
#include <external/imgui/widgets/nametag.h>
#include <gui/manager.h>
#include <gui/view.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace Framework::Integrations::Client {
    namespace {
        nlohmann::json ViewJson(const Framework::GUI::View &view) {
            nlohmann::json url     = nullptr;
            nlohmann::json loading = nullptr;
            if (const auto browser = view.GetBrowser()) {
                loading = browser->IsLoading();
                if (const auto frame = browser->GetMainFrame()) {
                    url = frame->GetURL().ToString();
                }
            }
            const auto position = view.GetPosition();
            return {{"id", view.GetId()}, {"url", std::move(url)}, {"loading", std::move(loading)}, {"created", view.IsCreated()}, {"visible", view.ShouldDisplay()}, {"onScreen", view.IsOnScreen()}, {"focused", view.HasFocus()}, {"typing", view.HasTextInputFocus()},
                {"offscreen", view.IsOffscreen()}, {"muted", view.IsAudioMuted()}, {"zIndex", view.GetZIndex()}, {"position", {position.x, position.y}}};
        }

        // The web manager is there from the start, and views once the mod initialized it.
        Framework::GUI::View &ViewOf(const Instance &instance, int id) {
            auto *web  = instance.GetWebManager();
            auto *view = web != nullptr ? web->GetView(id) : nullptr;
            if (view == nullptr) {
                throw Framework::Devtools::CommandError("no web view has that id; overlay.cef.views lists them");
            }
            return *view;
        }

        nlohmann::json Nametags() {
            using View = Framework::External::ImGUI::Widgets::NameTagView;
            return {{"show", View::showTags}, {"showHealth", View::showHealth}, {"showOwn", View::showSelf}, {"labels", !UI::Nametags::Notes().Empty()}};
        }

        nlohmann::json ChatJson(const UI::ChatBox &chat) {
            return {{"visible", chat.IsVisible()}, {"typing", chat.IsInputActive()}, {"inSession", chat.IsSessionActive()}};
        }
    } // namespace

    void RegisterOverlayCommands(Framework::Devtools::Registry &registry, Instance &instance) {
        using Framework::Devtools::Affinity;
        using Framework::Devtools::Effect;

        if (auto *web = instance.GetWebManager()) {
            web->SetRemoteDebuggingPort(Framework::Devtools::FreeLocalPort());
        }

        registry.Add(
            {"overlay.state", "Who has the player's input and what is drawn over the game: whether keys type into text (`textInput`) or drive the game (`gameInput`), the chat box, and the web views' count, viewport and whether the game holds them off screen (`suppressed`).",
                Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [&instance](const nlohmann::json &) -> nlohmann::json {
                    nlohmann::json web = nullptr;
                    if (const auto *manager = instance.GetWebManager(); manager != nullptr && manager->IsInitialized()) {
                        const auto viewport = manager->GetViewportConfiguration();
                        web = {{"views", manager->GetAllViews().size()}, {"focused", manager->IsAnyViewFocused()}, {"typing", manager->IsAnyViewTextInputFocused()}, {"suppressed", manager->IsCompositingSuppressed()}, {"viewport", {viewport.width, viewport.height}}};
                    }
                    return {{"textInput", instance.IsTextInputActive()}, {"gameInput", instance.IsLocalInputAvailable()}, {"chat", ChatJson(instance.GetChatBox())}, {"web", std::move(web)}, {"imgui", instance.GetImGUI() != nullptr && instance.GetImGUI()->IsInitialized()}};
                }});
        registry.Add({"overlay.set", "Show or hide the chat box (`chatVisible`), or begin or cancel typing in it (`chatTyping`).", Framework::Devtools::ObjectSchema({{"chatVisible", {{"type", "boolean"}}}, {"chatTyping", {{"type", "boolean"}}}}), Affinity::Tick, Effect::Changes,
            [&instance](const nlohmann::json &params) {
                UI::ChatBox &chat = instance.GetChatBox();
                if (params.contains("chatVisible")) {
                    chat.SetVisible(params.at("chatVisible").get<bool>());
                }
                if (params.contains("chatTyping")) {
                    params.at("chatTyping").get<bool>() ? chat.OpenInput() : chat.CloseInput(false);
                }
                return ChatJson(chat);
            }});
        registry.Add({"overlay.cef.views", "The web views: id, URL, whether each is shown (`visible` asked for, `onScreen` really), focused, typed into, muted, painted only for the game (`offscreen`), and its place. script.eval cannot reach a page: overlay.cef.devtools can.",
            Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [&instance](const nlohmann::json &) -> nlohmann::json {
                nlohmann::json views = nlohmann::json::array();
                if (const auto *manager = instance.GetWebManager()) {
                    for (const Framework::GUI::View *view : manager->GetAllViews()) {
                        views.push_back(ViewJson(*view));
                    }
                }
                return {{"views", std::move(views)}};
            }});
        registry.Add({"overlay.cef.media", "Pages and the player's microphone and camera: the question waiting for the player (`asking`, null when none), the views using a device now, and the saved answers.", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads,
            [&instance](const nlohmann::json &) -> nlohmann::json {
                nlohmann::json asking     = nullptr;
                nlohmann::json captures   = nlohmann::json::array();
                nlohmann::json saved      = nlohmann::json::array();
                constexpr auto permission = [](Framework::GUI::MediaPermission value) {
                    return value == Framework::GUI::MediaPermission::Allow ? "allow" : value == Framework::GUI::MediaPermission::Block ? "block" : "ask";
                };
                if (auto *manager = instance.GetWebManager()) {
                    const auto &access = manager->GetMediaAccess();
                    if (const auto *request = access.GetPrompt()) {
                        asking = {{"resource", request->resource}, {"origin", request->origin}, {"microphone", request->devices.microphone}, {"camera", request->devices.camera}};
                    }
                    for (const auto &capture : access.GetCaptures()) {
                        captures.push_back({{"view", capture.viewId}, {"resource", capture.resource}, {"microphone", capture.devices.microphone}, {"camera", capture.devices.camera}});
                    }
                    for (const auto &grant : access.GetGrants()) {
                        saved.push_back({{"server", grant.server}, {"resource", grant.resource}, {"microphone", permission(grant.microphone)}, {"camera", permission(grant.camera)}});
                    }
                }
                return {{"asking", std::move(asking)}, {"captures", std::move(captures)}, {"saved", std::move(saved)}};
            }});
        registry.Add({"overlay.cef.view.set", "Show or hide a web view (`visible`), or give or take its keyboard focus (`focused`).",
            Framework::Devtools::ObjectSchema({{"id", {{"type", "integer"}}}, {"visible", {{"type", "boolean"}}}, {"focused", {{"type", "boolean"}}}}, {"id"}), Affinity::Tick, Effect::Changes, [&instance](const nlohmann::json &params) {
                Framework::GUI::View &view = ViewOf(instance, params.at("id").get<int>());
                if (params.contains("visible")) {
                    view.Display(params.at("visible").get<bool>());
                }
                if (params.contains("focused")) {
                    view.Focus(params.at("focused").get<bool>());
                }
                return ViewJson(view);
            }});
        registry.Add({"overlay.cef.devtools", "Where Chromium's own devtools answer (`url` lists the pages, each with a websocket for the DevTools protocol): the DOM, console and network of a web view. Null before the mod starts the browser.", Framework::Devtools::ObjectSchema(),
            Affinity::Tick, Effect::Reads, [&instance](const nlohmann::json &) -> nlohmann::json {
                const auto *manager = instance.GetWebManager();
                if (manager == nullptr || !manager->IsInitialized() || manager->GetRemoteDebuggingPort() == 0) {
                    return {{"url", nullptr}};
                }
                return {{"url", "http://127.0.0.1:" + std::to_string(manager->GetRemoteDebuggingPort()) + "/json/list"}};
            }});

        registry.Add({"nametag.state", "What this player sees of name tags: whether they are drawn, with a health bar, their own too, and whether a script hung a label on one.", Framework::Devtools::ObjectSchema(), Affinity::Tick, Effect::Reads, [](const nlohmann::json &) {
                          return Nametags();
                      }});
        registry.Add({"nametag.set", "Change what this player sees of name tags; what is left out stays.", Framework::Devtools::ObjectSchema({{"show", {{"type", "boolean"}}}, {"showHealth", {{"type", "boolean"}}}, {"showOwn", {{"type", "boolean"}}}}), Affinity::Tick,
            Effect::Changes, [](const nlohmann::json &params) {
                using View       = Framework::External::ImGUI::Widgets::NameTagView;
                View::showTags   = params.value("show", View::showTags);
                View::showHealth = params.value("showHealth", View::showHealth);
                View::showSelf   = params.value("showOwn", View::showSelf);
                return Nametags();
            }});
    }
} // namespace Framework::Integrations::Client
