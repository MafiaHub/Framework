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
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "include/cef_app.h"
#include "include/cef_request_context.h"

#include "cef/app.h"
#include "clipboard.h"
#include "graphics/renderer.h"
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
        // Until when script views are kept without focus (IsScriptFocusHeld). Set from the
        // keyboard path, which is const.
        mutable std::atomic<int64_t> _scriptFocusHeldUntilMs {0};

        std::vector<std::unique_ptr<View>> _views;

        // Retired views, held a few ticks before freeing so in-flight draw data
        // can stop referencing their textures. <view, age-in-ticks>
        std::vector<std::pair<std::unique_ptr<View>, int>> _dyingViews;

        std::unique_ptr<SystemClipboard> _clipboard;

        // Registered with CEF once during Init; roots may be added or removed
        // against it at any time, before or after that.
        CefRefPtr<Resources::ResourceRegistry> _resourceRegistry;
        // Where the claimed browser profile is, and the per-server profile inside it that script
        // views use (SetScriptViewProfile). Null is the global profile.
        std::filesystem::path _cacheRoot;
        CefRefPtr<CefRequestContext> _scriptViewContext;
        // Scheme handlers a mod registered by domain, to give a new profile the same ones.
        std::vector<std::pair<std::string, std::string>> _domainSchemeHandlers;
        int CreateViewIn(CefRefPtr<CefRequestContext> context, const std::string &url, int width, int height, int offsetX, int offsetY);

        Graphics::Renderer *_graphicsRenderer {};
        HANDLE _cacheProfileLock = INVALID_HANDLE_VALUE;
        bool _gpuAccelerated     = false;
        int _id                  = 0;

        std::atomic<bool> _compositingSuppressed = false;

        // Views blurred on their way off screen, to hand focus back to on the way in.
        std::set<int> _focusSuspended;

        // Callers must hold _renderMutex
        std::vector<GUI::View *> GetViewsByZIndex() const;
        void RetireView(std::unique_ptr<View> view);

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

        [[nodiscard]] Utils::Result<void, Error> Init(const std::string &rootDir, ViewportConfiguration initialViewport, Graphics::Renderer *renderer, bool gpuAccelerated = false);
        void Shutdown() override;

        int CreateView(const std::string &url, int width, int height, int offsetX = 0, int offsetY = 0);

        // A view for a page a server's script chose. It lives in the browser profile named by
        // SetScriptViewProfile, apart from the mod's own views and from every other server's:
        // what one server's page leaves in cookies, localStorage or IndexedDB is not there for
        // the next server's page to read or to have planted for it.
        int CreateScriptView(const std::string &url, int width, int height, int offsetX = 0, int offsetY = 0);

        // Names the profile the next script views are created in; one name per server. Letters,
        // digits, '-' and '_' only, since it becomes a directory under the browser cache. An empty
        // or unusable name, or a profile CEF would not create, leaves script views in the global
        // profile, as before.
        void SetScriptViewProfile(const std::string &name);
        bool DestroyView(int id);

        void CleanupViews();
        bool IsAnyViewFocused() const;

        // The player's way out of a page a server's script keeps focused: Shift+Escape takes
        // the keyboard and the mouse back from every script-created view, and for
        // kScriptFocusHoldMs afterwards none of them may take focus again, so a script cannot
        // simply focus its view anew before the player has opened the mod's own menu.
        static constexpr int64_t kScriptFocusHoldMs = 10000;
        bool IsScriptFocusHeld() const;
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
