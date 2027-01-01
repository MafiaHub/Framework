/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/safe_win32.h>

#include "include/cef_permission_handler.h"

#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace Framework::GUI::CEF {
    // getUserMedia and getDisplayMedia. Without a callback, as CEF does by itself: refused.
    class PermissionHandler final: public CefPermissionHandler {
      public:
        using OnMediaRequest = std::function<void(const std::string &origin, uint32_t permissions, CefRefPtr<CefMediaAccessCallback> callback)>;

      private:
        OnMediaRequest _onMediaRequest;

      public:
        bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString &requestingOrigin, uint32_t requestedPermissions, CefRefPtr<CefMediaAccessCallback> callback) override {
            if (!_onMediaRequest) {
                return false;
            }
            _onMediaRequest(requestingOrigin.ToString(), requestedPermissions, callback);
            return true;
        }

        void SetOnMediaRequest(OnMediaRequest callback) {
            _onMediaRequest = std::move(callback);
        }

        IMPLEMENT_REFCOUNTING(PermissionHandler);
    };
} // namespace Framework::GUI::CEF
