/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "gui/media_access.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace MediaAccessTest {
    inline constexpr Framework::GUI::MediaDevices kMicrophone {true, false};
    inline constexpr Framework::GUI::MediaDevices kCamera {false, true};
    inline constexpr Framework::GUI::MediaDevices kBoth {true, true};

    // A host with a prompt, and every reply in the order the pages got them.
    struct Host {
        Framework::GUI::MediaAccess access;
        std::vector<bool> replies;
        std::vector<int> reloaded;
        std::string asked; // the resource the prompt shows, empty when there is none
        int prompts = 0;

        explicit Host(const std::filesystem::path &path = {}) {
            if (!path.empty()) {
                access.SetStorePath(path);
            }
            access.SetOnPrompt([this](const Framework::GUI::MediaAccessRequest *request) {
                asked = request ? request->resource : "";
                prompts += request ? 1 : 0;
            });
            access.SetOnRevoked([this](int viewId) {
                reloaded.push_back(viewId);
            });
            access.SetServer("Play.Example.org", 27015);
        }

        void Request(const std::string &resource, Framework::GUI::MediaDevices devices, int viewId = 1) {
            access.Request(viewId, resource, "fw://resources", devices, [this](bool allowed) {
                replies.push_back(allowed);
            });
        }

        void Answer(Framework::GUI::MediaAccessAnswer answer) {
            access.Answer(access.GetPrompt()->id, answer);
        }
    };
} // namespace MediaAccessTest

MODULE(media_access, {
    const auto path = std::filesystem::temp_directory_path() / "fw_media_access_ut" / "media_permissions.json";
    std::filesystem::remove_all(path.parent_path());

    IT("asks once and saves the answer across runs", {
        {
            MediaAccessTest::Host host(path);
            host.Request("owlpost", MediaAccessTest::kMicrophone);
            EQUALS(host.replies.size(), 0);
            STREQUALS(host.asked.c_str(), "owlpost");
            host.Answer(Framework::GUI::MediaAccessAnswer::Allow);
            EQUALS(host.replies == std::vector<bool>({true}), true);
            EQUALS(host.asked.empty(), true);
        }
        MediaAccessTest::Host host(path);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.replies == std::vector<bool>({true}), true);
        EQUALS(host.prompts, 0);
        STREQUALS(host.access.GetGrants().front().server.c_str(), "play.example.org:27015");
    });

    IT("keeps an answer to its resource, its server and its device", {
        MediaAccessTest::Host host(path);
        host.Request("other", MediaAccessTest::kMicrophone);
        STREQUALS(host.asked.c_str(), "other");
        host.access.SetServer("play.example.org", 27016);
        EQUALS(host.replies == std::vector<bool>({false}), true);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        STREQUALS(host.asked.c_str(), "owlpost");

        host.access.SetServer("play.example.org", 27015);
        host.Request("owlpost", MediaAccessTest::kBoth);
        EQUALS(host.access.GetPrompt()->devices == MediaAccessTest::kCamera, true);
        host.Answer(Framework::GUI::MediaAccessAnswer::NotNow);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.replies == std::vector<bool>({false, false, false, true}), true);
    });

    IT("saves a block and never asks again", {
        const auto blocked = path.parent_path() / "blocked.json";
        {
            MediaAccessTest::Host host(blocked);
            host.Request("owlpost", MediaAccessTest::kMicrophone);
            host.Answer(Framework::GUI::MediaAccessAnswer::Block);
        }
        MediaAccessTest::Host host(blocked);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        host.Request("owlpost", MediaAccessTest::kBoth);
        EQUALS(host.replies == std::vector<bool>({false, false}), true);
        EQUALS(host.prompts, 0);
    });

    IT("holds a not now until the player leaves the server", {
        MediaAccessTest::Host host;
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        host.Answer(Framework::GUI::MediaAccessAnswer::NotNow);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.replies == std::vector<bool>({false, false}), true);
        EQUALS(host.prompts, 1);
        EQUALS(host.access.GetGrants().empty(), true);
        host.access.SetServer("play.example.org", 27015);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.prompts, 2);
    });

    IT("asks one question for pages that want the same, and the next after it", {
        MediaAccessTest::Host host;
        host.Request("owlpost", MediaAccessTest::kMicrophone, 1);
        host.Request("owlpost", MediaAccessTest::kMicrophone, 2);
        host.Request("duels", MediaAccessTest::kCamera, 3);
        EQUALS(host.prompts, 1);
        host.Answer(Framework::GUI::MediaAccessAnswer::Allow);
        EQUALS(host.replies == std::vector<bool>({true, true}), true);
        STREQUALS(host.asked.c_str(), "duels");
        host.Answer(Framework::GUI::MediaAccessAnswer::Block);
        EQUALS(host.replies == std::vector<bool>({true, true, false}), true);
        EQUALS(host.asked.empty(), true);
    });

    IT("withdraws a question when its page closes or the server is left", {
        MediaAccessTest::Host host;
        host.Request("owlpost", MediaAccessTest::kMicrophone, 7);
        host.access.CloseView(7);
        EQUALS(host.asked.empty(), true);
        host.Request("owlpost", MediaAccessTest::kMicrophone, 8);
        host.access.ClearServer();
        EQUALS(host.asked.empty(), true);
        EQUALS(host.replies == std::vector<bool>({false, false}), true);
    });

    IT("bounds what a page asking in a loop can queue", {
        MediaAccessTest::Host host;
        for (int i = 0; i < 100; ++i) {
            host.Request("owlpost", MediaAccessTest::kMicrophone);
            host.Request("spam" + std::to_string(i), MediaAccessTest::kMicrophone);
        }
        EQUALS(host.replies.size(), 68 + 93);
        EQUALS(host.prompts, 1);
    });

    IT("refuses without a prompt, a server or a resource", {
        MediaAccessTest::Host host;
        host.Request("", MediaAccessTest::kMicrophone);
        host.Request("owlpost", {});
        host.access.ClearServer();
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        host.access.SetServer("a", 1);
        host.access.SetOnPrompt(nullptr);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.replies == std::vector<bool>({false, false, false, false}), true);
    });

    IT("reloads only the pages using what the player takes back", {
        MediaAccessTest::Host host;
        host.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kBoth, Framework::GUI::MediaPermission::Allow);
        host.access.SetPermission("play.example.org:27015", "duels", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Allow);
        host.access.SetCapture(1, "owlpost", MediaAccessTest::kMicrophone);
        host.access.SetCapture(2, "owlpost", MediaAccessTest::kCamera);
        host.access.SetCapture(3, "duels", MediaAccessTest::kMicrophone);
        host.access.SetPermission("elsewhere:1", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Block);
        EQUALS(host.reloaded.empty(), true);
        host.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Ask);
        EQUALS(host.reloaded == std::vector<int>({1}), true);
        host.access.CloseView(1);
        EQUALS(host.access.GetCaptures().size(), 2);
    });

    IT("reloads a page whose capture starts after the player took it back", {
        MediaAccessTest::Host host;
        host.Request("owlpost", MediaAccessTest::kMicrophone, 4);
        host.Answer(Framework::GUI::MediaAccessAnswer::Allow);
        host.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Block);
        EQUALS(host.reloaded.empty(), true);
        host.access.SetCapture(4, "owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.reloaded == std::vector<int>({4}), true);
    });

    IT("asks anew when a device comes back in question", {
        MediaAccessTest::Host host;
        host.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Allow);
        host.Request("owlpost", MediaAccessTest::kBoth);
        const auto shown = host.access.GetPrompt()->id;
        host.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Ask);
        EQUALS(host.prompts, 2);
        host.access.Answer(shown, Framework::GUI::MediaAccessAnswer::Allow);
        EQUALS(host.replies.empty(), true);
        EQUALS(host.access.GetPrompt()->devices == MediaAccessTest::kBoth, true);
        host.Answer(Framework::GUI::MediaAccessAnswer::Allow);
        EQUALS(host.replies == std::vector<bool>({true}), true);
    });

    IT("keeps what another client saved meanwhile", {
        const auto shared = path.parent_path() / "shared.json";
        MediaAccessTest::Host first(shared);
        first.Request("owlpost", MediaAccessTest::kMicrophone);
        first.Answer(Framework::GUI::MediaAccessAnswer::Allow);
        MediaAccessTest::Host second(shared);
        second.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Block);
        first.Request("duels", MediaAccessTest::kCamera);
        first.Answer(Framework::GUI::MediaAccessAnswer::Allow);
        // What the other client decided is for the next start, not for this session.
        first.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(first.replies == std::vector<bool>({true, true, true}), true);

        MediaAccessTest::Host next(shared);
        EQUALS(next.access.GetGrants().size(), 2);
        next.Request("owlpost", MediaAccessTest::kMicrophone);
        next.Request("duels", MediaAccessTest::kCamera);
        EQUALS(next.replies == std::vector<bool>({false, true}), true);
    });

    IT("keeps the answers of the session when they cannot be saved", {
        // A directory where the file goes.
        const auto taken = path.parent_path() / "taken.json";
        std::filesystem::create_directories(taken / "in_it");
        MediaAccessTest::Host host(taken);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        host.Answer(Framework::GUI::MediaAccessAnswer::Allow);
        host.Request("duels", MediaAccessTest::kMicrophone);
        host.Answer(Framework::GUI::MediaAccessAnswer::Block);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.replies == std::vector<bool>({true, false, true}), true);

        // Nor are they lost once saving works again.
        std::filesystem::remove_all(taken);
        std::ofstream(taken) << R"({"permissions": [{"server": "play.example.org:27015", "resource": "duels", "microphone": "allow"}]})";
        host.access.SetPermission("play.example.org:27015", "other", MediaAccessTest::kCamera, Framework::GUI::MediaPermission::Block);
        host.Request("duels", MediaAccessTest::kMicrophone);
        EQUALS(host.replies.back(), false);
        MediaAccessTest::Host next(taken);
        next.Request("owlpost", MediaAccessTest::kMicrophone);
        next.Request("duels", MediaAccessTest::kMicrophone);
        next.Request("other", MediaAccessTest::kCamera);
        EQUALS(next.replies == std::vector<bool>({true, false, false}), true);
    });

    IT("loses no answer when two clients save at once", {
        const auto shared = path.parent_path() / "at_once.json";
        const auto save   = [&shared](const std::string &client) {
            Framework::GUI::MediaAccess access;
            access.SetStorePath(shared);
            for (int i = 0; i < 25; ++i) {
                access.SetPermission("a:1", client + std::to_string(i), MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Block);
            }
        };
        std::thread other(save, "one");
        save("two");
        other.join();
        Framework::GUI::MediaAccess access;
        access.SetStorePath(shared);
        EQUALS(access.GetGrants().size(), 50);
    });

    IT("lets settings answer the question, and undo a not now", {
        MediaAccessTest::Host host;
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        host.Answer(Framework::GUI::MediaAccessAnswer::NotNow);
        host.access.SetPermission("play.example.org:27015", "owlpost", MediaAccessTest::kMicrophone, Framework::GUI::MediaPermission::Allow);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        const auto &grant = host.access.GetGrants().front();
        host.access.SetPermission(grant.server, grant.resource, MediaAccessTest::kBoth, Framework::GUI::MediaPermission::Ask);
        EQUALS(host.access.GetGrants().empty(), true);
        host.Request("owlpost", MediaAccessTest::kMicrophone);
        EQUALS(host.replies == std::vector<bool>({false, true}), true);
        EQUALS(host.prompts, 2);
    });

    IT("starts over from a file it cannot read, and skips entries it cannot", {
        const auto bad = path.parent_path() / "bad.json";
        std::ofstream(bad) << "{ not json";
        {
            MediaAccessTest::Host host(bad);
            EQUALS(host.access.GetGrants().empty(), true);
        }
        std::ofstream(bad, std::ios::trunc) << R"({"permissions": [1, {"server": "a:1"}, {"server": "a:1", "resource": "r", "microphone": "maybe"}, {"server": "a:1", "resource": "r", "camera": "block"}]})";
        MediaAccessTest::Host host(bad);
        EQUALS(host.access.GetGrants().size(), 1);
        EQUALS(host.access.GetGrants().front().camera == Framework::GUI::MediaPermission::Block, true);
        EQUALS(host.access.GetGrants().front().microphone == Framework::GUI::MediaPermission::Ask, true);
    });

    std::filesystem::remove_all(path.parent_path());
});
