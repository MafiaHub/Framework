/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "gui/view_events.h"

#include "include/cef_display_handler.h"

#include <functional>
#include <utility>

namespace Framework::GUI::CEF {
    class DisplayHandler final: public CefDisplayHandler {
      public:
        using OnMediaCapture = std::function<void(bool microphone, bool camera)>;

      private:
        OnViewEventCallback _onViewEvent;
        OnMediaCapture _onMediaCapture;
        cef_cursor_type_t _currentCursorType = CT_POINTER;

      public:
        bool OnConsoleMessage(CefRefPtr<CefBrowser> browser, cef_log_severity_t level, const CefString &message, const CefString &source, int line) override;
        bool OnCursorChange(CefRefPtr<CefBrowser> browser, CefCursorHandle cursor, cef_cursor_type_t type, const CefCursorInfo &customCursorInfo) override;
        bool OnTooltip(CefRefPtr<CefBrowser> browser, CefString &text) override;
        void OnMediaAccessChange(CefRefPtr<CefBrowser> browser, bool hasVideoAccess, bool hasAudioAccess) override;

        cef_cursor_type_t GetCursorType() const {
            return _currentCursorType;
        }

        void SetViewEventCallback(OnViewEventCallback cb) {
            _onViewEvent = std::move(cb);
        }

        void SetOnMediaCapture(OnMediaCapture callback) {
            _onMediaCapture = std::move(callback);
        }

        IMPLEMENT_REFCOUNTING(DisplayHandler);
    };
} // namespace Framework::GUI::CEF
