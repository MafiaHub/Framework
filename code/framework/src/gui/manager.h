/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/safe_win32.h>
#include <utils/error.h>
#include <utils/lifecycle.h>
#include <utils/result.h>

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include "include/cef_app.h"

#include "cef/app.h"
#include "clipboard.h"
#include "graphics/renderer.h"
#include "media_access.h"
#include "resources/directory_provider.h"
#include "resources/memory_provider.h"
#include "resources/resource_registry.h"
#include "resources/scheme.h"
#include "view.h"

namespace Framework::GUI {
    struct ViewportConfiguration {
        int width;
        int height;
    };

    class Manager final: public Framework::Lifecycle {
      private:
        ViewportConfiguration _viewportConfiguration {};
        CefRefPtr<CEF::App> _cefApp;
        std::atomic<bool> _cefInitialized = false;

        // Latched once the pump faults; stops further pumping and the CefShutdown.
        std::atomic<bool> _cefPumpFailed = false;

        // mutable so const readers can lock
        mutable std::recursive_mutex _renderMutex;

        // Before the views, which tell it when they close
        MediaAccess _mediaAccess;

        std::vector<std::unique_ptr<View>> _views;

        // Retired views, held a few ticks before freeing so in-flight draw data
        // can stop referencing their textures. <view, age-in-ticks>
        std::vector<std::pair<std::unique_ptr<View>, int>> _dyingViews;

        // By group name and host. Its views own a group, so it closes with the last of them.
        std::map<std::pair<std::string, std::string>, std::weak_ptr<CEF::ViewGroup>> _viewGroups;

        std::unique_ptr<SystemClipboard> _clipboard;

        // Registered with CEF once during Init; roots may be added or removed
        // against it at any time, before or after that.
        CefRefPtr<Resources::ResourceRegistry> _resourceRegistry;

        Graphics::Renderer *_graphicsRenderer {};
        HANDLE _cacheProfileLock = INVALID_HANDLE_VALUE;
        bool _gpuAccelerated     = false;
        int _remoteDebuggingPort = 0;
        int _id                  = 0;

        std::atomic<bool> _compositingSuppressed = false;

        // Views blurred on their way off screen, to hand focus back to on the way in.
        std::set<int> _focusSuspended;

        // Callers must hold _renderMutex
        std::vector<GUI::View *> GetViewsByZIndex() const;
        void RetireView(std::unique_ptr<View> view);

        std::shared_ptr<CEF::ViewGroup> GetViewGroup(const std::string &group, const std::string &url);

        // Does suppression apply to this view? Ignores ShouldDisplay: this is "is the manager
        // holding it off screen", not "is it showing".
        bool IsViewComposited(const View *view) const;

        // Off screen means off: no focus, no audio.
        void ReconcileSuppression(View *view);

      public:
        Manager();
        ~Manager();

        // Init's Error::code when files CEF needs are not next to the module; the message lists them.
        // An interrupted update or an antivirus quarantine is the usual cause.
        static constexpr int32_t kErrorMissingRuntimeFiles = 1;

        // gpuAccelerated is ignored under Wine, where views are always drawn on the CPU.
        [[nodiscard]] Utils::Result<void, Error> Init(const std::string &rootDir, ViewportConfiguration initialViewport, Graphics::Renderer *renderer, bool gpuAccelerated = false);
        // Has Chromium answer its DevTools protocol on this port of 127.0.0.1, with no password: for development only.
        // Before Init; 0, the default, for not at all.
        void SetRemoteDebuggingPort(int port) {
            _remoteDebuggingPort = port;
        }
        int GetRemoteDebuggingPort() const {
            return _remoteDebuggingPort;
        }
        void Shutdown() override;

        // Views that name the same |group| and are on the same fw:// host share a renderer process: they
        // cost less memory, and a page that hangs or crashes takes the group's others with it. The view of
        // a group gets its browser some ticks later; what is asked of it before that is kept. With no
        // group, or a page that is not on fw://, a view has a process of its own.
        // |group| is also the resource the view belongs to: View::SetOwner.
        int CreateView(const std::string &url, int width, int height, int offsetX = 0, int offsetY = 0, const std::string &group = {});
        bool DestroyView(int id);

        void CleanupViews();
        bool IsAnyViewFocused() const;
        bool IsAnyGCViewFocused() const;
        // Narrower than IsAnyViewFocused: a focused panel of buttons takes keys but types nothing.
        bool IsAnyViewTextInputFocused() const;

        std::vector<GUI::View *> GetAllViews() const;
        std::vector<GUI::View *> GetGCViews() const;

        void Update() override;
        void Render();

        // Match the viewport and every fullscreen view to a new client size.
        void Resize(int width, int height);

        // Before the host resets its D3D9 device: views release what a reset would invalidate.
        void OnDeviceLost();

        // Game-thread companion to Render(); must be called inside an ImGui frame.
        void SubmitImGuiDraws();

        // Take every view off screen while the host's game draws something of its own - a loading
        // screen, a full-screen movie - that UI must not cover. A held view stops painting,
        // uploading and compositing, gives up focus and is muted, but keeps running, so it returns
        // on whatever frame its page has reached. View::SetAlwaysComposite exempts one.
        void SetCompositingSuppressed(bool suppressed);
        bool IsCompositingSuppressed() const;

        void ProcessMouseEvent(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) const;
        void ProcessKeyboardEvent(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) const;

        void SetViewportConfiguration(const ViewportConfiguration &viewportConfiguration) {
            std::scoped_lock lock(_renderMutex);
            _viewportConfiguration = viewportConfiguration;
        }

        ViewportConfiguration GetViewportConfiguration() const {
            std::scoped_lock lock(_renderMutex);
            return _viewportConfiguration;
        }

        View *GetView(int id) const;

        // Which resources' pages may use the player's microphone and camera, and the host's prompt for it.
        MediaAccess &GetMediaAccess() {
            return _mediaAccess;
        }
        const MediaAccess &GetMediaAccess() const {
            return _mediaAccess;
        }

        void RegisterSchemeHandlerFactory(const std::string &schema, const std::string &domain, Framework::GUI::CEF::SchemaHandlerFactoryCallback callback);

        // Serves "fw://<host>/..." from |provider|. The supported way to put
        // local content in front of a view: a secure origin, reads off the CEF
        // IO thread, and a real 404 for a file that is not there.
        void RegisterResourceRoot(const std::string &host, std::shared_ptr<Resources::ResourceProvider> provider);

        // Convenience for the common case of a directory on disk.
        void RegisterResourceDirectory(const std::string &host, const std::filesystem::path &root);

        bool UnregisterResourceRoot(const std::string &host);

        // URL of a path under a registered root, e.g. ResourceURL("ui", "index.html").
        static std::string ResourceURL(const std::string &host, const std::string &path);
    };
} // namespace Framework::GUI
