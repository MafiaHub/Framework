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
#include <atomic>
#include <functional>
#include <string>

namespace Framework::GUI::CEF {
    using OnBeforeBrowseCallback = std::function<bool(CefURLParts, CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>, bool, bool)>;

    class LifeSpanHandler final
        : public CefLifeSpanHandler
        , public CefRequestHandler {
      private:
        CefRefPtr<CefBrowser> _browser;

        OnBeforeBrowseCallback _onBeforeBrowse;
        OnViewEventCallback _onViewEvent;

        // Non-empty = origin lock: rejects cross-origin main-frame navigation and page events.
        std::string _allowedOrigin;

        static constexpr int kMaxRenderProcessReloads = 3;
        int _renderProcessReloads                     = 0;

        // The view was destroyed while its group was still opening its browser
        bool _closeOnceCreated = false;

        // Live browsers (pre-OnBeforeClose); Shutdown drains this before CefShutdown.
        static std::atomic<int> s_liveBrowserCount;

      public:
        static int GetLiveBrowserCount() {
            return s_liveBrowserCount.load();
        }

        static void CountBrowser(int change) {
            s_liveBrowserCount += change;
        }

        void CloseOnceCreated() {
            _closeOnceCreated = true;
        }

        void SetOnBeforeBrowseCallback(OnBeforeBrowseCallback cb) {
            _onBeforeBrowse = std::move(cb);
        }

        void SetViewEventCallback(OnViewEventCallback cb) {
            _onViewEvent = std::move(cb);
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

        CefRefPtr<CefBrowser> GetBrowser() const {
            return _browser;
        }

        IMPLEMENT_REFCOUNTING(LifeSpanHandler);
    };
} // namespace Framework::GUI::CEF
