/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "view_group.h"

#include "life_span_handler.h"

#include <logging/logger.h>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

namespace Framework::GUI::CEF {
    namespace {
        // window.open's target, which OnBeforePopup gets back
        constexpr const char *kTargetPrefix = "framework-view-";
    } // namespace

    std::shared_ptr<ViewGroup> ViewGroup::Create(const std::string &openerUrl) {
        CefRefPtr<ViewGroup> group = new ViewGroup();

        CefWindowInfo windowInfo;
        windowInfo.SetAsWindowless(nullptr);
        // Never sent one, so it never paints
        windowInfo.external_begin_frame_enabled = true;

        group->_opener = CefBrowserHost::CreateBrowserSync(windowInfo, group, openerUrl, CefBrowserSettings(), nullptr, nullptr);
        if (!group->_opener) {
            return nullptr;
        }

        // CEF holds references of its own; the owners' decides when the opener closes
        return std::shared_ptr<ViewGroup>(group.get(), [group](ViewGroup *) {
            group->_requests.clear();
            const CefRefPtr<CefBrowser> opener = group->_opener;
            group->_opener                     = nullptr;
            opener->GetHost()->CloseBrowser(true);
        });
    }

    void ViewGroup::Open(int viewId, const std::string &url, const CefWindowInfo &windowInfo, CefRefPtr<CefClient> client, const CefBrowserSettings &settings) {
        _requests[viewId] = Request {url, windowInfo, client, settings};
        if (_ready) {
            SendRequests();
        }
        else if (_reloading) {
            // Its renderer died with the views'; only now is it needed again
            _reloading = false;
            _opener->Reload();
        }
    }

    bool ViewGroup::Cancel(int viewId) {
        return _requests.erase(viewId) > 0;
    }

    void ViewGroup::SendRequests() {
        for (auto &[viewId, request] : _requests) {
            if (request.sent) {
                continue;
            }
            request.sent = true;
            // The view keeps neither the opener nor the name: a page in it sees what it would see
            // in a browser of its own.
            const auto url = nlohmann::json(request.url).dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
            _opener->GetMainFrame()->ExecuteJavaScript(fmt::format("{{const view=window.open({},'{}{}');if(view){{view.opener=null;view.name='';}}}}", url, kTargetPrefix, viewId), "", 0);
        }
    }

    void ViewGroup::OnAfterCreated(CefRefPtr<CefBrowser> browser) {
        LifeSpanHandler::CountBrowser(1);
    }

    void ViewGroup::OnBeforeClose(CefRefPtr<CefBrowser> browser) {
        LifeSpanHandler::CountBrowser(-1);
    }

    bool ViewGroup::OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int popupId, const CefString &targetUrl, const CefString &targetFrameName, CefLifeSpanHandler::WindowOpenDisposition targetDisposition, bool userGesture,
        const CefPopupFeatures &popupFeatures, CefWindowInfo &windowInfo, CefRefPtr<CefClient> &client, CefBrowserSettings &settings, CefRefPtr<CefDictionaryValue> &extraInfo, bool *noJavascriptAccess) {
        const std::string target = targetFrameName.ToString();
        for (auto it = _requests.begin(); it != _requests.end(); ++it) {
            if (target != kTargetPrefix + std::to_string(it->first)) {
                continue;
            }
            windowInfo         = it->second.windowInfo;
            client             = it->second.client;
            settings           = it->second.settings;
            _creating[popupId] = it->first;
            _requests.erase(it);
            return false;
        }
        // Its view is gone
        return true;
    }

    void ViewGroup::OnBeforePopupAborted(CefRefPtr<CefBrowser> browser, int popupId) {
        const auto it = _creating.find(popupId);
        if (it == _creating.end()) {
            return;
        }
        // Not sent again: the view times out and gets a browser of its own
        Request aborted;
        aborted.sent          = true;
        _requests[it->second] = aborted;
        _creating.erase(it);
    }

    void ViewGroup::OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode) {
        if (!frame || !frame->IsMain() || !_opener) {
            return;
        }
        _ready = true;
        SendRequests();
    }

    void ViewGroup::OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int errorCode, const CefString &errorString) {
        if (!_opener) {
            return;
        }
        Framework::Logging::GetLogger("Web")->warn("The renderer process of a view group terminated: status {}, error {}", static_cast<int>(status), errorCode);
        _ready     = false;
        _reloading = _requests.empty();
        for (auto &[viewId, request] : _requests) {
            request.sent = request.client == nullptr;
        }
        if (!_reloading) {
            browser->Reload();
        }
    }
} // namespace Framework::GUI::CEF
