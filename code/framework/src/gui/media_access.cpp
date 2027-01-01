/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "media_access.h"

#include "logging/logger.h"

#ifdef _WIN32
#include "utils/safe_win32.h"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>

namespace Framework::GUI {
    namespace {
        // A page can ask in a loop; past these it is refused rather than queued.
        constexpr size_t kMaxQuestions = 8;
        constexpr size_t kMaxReplies   = 32;

        // Clients of one computer share the file: held from reading it to replacing it, so neither loses the other's
        // answers. The system lets go of it when a client crashes.
        class StoreLock final {
          public:
            explicit StoreLock(std::filesystem::path path) {
                path += ".lock";
                // Another client holds it for one small write. The game waits here, so not for long.
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                while (!TryLock(path) && _busy && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
            StoreLock(const StoreLock &)            = delete;
            StoreLock &operator=(const StoreLock &) = delete;

#ifdef _WIN32
            ~StoreLock() {
                if (_file != INVALID_HANDLE_VALUE) {
                    ::CloseHandle(_file);
                }
            }
            bool Held() const {
                return _file != INVALID_HANDLE_VALUE;
            }

          private:
            bool TryLock(const std::filesystem::path &path) {
                _file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
                // Access is denied while the last holder's file is being deleted.
                const DWORD error = Held() ? ERROR_SUCCESS : ::GetLastError();
                _busy             = error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED;
                return Held();
            }

            HANDLE _file = INVALID_HANDLE_VALUE;
#else
            ~StoreLock() {
                if (_file >= 0) {
                    ::close(_file);
                }
            }
            bool Held() const {
                return _file >= 0;
            }

          private:
            bool TryLock(const std::filesystem::path &path) {
                const int file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
                _busy          = file >= 0;
                if (file >= 0 && ::flock(file, LOCK_EX | LOCK_NB) != 0) {
                    ::close(file);
                    return false;
                }
                _file = file;
                return Held();
            }

            int _file = -1;
#endif
            bool _busy = false;
        };

        const char *PermissionName(MediaPermission permission) {
            switch (permission) {
            case MediaPermission::Allow: return "allow";
            case MediaPermission::Block: return "block";
            default: return "ask";
            }
        }

        MediaPermission ReadPermission(const nlohmann::json &entry, const char *key) {
            const auto it = entry.find(key);
            if (it == entry.end() || !it->is_string()) {
                return MediaPermission::Ask;
            }
            const auto &name = it->get_ref<const std::string &>();
            return name == "allow" ? MediaPermission::Allow : name == "block" ? MediaPermission::Block : MediaPermission::Ask;
        }

        std::string ReadString(const nlohmann::json &entry, const char *key) {
            const auto it = entry.find(key);
            return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
        }

        auto FindGrant(auto &grants, const std::string &server, const std::string &resource) {
            return std::ranges::find_if(grants, [&](const MediaGrant &grant) {
                return grant.server == server && grant.resource == resource;
            });
        }

        // Nothing when there is no file, or none that can be read.
        std::optional<std::vector<MediaGrant>> ReadGrants(const std::filesystem::path &path) {
            std::ifstream file(path, std::ios::binary);
            if (!file.is_open()) {
                return std::nullopt;
            }
            // Through a stream insertion, which sets a flag where reading the buffer itself throws on a failed read.
            std::ostringstream text;
            text << file.rdbuf();
            const auto document = nlohmann::json::parse(text.str(), nullptr, false);
            const auto list     = document.is_object() ? document.find("permissions") : document.end();
            if (!document.is_object() || list == document.end() || !list->is_array()) {
                Logging::GetLogger("Web")->warn("The saved microphone and camera permissions cannot be read; the player is asked again");
                return std::nullopt;
            }
            std::vector<MediaGrant> grants;
            for (const auto &entry : *list) {
                if (!entry.is_object()) {
                    continue;
                }
                MediaGrant grant {ReadString(entry, "server"), ReadString(entry, "resource"), ReadPermission(entry, "microphone"), ReadPermission(entry, "camera")};
                const bool decided = grant.microphone != MediaPermission::Ask || grant.camera != MediaPermission::Ask;
                if (decided && !grant.server.empty() && !grant.resource.empty() && FindGrant(grants, grant.server, grant.resource) == grants.end()) {
                    grants.push_back(std::move(grant));
                }
            }
            return grants;
        }

        void Apply(std::vector<MediaGrant> &grants, const std::string &server, const std::string &resource, MediaDevices devices, MediaPermission permission) {
            auto it = FindGrant(grants, server, resource);
            if (it == grants.end()) {
                grants.push_back({server, resource});
                it = std::prev(grants.end());
            }
            if (devices.microphone) {
                it->microphone = permission;
            }
            if (devices.camera) {
                it->camera = permission;
            }
            if (it->microphone == MediaPermission::Ask && it->camera == MediaPermission::Ask) {
                grants.erase(it);
            }
        }
    } // namespace

    void MediaAccess::SetStorePath(const std::filesystem::path &path) {
        _path = path;
        _unsaved.clear();
        const StoreLock lock(_path); // the other client cannot replace a file being read
        _grants = ReadGrants(_path).value_or(std::vector<MediaGrant> {});
    }

    void MediaAccess::SetOnPrompt(OnPrompt callback) {
        _onPrompt = std::move(callback);
        _shown    = 0;
        if (!_onPrompt) {
            RefuseAll();
        }
        Settle();
    }

    void MediaAccess::SetOnRevoked(OnRevoked callback) {
        _onRevoked = std::move(callback);
    }

    const MediaAccessRequest *MediaAccess::GetPrompt() const {
        return _pending.empty() ? nullptr : &_pending.front().request;
    }

    void MediaAccess::SetServer(const std::string &host, int port) {
        ClearServer();
        _server = host;
        std::ranges::transform(_server, _server.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        _server += ":" + std::to_string(port);
    }

    void MediaAccess::ClearServer() {
        _server.clear();
        _notNow.clear();
        RefuseAll();
        Settle();
    }

    const MediaGrant *MediaAccess::Find(const std::string &server, const std::string &resource) const {
        const auto it = FindGrant(_grants, server, resource);
        return it == _grants.end() ? nullptr : &*it;
    }

    MediaAccess::Decision MediaAccess::Decide(const std::string &resource, MediaDevices devices, MediaDevices &missing) const {
        const auto *grant = Find(_server, resource);
        missing           = {};
        // One no refuses the whole request: getUserMedia is given everything it asked for or nothing.
        const auto check = [&](bool asked, bool camera, MediaPermission permission, bool &unknown) {
            if (!asked || permission == MediaPermission::Allow) {
                return true;
            }
            unknown = true;
            return permission == MediaPermission::Ask && !_notNow.contains({resource, camera});
        };
        const bool microphone = check(devices.microphone, false, grant ? grant->microphone : MediaPermission::Ask, missing.microphone);
        const bool camera     = check(devices.camera, true, grant ? grant->camera : MediaPermission::Ask, missing.camera);
        if (!microphone || !camera) {
            return Decision::Refuse;
        }
        return missing.Any() ? Decision::Ask : Decision::Allow;
    }

    void MediaAccess::Request(int viewId, const std::string &resource, const std::string &origin, MediaDevices devices, Reply reply) {
        MediaDevices missing;
        const auto decision = _server.empty() || resource.empty() || !devices.Any() ? Decision::Refuse : Decide(resource, devices, missing);
        if (decision != Decision::Ask || !_onPrompt) {
            reply(decision == Decision::Allow);
            return;
        }

        auto it = std::ranges::find_if(_pending, [&](const Pending &pending) {
            return pending.request.resource == resource && pending.request.origin == origin && pending.asked == devices;
        });
        if (it == _pending.end()) {
            if (_pending.size() >= kMaxQuestions) {
                reply(false);
                return;
            }
            Pending pending;
            pending.request = {++_lastId, _server, resource, origin, missing};
            pending.asked   = devices;
            _pending.push_back(std::move(pending));
            it = std::prev(_pending.end());
        }
        else if (it->replies.size() >= kMaxReplies) {
            reply(false);
            return;
        }
        it->replies.emplace_back(viewId, std::move(reply));
        Settle();
    }

    void MediaAccess::Answer(uint32_t requestId, MediaAccessAnswer answer) {
        const auto it = std::ranges::find_if(_pending, [&](const Pending &pending) {
            return pending.request.id == requestId;
        });
        if (it == _pending.end()) {
            return;
        }
        const auto request = it->request;
        if (answer == MediaAccessAnswer::NotNow) {
            if (request.devices.microphone) {
                _notNow.insert({request.resource, false});
            }
            if (request.devices.camera) {
                _notNow.insert({request.resource, true});
            }
        }
        else {
            Store(request.server, request.resource, request.devices, answer == MediaAccessAnswer::Allow ? MediaPermission::Allow : MediaPermission::Block);
        }
        Settle();
    }

    void MediaAccess::Settle() {
        // Answered outside of the list: a reply runs the page's side, which may come back here.
        std::vector<std::pair<Reply, bool>> answered;
        for (auto it = _pending.begin(); it != _pending.end();) {
            MediaDevices missing;
            const auto decision = Decide(it->request.resource, it->asked, missing);
            if (decision == Decision::Ask && !it->replies.empty()) {
                // Settings can put a device back in question: an answer to what was on screen must not cover it.
                if (missing != it->request.devices) {
                    it->request.devices = missing;
                    it->request.id      = ++_lastId;
                }
                ++it;
                continue;
            }
            for (auto &[viewId, reply] : it->replies) {
                answered.emplace_back(std::move(reply), decision == Decision::Allow);
            }
            it = _pending.erase(it);
        }
        for (auto &[reply, allowed] : answered) {
            reply(allowed);
        }

        const uint32_t first = _pending.empty() ? 0 : _pending.front().request.id;
        if (first != _shown && _onPrompt) {
            _shown = first;
            _onPrompt(GetPrompt());
        }
    }

    void MediaAccess::RefuseAll() {
        for (auto &pending : std::exchange(_pending, {})) {
            for (auto &[viewId, reply] : pending.replies) {
                reply(false);
            }
        }
    }

    void MediaAccess::Store(const std::string &server, const std::string &resource, MediaDevices devices, MediaPermission permission) {
        Apply(_grants, server, resource, devices, permission);
        if (_path.empty()) {
            return;
        }
        _unsaved.push_back({server, resource, devices, permission});
        if (SaveChanges()) {
            _unsaved.clear();
        }
        else {
            Logging::GetLogger("Web")->error("The microphone and camera permissions could not be saved; the next answer tries again");
        }
    }

    bool MediaAccess::SaveChanges() const {
        std::error_code error;
        std::filesystem::create_directories(_path.parent_path(), error);
        const StoreLock lock(_path);
        if (!lock.Held()) {
            return false;
        }
        // Only into the file: what the player decided here holds until this client closes.
        auto saved = ReadGrants(_path).value_or(_grants);
        for (const auto &change : _unsaved) {
            Apply(saved, change.server, change.resource, change.devices, change.permission);
        }
        return Write(saved);
    }

    void MediaAccess::SetPermission(const std::string &server, const std::string &resource, MediaDevices devices, MediaPermission permission) {
        // Copied: the caller may hand back strings of the grant this is about to erase.
        const std::string serverKey = server;   // NOLINT(performance-unnecessary-copy-initialization)
        const std::string name      = resource; // NOLINT(performance-unnecessary-copy-initialization)
        Store(serverKey, name, devices, permission);
        if (serverKey != _server) {
            return;
        }
        // A changed mind replaces an earlier "not now".
        if (devices.microphone) {
            _notNow.erase({name, false});
        }
        if (devices.camera) {
            _notNow.erase({name, true});
        }
        if (permission != MediaPermission::Allow && _onRevoked) {
            for (const auto &capture : std::vector<MediaCapture>(_captures)) {
                if (capture.resource == name && ((devices.microphone && capture.devices.microphone) || (devices.camera && capture.devices.camera))) {
                    _onRevoked(capture.viewId);
                }
            }
        }
        Settle();
    }

    void MediaAccess::SetCapture(int viewId, const std::string &resource, MediaDevices devices) {
        std::erase_if(_captures, [viewId](const MediaCapture &capture) {
            return capture.viewId == viewId;
        });
        if (!devices.Any()) {
            return;
        }
        _captures.push_back({viewId, resource, devices});
        MediaDevices missing;
        if (Decide(resource, devices, missing) != Decision::Allow && _onRevoked) {
            _onRevoked(viewId);
        }
    }

    void MediaAccess::CloseView(int viewId) {
        SetCapture(viewId, {}, {});
        std::vector<Reply> dropped;
        for (auto &pending : _pending) {
            for (auto it = pending.replies.begin(); it != pending.replies.end();) {
                if (it->first != viewId) {
                    ++it;
                    continue;
                }
                dropped.push_back(std::move(it->second));
                it = pending.replies.erase(it);
            }
        }
        for (auto &reply : dropped) {
            reply(false);
        }
        Settle();
    }

    void MediaAccess::Shutdown() {
        RefuseAll();
        _captures.clear();
        Settle();
    }

    bool MediaAccess::Write(const std::vector<MediaGrant> &grants) const {
        auto list = nlohmann::json::array();
        for (const auto &grant : grants) {
            nlohmann::json entry {{"server", grant.server}, {"resource", grant.resource}};
            if (grant.microphone != MediaPermission::Ask) {
                entry["microphone"] = PermissionName(grant.microphone);
            }
            if (grant.camera != MediaPermission::Ask) {
                entry["camera"] = PermissionName(grant.camera);
            }
            list.push_back(std::move(entry));
        }
        const nlohmann::json document {{"version", 1}, {"permissions", std::move(list)}};

        // Written beside it and moved over it, so a crash halfway never loses the player's answers.
        auto partial = _path;
        partial += ".tmp";
        std::error_code error;
        bool written = false;
        {
            std::ofstream file(partial, std::ios::binary | std::ios::trunc);
            file << document.dump(4, ' ', false, nlohmann::json::error_handler_t::replace);
            file.close();
            written = !file.fail();
        }
        if (written) {
            std::filesystem::rename(partial, _path, error);
        }
        return written && !error;
    }
} // namespace Framework::GUI
