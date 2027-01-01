/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <function2/function2.hpp>

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Framework::GUI {
    struct MediaDevices {
        bool microphone = false;
        bool camera     = false;

        bool Any() const {
            return microphone || camera;
        }
        bool operator==(const MediaDevices &) const = default;
    };

    enum class MediaPermission : uint8_t {
        Ask,
        Allow,
        Block,
    };

    enum class MediaAccessAnswer : uint8_t {
        Allow,  // saved
        Block,  // saved
        NotNow, // no until the player leaves the server; not saved
    };

    // What the player decided for one resource of one server.
    struct MediaGrant {
        std::string server; // "host:port"
        std::string resource;
        MediaPermission microphone = MediaPermission::Ask;
        MediaPermission camera     = MediaPermission::Ask;
    };

    // A question for the player: only the devices they have not decided on yet.
    struct MediaAccessRequest {
        uint32_t id = 0; // another one once the devices change: an answer is only for what was shown
        std::string server;
        std::string resource;
        std::string origin; // of the page that asks; a resource's own pages are all on fw://resources
        MediaDevices devices;
    };

    struct MediaCapture {
        int viewId = 0;
        std::string resource;
        MediaDevices devices;

        bool operator==(const MediaCapture &) const = default;
    };

    // Which resources' pages may use the player's microphone and camera (navigator.mediaDevices.getUserMedia).
    // The player is asked the first time, and the answer is saved per server and resource: every resource's pages
    // share one origin, so the origin cannot tell them apart. Screen capture is never offered.
    // Without a prompt nobody can be asked, and what is not allowed already is refused. Main thread only.
    class MediaAccess final {
      public:
        using Reply     = fu2::unique_function<void(bool allowed)>;
        using OnPrompt  = fu2::function<void(const MediaAccessRequest *request)>;
        using OnRevoked = fu2::function<void(int viewId)>;

        // Loads the answers saved at |path| and saves the next ones there. Without one they last as long as the process.
        void SetStorePath(const std::filesystem::path &path);

        // The host's prompt: called with the question to show, or null when none is left. Answer it with Answer().
        void SetOnPrompt(OnPrompt callback);
        void Answer(uint32_t requestId, MediaAccessAnswer answer);
        const MediaAccessRequest *GetPrompt() const;

        // The server whose resources ask, or empty outside of one, where every page is refused.
        void SetServer(const std::string &host, int port);
        void ClearServer();
        // As MediaGrant::server has it.
        const std::string &GetServer() const {
            return _server;
        }

        // Settings: what the player decided, and changing it. A page that is using a device it loses is reloaded.
        const std::vector<MediaGrant> &GetGrants() const {
            return _grants;
        }
        void SetPermission(const std::string &server, const std::string &resource, MediaDevices devices, MediaPermission permission);

        // The pages using a device right now, for the host's indicator.
        const std::vector<MediaCapture> &GetCaptures() const {
            return _captures;
        }

        // The Manager's side.
        void SetOnRevoked(OnRevoked callback);
        void Request(int viewId, const std::string &resource, const std::string &origin, MediaDevices devices, Reply reply);
        // A capture the player took back before it started is revoked here.
        void SetCapture(int viewId, const std::string &resource, MediaDevices devices);
        void CloseView(int viewId);
        // Refuses whoever waits.
        void Shutdown();

      private:
        // One question and every page waiting for its answer.
        struct Pending {
            MediaAccessRequest request;
            MediaDevices asked;
            std::vector<std::pair<int, Reply>> replies;
        };
        struct Change {
            std::string server;
            std::string resource;
            MediaDevices devices;
            MediaPermission permission = MediaPermission::Ask;
        };
        enum class Decision : uint8_t {
            Allow,
            Refuse,
            Ask,
        };

        Decision Decide(const std::string &resource, MediaDevices devices, MediaDevices &missing) const;
        const MediaGrant *Find(const std::string &server, const std::string &resource) const;
        // Into the file as it is now, so that what another client saved there meanwhile stays.
        void Store(const std::string &server, const std::string &resource, MediaDevices devices, MediaPermission permission);
        // Answers every question that is no longer one, and tells the host when the first changed.
        void Settle();
        void RefuseAll();
        bool SaveChanges() const;
        bool Write(const std::vector<MediaGrant> &grants) const;

        std::filesystem::path _path;
        std::string _server;
        std::vector<MediaGrant> _grants;
        std::vector<Change> _unsaved; // what the file has yet to take, oldest first
        std::vector<Pending> _pending;
        std::vector<MediaCapture> _captures;
        std::set<std::pair<std::string, bool>> _notNow; // resource, and whether the camera
        OnPrompt _onPrompt;
        OnRevoked _onRevoked;
        uint32_t _lastId = 0;
        uint32_t _shown  = 0;
    };
} // namespace Framework::GUI
