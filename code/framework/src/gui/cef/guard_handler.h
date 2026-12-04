/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "include/cef_context_menu_handler.h"
#include "include/cef_dialog_handler.h"
#include "include/cef_download_handler.h"
#include "include/cef_jsdialog_handler.h"
#include "include/cef_permission_handler.h"

#include <vector>

namespace Framework::GUI::CEF {
    // Everything a page can ask of the browser beyond showing itself, answered "no": the camera
    // and the microphone, permission prompts, alert/confirm/prompt windows, file pickers, the
    // context menu and downloads. For views a server's script creates, where the page is the
    // server's and none of these has a place over a game. Without a handler CEF answers with
    // its own defaults, some of which raise native windows.
    class GuardHandler final
        : public CefPermissionHandler
        , public CefJSDialogHandler
        , public CefDialogHandler
        , public CefContextMenuHandler
        , public CefDownloadHandler {
      public:
        bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString &, uint32_t, CefRefPtr<CefMediaAccessCallback> callback) override {
            callback->Cancel();
            return true;
        }

        bool OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString &, uint32_t, CefRefPtr<CefPermissionPromptCallback> callback) override {
            callback->Continue(CEF_PERMISSION_RESULT_DENY);
            return true;
        }

        // Suppressed: the script that called alert() carries on as if it had been dismissed.
        bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString &, JSDialogType, const CefString &, const CefString &, CefRefPtr<CefJSDialogCallback>, bool &suppressMessage) override {
            suppressMessage = true;
            return false;
        }

        // A page does not get to hold its own view open.
        bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString &, bool, CefRefPtr<CefJSDialogCallback> callback) override {
            callback->Continue(true, CefString());
            return true;
        }

        bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode, const CefString &, const CefString &, const std::vector<CefString> &, const std::vector<CefString> &, const std::vector<CefString> &, CefRefPtr<CefFileDialogCallback> callback) override {
            callback->Cancel();
            return true;
        }

        // An empty menu is not shown.
        void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel> model) override {
            model->Clear();
        }

        bool CanDownload(CefRefPtr<CefBrowser>, const CefString &, const CefString &) override {
            return false;
        }

        IMPLEMENT_REFCOUNTING(GuardHandler);
    };
} // namespace Framework::GUI::CEF
