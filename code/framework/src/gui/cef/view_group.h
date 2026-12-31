/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "include/cef_client.h"

#include <map>
#include <memory>
#include <string>

namespace Framework::GUI::CEF {
    // Views that share one renderer process. Chromium keeps same-site documents of one browsing
    // context group in one process, and the only way for a browser to join a group is to be opened
    // by a member: so a group keeps a blank page of the site open, and that page opens the views.
    // Everything runs on the CEF thread.
    class ViewGroup final
        : public CefClient
        , public CefLifeSpanHandler
        , public CefLoadHandler
        , public CefRequestHandler
        , public CefRenderHandler {
      private:
        struct Request {
            std::string url;
            CefWindowInfo windowInfo;
            CefRefPtr<CefClient> client;
            CefBrowserSettings settings;
            bool sent = false;
        };

        CefRefPtr<CefBrowser> _opener;
        bool _ready     = false;
        bool _reloading = false;

        // By view id, until the browser of the view is being created
        std::map<int, Request> _requests;
        // CEF's popup id to view id, to put a request back when creation is aborted
        std::map<int, int> _creating;

        void SendRequests();

      public:
        // Null when CEF could not create the opener. The group closes with its last owner.
        static std::shared_ptr<ViewGroup> Create(const std::string &openerUrl);

        // The browser arrives through |client|'s life span handler, some pumps later.
        void Open(int viewId, const std::string &url, const CefWindowInfo &windowInfo, CefRefPtr<CefClient> client, const CefBrowserSettings &settings);

        // False when the browser is already on its way.
        bool Cancel(int viewId);

        CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override {
            return this;
        }
        CefRefPtr<CefLoadHandler> GetLoadHandler() override {
            return this;
        }
        CefRefPtr<CefRequestHandler> GetRequestHandler() override {
            return this;
        }
        CefRefPtr<CefRenderHandler> GetRenderHandler() override {
            return this;
        }

        void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
        void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;
        bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int popupId, const CefString &targetUrl, const CefString &targetFrameName, CefLifeSpanHandler::WindowOpenDisposition targetDisposition, bool userGesture, const CefPopupFeatures &popupFeatures,
            CefWindowInfo &windowInfo, CefRefPtr<CefClient> &client, CefBrowserSettings &settings, CefRefPtr<CefDictionaryValue> &extraInfo, bool *noJavascriptAccess) override;
        void OnBeforePopupAborted(CefRefPtr<CefBrowser> browser, int popupId) override;
        void OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode) override;
        void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int errorCode, const CefString &errorString) override;

        // The opener is never drawn, but a windowless browser needs a size.
        void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect &rect) override {
            rect = CefRect(0, 0, 1, 1);
        }
        void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type, const RectList &dirtyRects, const void *buffer, int width, int height) override {}

        IMPLEMENT_REFCOUNTING(ViewGroup);
    };
} // namespace Framework::GUI::CEF
