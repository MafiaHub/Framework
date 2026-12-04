/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "gui/view_events.h"

#include "include/cef_life_span_handler.h"
#include "include/cef_request_handler.h"
#include "include/cef_resource_request_handler.h"
#include <atomic>
#include <functional>
#include <string>

namespace Framework::GUI::CEF {
    using OnBeforeBrowseCallback = std::function<bool(CefURLParts, CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>, bool, bool)>;

    class LifeSpanHandler final
        : public CefLifeSpanHandler
        , public CefRequestHandler
        , public CefResourceRequestHandler {
      private:
        CefRefPtr<CefBrowser> _browser;

        OnBeforeBrowseCallback _onBeforeBrowse;
        OnViewEventCallback _onViewEvent;

        // Non-empty = origin lock: rejects cross-origin main-frame navigation and page events.
        std::string _allowedOrigin;

        // The page is a server's choice: its requests are held to
        // Resources::IsScriptViewRequestAllowed. Read on CEF's IO thread.
        std::atomic<bool> _restricted {false};

        static constexpr int kMaxRenderProcessReloads = 3;
        int _renderProcessReloads                     = 0;

        // Live browsers (pre-OnBeforeClose); Shutdown drains this before CefShutdown.
        static std::atomic<int> s_liveBrowserCount;

      public:
        static int GetLiveBrowserCount() {
            return s_liveBrowserCount.load();
        }

        void SetOnBeforeBrowseCallback(OnBeforeBrowseCallback cb) {
            _onBeforeBrowse = std::move(cb);
        }

        void SetViewEventCallback(OnViewEventCallback cb) {
            _onViewEvent = std::move(cb);
        }

        void SetRestricted(bool restricted) {
            _restricted.store(restricted);
        }

        void SetAllowedOrigin(std::string origin) {
            _allowedOrigin = std::move(origin);
        }

        const std::string &GetAllowedOrigin() const {
            return _allowedOrigin;
        }

        // "scheme://host[:port]" lowercased, empty when unparsable (data:, about:).
        static std::string OriginFromURL(const CefString &url);

        // Host component of a URL, empty when unparsable. Names the blocked party in ResourceBlocked.
        static std::string HostFromURL(const CefString &url);

        void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
        bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int popupId, const CefString &targetUrl, const CefString &targetFrameName, CefLifeSpanHandler::WindowOpenDisposition targetDisposition, bool userGesture, const CefPopupFeatures &popupFeatures,
            CefWindowInfo &windowInfo, CefRefPtr<CefClient> &client, CefBrowserSettings &settings, CefRefPtr<CefDictionaryValue> &extraInfo, bool *noJavascriptAccess) override;
        void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;
        bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool userGesture, bool isRedirect) override;
        void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int errorCode, const CefString &errorString) override;

        // Every request of a restricted view's page passes through OnBeforeResourceLoad: images,
        // scripts, frames, fetches and sockets, which OnBeforeBrowse never sees.
        CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, bool isNavigation, bool isDownload, const CefString &requestInitiator, bool &disableDefaultHandling) override;
        CefResourceRequestHandler::ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, CefRefPtr<CefCallback> callback) override;

        CefRefPtr<CefBrowser> GetBrowser() const {
            return _browser;
        }

        IMPLEMENT_REFCOUNTING(LifeSpanHandler);
    };
} // namespace Framework::GUI::CEF
