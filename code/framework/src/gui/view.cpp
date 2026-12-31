/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "view.h"

#include "logging/logger.h"
#include "manager.h"

#include <Windows.h>
#include <WindowsX.h>

#include <fmt/format.h>

#include <utility>

#include "graphics/backend/d3d11.h"

namespace Framework::GUI {
    namespace {
        // CEF windowless (off-screen) render cap in FPS. Kept high so the browser paints at the
        // game's frame rate rather than CEF's 30 FPS default; external_begin_frame still drives the
        // actual cadence.
        constexpr int kWindowlessFrameRate = 240;

        // CEF's click API only knows left/middle/right (others hit a DCHECK and are dropped), so side
        // buttons are synthesized as Chromium's pointer/mouse/auxclick sequence with button 3 (back)
        // or 4 (forward), at the element under the cursor in the main frame. isTrusted is false.
        constexpr const char *kSideButtonScript = R"js((function (x, y, button, buttons, down, detail, ctrlKey, shiftKey, altKey) {
    var target = document.elementFromPoint(x, y) || document.documentElement;
    var inner;
    while (target.shadowRoot && (inner = target.shadowRoot.elementFromPoint(x, y)) && inner !== target) target = inner;
    var key = Symbol.for('mafiahub.sideButtons');
    var state = window[key] || (window[key] = {});
    var pointer = {pointerId: 1, pointerType: 'mouse', isPrimary: true};
    var init = {bubbles: true, cancelable: true, composed: true, view: window, clientX: x, clientY: y,
        ctrlKey: ctrlKey, shiftKey: shiftKey, altKey: altKey, button: button, buttons: buttons};
    var chord = (buttons & ~(button === 3 ? 8 : 16)) !== 0;
    var cancelled = !target.dispatchEvent(new PointerEvent(chord ? 'pointermove' : down ? 'pointerdown' : 'pointerup',
        Object.assign({pressure: buttons ? 0.5 : 0}, pointer, init)));
    // A cancelled pointerdown holds back mousedown/mouseup until every button is up; auxclick still fires.
    if (down && !chord) state.held = cancelled;
    // A release whose press this document never saw (it navigated in between) has no click count
    init.detail = down || state[button] ? detail : 0;
    if (!state.held) target.dispatchEvent(new MouseEvent(down ? 'mousedown' : 'mouseup', init));
    if (down) {
        state[button] = target;
        return;
    }
    // auxclick goes to the nearest element containing both the press and release targets
    var up = function (node) { return node.parentNode || (node.nodeType === 11 ? node.host : null); };
    var chain = [], node;
    for (node = target; node; node = up(node)) chain.push(node);
    for (node = state[button]; node && (node.nodeType !== 1 || chain.indexOf(node) < 0); node = up(node));
    if (node) node.dispatchEvent(new PointerEvent('auxclick', Object.assign({}, pointer, init)));
    delete state[button];
    if (!chord) state.held = false;
}))js";

        constexpr const char *kSideButtonReset = "delete window[Symbol.for('mafiahub.sideButtons')];";
    } // namespace

    View::View(int id, Graphics::Renderer *graphicsRenderer, Manager *manager): _id(id), _graphicsRenderer(graphicsRenderer), _manager(manager), _width(0), _height(0), _x(0), _y(0), _z(0) {
        _sdk         = std::make_unique<SDK>();
        _isMouseDown = false;
    }

    View::~View() {
        // CloseBrowser is async: CEF still calls these handlers until OnBeforeClose,
        // after this View and its SDK are gone. Unhook them first.
        if (_cefClient) {
            _cefClient->Detach();
        }
        if (_loadHandler) {
            _loadHandler->SetViewEventCallback(nullptr);
        }
        if (_displayHandler) {
            _displayHandler->SetViewEventCallback(nullptr);
            _displayHandler->SetOnMediaCapture(nullptr);
        }
        if (_lifeSpanHandler) {
            _lifeSpanHandler->SetViewEventCallback(nullptr);
            _lifeSpanHandler->SetOnBeforeBrowseCallback(nullptr);
        }
        if (_permissionHandler) {
            _permissionHandler->SetOnMediaRequest(nullptr);
        }
        if (_manager) {
            _manager->GetMediaAccess().CloseView(_id);
        }

        if (!_browser && _lifeSpanHandler) {
            _browser = _lifeSpanHandler->GetBrowser();
        }
        if (_browser) {
            _browser->GetHost()->CloseBrowser(true);
            _browser = nullptr;
        }
        else if (_group && !_group->Cancel(_id)) {
            _lifeSpanHandler->CloseOnceCreated();
        }

        if (_sdk) {
            _sdk->Shutdown();
        }
    }

    Utils::Result<void, Framework::Error> View::Init(const std::string &url, int width, int height, int offsetX, int offsetY, bool gpuAccelerated) {
        _gpuAccelerated = gpuAccelerated;
        _width          = width;
        _height         = height;
        _x              = offsetX;
        _y              = offsetY;

        // Create CEF handlers
        _renderHandler     = new CEF::RenderHandler();
        _lifeSpanHandler   = new CEF::LifeSpanHandler();
        _loadHandler       = new CEF::LoadHandler();
        _displayHandler    = new CEF::DisplayHandler();
        _permissionHandler = new CEF::PermissionHandler();

        _renderHandler->SetDimensions(width, height);

        // Wire up D3D11 device for shared texture support
        if (_graphicsRenderer && _graphicsRenderer->GetBackendType() == Graphics::RendererBackend::BACKEND_D3D_11) {
            auto *backend = _graphicsRenderer->GetD3D11Backend();
            if (backend) {
                _renderHandler->SetD3D11Device(backend->GetDevice());
            }
        }

        const auto forward = [this](const ViewEventData &data) {
            EmitViewEvent(data);
        };
        _loadHandler->SetViewEventCallback(forward);
        _displayHandler->SetViewEventCallback(forward);
        _lifeSpanHandler->SetViewEventCallback(forward);
        _permissionHandler->SetOnMediaRequest([this](const std::string &origin, uint32_t permissions, const CefRefPtr<CefMediaAccessCallback> &callback) {
            RequestMedia(origin, permissions, callback);
        });
        _displayHandler->SetOnMediaCapture([this](bool microphone, bool camera) {
            _manager->GetMediaAccess().SetCapture(_id, _owner, {microphone, camera});
        });

        // Create CEF client
        _cefClient = new CEF::Client(_renderHandler, _lifeSpanHandler, _loadHandler, _displayHandler, _permissionHandler, _sdk.get());
        _cefClient->SetViewEventCallback(forward);

        if (_group) {
            _url          = url;
            _openIssuedAt = GetTickCount64();
            _group->Open(_id, url, MakeWindowInfo(), _cefClient, MakeBrowserSettings());
            return {};
        }

        // Create the browser synchronously
        _browser = CefBrowserHost::CreateBrowserSync(MakeWindowInfo(), _cefClient, url, MakeBrowserSettings(), nullptr, nullptr);
        if (!_browser) {
            Framework::Logging::GetLogger("Web")->error("Failed to create CEF browser");
            return Framework::Error {"Failed to create CEF browser"};
        }

        return {};
    }

    CefWindowInfo View::MakeWindowInfo() const {
        CefWindowInfo windowInfo;
        windowInfo.SetAsWindowless(nullptr);
        windowInfo.shared_texture_enabled       = _gpuAccelerated;
        windowInfo.external_begin_frame_enabled = true;
        return windowInfo;
    }

    CefBrowserSettings View::MakeBrowserSettings() const {
        CefBrowserSettings browserSettings;
        browserSettings.windowless_frame_rate = kWindowlessFrameRate;
        browserSettings.background_color      = CefColorSetARGB(0, 0, 0, 0);
        return browserSettings;
    }

    void View::CheckBrowserOpened() {
        if (_browser || !_group || _lifeSpanHandler->GetBrowser() || GetTickCount64() - _openIssuedAt < kNavigationStartTimeoutMs || !_group->Cancel(_id)) {
            return;
        }
        Framework::Logging::GetLogger("Web")->warn("View {}: its group did not open '{}' within {} ms, giving it a renderer of its own", _id, _url, kNavigationStartTimeoutMs);
        // AdoptBrowser takes it from the life span handler, like one the group opened
        if (!CefBrowserHost::CreateBrowserSync(MakeWindowInfo(), _cefClient, _url, MakeBrowserSettings(), nullptr, nullptr)) {
            Framework::Logging::GetLogger("Web")->error("View {}: failed to create a CEF browser for '{}', it stays blank", _id, _url);
        }
    }

    void View::AdoptBrowser() {
        if (_browser || !_group || !_lifeSpanHandler->GetBrowser()) {
            return;
        }
        _browser = _lifeSpanHandler->GetBrowser();

        // What was asked of the view while it had no browser
        _browser->GetHost()->WasResized();
        if (_hasFocus) {
            _browser->GetHost()->SetFocus(true);
        }
        if (_navigationStarted) {
            OnDocumentStarted();
        }
    }

    void View::LoadPendingURL() {
        _navigationStarted  = false;
        _navigationIssuedAt = 0;
        _browser->GetMainFrame()->LoadURL(std::exchange(_pendingUrl, {}));
    }

    void View::OnDocumentStarted() {
        // About to be replaced: what was asked for is for the next document
        if (!_pendingUrl.empty()) {
            return;
        }
        // window object exists from main-frame load start; bind before anything talks to the page
        if (_sdk) {
            (void)_sdk->Init(_browser);
        }
        for (const auto &script : std::exchange(_pendingScripts, {})) {
            _browser->GetMainFrame()->ExecuteJavaScript(script, "", 0);
        }
    }

    void View::EvaluateScript(const std::string &script) {
        // CEF holds a script for the first document of a browser it creates, but a browser opened by
        // a group already has one, blank, that the script would be lost in.
        if (_group && (!_browser || !_navigationStarted || !_pendingUrl.empty())) {
            _pendingScripts.push_back(script);
            return;
        }
        if (!_browser || !_browser->GetMainFrame()) {
            return;
        }
        _browser->GetMainFrame()->ExecuteJavaScript(script, "", 0);
    }

    void View::Update() {
        if (!_browser || !_shouldDisplay) {
            return;
        }

        // Nothing else to update for CEF (the message loop is driven by Manager); the lock
        // synchronizes the update tick against a concurrent Render.
        std::scoped_lock lock(_renderMutex);
    }

    void View::RequestBeginFrame() {
        // Animating off screen costs a full-viewport composite and memcpy per tick on the pump
        // thread. Offscreen opts back in: with external begin frame, no begin frame is no paint.
        if (!_browser || (!IsOnScreen() && !_offscreen)) {
            return;
        }
        _browser->GetHost()->SendExternalBeginFrame();
    }

    void View::CheckNavigationStarted() {
        // A navigation the renderer never commits raises nothing at all: no load
        // error, no termination. Retry it rather than leave the view blank.
        if (_browser && _navigationStarted && !_pendingUrl.empty()) {
            LoadPendingURL();
            return;
        }
        if (!_browser || _navigationStarted || _navigationGaveUp) {
            return;
        }
        const auto now = GetTickCount64();
        if (_navigationIssuedAt == 0) {
            _navigationIssuedAt = now;
            return;
        }
        if (now - _navigationIssuedAt < kNavigationStartTimeoutMs) {
            return;
        }

        if (!_pendingUrl.empty()) {
            LoadPendingURL();
            return;
        }

        _navigationIssuedAt = now;
        const auto url      = _browser->GetMainFrame() ? _browser->GetMainFrame()->GetURL().ToString() : std::string();
        if (_navigationReloads >= kMaxNavigationReloads) {
            _navigationGaveUp = true;
            Framework::Logging::GetLogger("Web")->error("View {}: '{}' still has not started loading after {} reloads", _id, url, _navigationReloads);
            return;
        }
        ++_navigationReloads;
        Framework::Logging::GetLogger("Web")->warn("View {}: '{}' did not start loading within {} ms, reloading", _id, url, kNavigationStartTimeoutMs);
        _browser->Reload();
    }

    bool View::IsOnScreen() const {
        if (!_shouldDisplay) {
            return false;
        }
        return _alwaysComposite || !_manager || !_manager->IsCompositingSuppressed();
    }

    void View::SetAudioMuted(bool muted) {
        // Latch only what was applied; the manager reconciles again once the browser exists.
        if (!_browser || _audioMuted == muted) {
            return;
        }
        _audioMuted = muted;
        _browser->GetHost()->SetAudioMuted(muted);
    }

    void View::EmitViewEvent(const ViewEventData &data) {
        if (data.event == ViewEvent::Created) {
            _created = true;
        }

        if (data.event == ViewEvent::LoadingStart && data.isMainFrame) {
            _navigationStarted = true;
            // A new document starts with nothing focused, and the old one never reports its caret leaving,
            // so the blur is raised here: scripts see false before the next document's true.
            _textInputFocused = false;
            if (_formControlFocused) {
                ViewEventData blur;
                blur.event = ViewEvent::InputFocusChange;
                EmitViewEvent(blur);
            }
        }

        if (data.event == ViewEvent::InputFocusChange) {
            _textInputFocused = data.editable;
            // The renderer reports every focus change; scripts hear only form-control transitions.
            if (data.focused == _formControlFocused) {
                return;
            }
            _formControlFocused = data.focused;
        }

        if (data.event == ViewEvent::LoadingStart && data.isMainFrame && _browser) {
            OnDocumentStarted();
        }

        if (_onViewEventCallback) {
            _onViewEventCallback(data);
        }
    }

    void View::RequestMedia(const std::string &origin, uint32_t permissions, const CefRefPtr<CefMediaAccessCallback> &callback) {
        // The screen shows more than the game and its sound more than the server's: neither is ever a page's to capture.
        constexpr uint32_t kDevices = CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE | CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE;
        // A frame off the view's locked origin is somebody else's page; its events are dropped too (cef/client.cpp).
        // Without a lock nothing tells whose page asks.
        const auto &locked = _lifeSpanHandler->GetAllowedOrigin();
        if ((permissions & ~kDevices) != 0 || locked.empty() || CEF::LifeSpanHandler::OriginFromURL(origin) != locked) {
            callback->Cancel();
            return;
        }
        const MediaDevices devices {(permissions & CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE) != 0, (permissions & CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE) != 0};
        _manager->GetMediaAccess().Request(_id, _owner, origin, devices, [callback, permissions](bool allowed) {
            if (allowed) {
                callback->Continue(permissions);
            }
            else {
                callback->Cancel();
            }
        });
    }

    void View::LockToOrigin(const std::string &url) {
        if (!_lifeSpanHandler) {
            return;
        }
        std::string origin = CEF::LifeSpanHandler::OriginFromURL(url);
        if (origin.empty()) {
            // unparsable origin (data:, about:): lock everything out rather than open up
            Framework::Logging::GetLogger("Web")->warn("View {}: cannot derive origin from '{}', locking view down", _id, url);
            origin = "null";
        }

        if (_lifeSpanHandler->GetAllowedOrigin() == origin) {
            return;
        }
        _lifeSpanHandler->SetAllowedOrigin(origin);

        ViewEventData data;
        data.event  = ViewEvent::OriginChange;
        data.origin = std::move(origin);
        data.url    = url;
        EmitViewEvent(data);
    }

    void View::LoadURL(const std::string &url) {
        // A first document already being committed would still start after this one was asked for, and
        // take the scripts meant for it: so it starts first, and CheckNavigationStarted replaces it.
        const bool deferred = _group && !_navigationGaveUp && (!_browser || !_navigationStarted || !_pendingUrl.empty());
        if (deferred) {
            _pendingUrl = url;
        }
        else if (!_browser || !_browser->GetMainFrame()) {
            return;
        }
        if (_lifeSpanHandler && !_lifeSpanHandler->GetAllowedOrigin().empty()) {
            LockToOrigin(url);
        }
        if (!deferred) {
            _browser->GetMainFrame()->LoadURL(url);
        }
    }

    void View::Resize(int width, int height) {
        if (width <= 0 || height <= 0) {
            return;
        }

        // lock so the render thread sees a consistent _width/_height
        std::scoped_lock lock(_renderMutex);
        _width  = width;
        _height = height;
        if (_renderHandler) {
            _renderHandler->SetDimensions(width, height);
        }
        if (_browser) {
            _browser->GetHost()->WasResized();
        }
    }

    // Ctrl/Shift/Alt from the live keyboard state. Mouse messages only carry
    // Ctrl/Shift (there is no MK_ALT), so both input paths read modifiers here
    // uniformly instead of off wParam, otherwise DOM e.altKey never fires.
    static uint32_t CefKeyboardModifiers() {
        uint32_t mods = 0;
        if (GetKeyState(VK_CONTROL) & 0x8000)
            mods |= EVENTFLAG_CONTROL_DOWN;
        if (GetKeyState(VK_SHIFT) & 0x8000)
            mods |= EVENTFLAG_SHIFT_DOWN;
        if (GetKeyState(VK_MENU) & 0x8000)
            mods |= EVENTFLAG_ALT_DOWN;
        return mods;
    }

    // MK_* button state from a mouse message's wParam, as CEF event flags. Blink
    // sustains drags (scrollbar thumb, text selection) off the button flags
    // carried by the move events, so these must reflect the live state.
    static uint32_t CefMouseButtons(WPARAM wParam) {
        uint32_t mods = 0;
        if (wParam & MK_LBUTTON)
            mods |= EVENTFLAG_LEFT_MOUSE_BUTTON;
        if (wParam & MK_MBUTTON)
            mods |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
        if (wParam & MK_RBUTTON)
            mods |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
        return mods;
    }

    // MK_* button state as the DOM MouseEvent.buttons bitmask.
    static int DomMouseButtons(WPARAM wParam) {
        int buttons = 0;
        if (wParam & MK_LBUTTON)
            buttons |= 1;
        if (wParam & MK_RBUTTON)
            buttons |= 2;
        if (wParam & MK_MBUTTON)
            buttons |= 4;
        if (wParam & MK_XBUTTON1)
            buttons |= 8;
        if (wParam & MK_XBUTTON2)
            buttons |= 16;
        return buttons;
    }

    void View::ResetSideButtons() {
        _sideButtonClicks[0] = _sideButtonClicks[1] = 0;
        EvaluateScript(kSideButtonReset);
    }

    void View::ProcessMouseEvent(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!_browser || !_shouldDisplay || !_hasFocus) {
            return;
        }

        auto host = _browser->GetHost();

        // Handle mouse wheel separately. Unlike the client-relative messages below,
        // WM_MOUSEWHEEL reports the cursor in screen coordinates, and packs the
        // button/modifier state into the low word of wParam.
        if (msg == WM_MOUSEWHEEL) {
            POINT pt {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ::ScreenToClient(hWnd, &pt);
            CefMouseEvent cefEvent;
            cefEvent.x         = pt.x - _x;
            cefEvent.y         = pt.y - _y;
            cefEvent.modifiers = CefKeyboardModifiers() | CefMouseButtons(GET_KEYSTATE_WPARAM(wParam));
            int delta          = GET_WHEEL_DELTA_WPARAM(wParam);
            host->SendMouseWheelEvent(cefEvent, 0, delta);
            return;
        }

        CefMouseEvent cefEvent;
        cefEvent.x         = GET_X_LPARAM(lParam) - _x;
        cefEvent.y         = GET_Y_LPARAM(lParam) - _y;
        cefEvent.modifiers = CefKeyboardModifiers() | CefMouseButtons(wParam);

        switch (msg) {
        case WM_MOUSEMOVE: {
            _cursorPos = {cefEvent.x, cefEvent.y};
            host->SendMouseMoveEvent(cefEvent, false);
        } break;
        case WM_LBUTTONDOWN: {
            _isMouseDown = true;
            host->SendMouseClickEvent(cefEvent, MBT_LEFT, false, 1);
        } break;
        case WM_LBUTTONDBLCLK: {
            _isMouseDown = true;
            host->SendMouseClickEvent(cefEvent, MBT_LEFT, false, 2);
        } break;
        case WM_LBUTTONUP: {
            _isMouseDown = false;
            host->SendMouseClickEvent(cefEvent, MBT_LEFT, true, 1);
        } break;
        case WM_RBUTTONDOWN: {
            host->SendMouseClickEvent(cefEvent, MBT_RIGHT, false, 1);
        } break;
        case WM_RBUTTONUP: {
            host->SendMouseClickEvent(cefEvent, MBT_RIGHT, true, 1);
        } break;
        case WM_MBUTTONDOWN: {
            host->SendMouseClickEvent(cefEvent, MBT_MIDDLE, false, 1);
        } break;
        case WM_MBUTTONUP: {
            host->SendMouseClickEvent(cefEvent, MBT_MIDDLE, true, 1);
        } break;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
        case WM_XBUTTONUP: {
            const bool down  = msg != WM_XBUTTONUP;
            const int button = GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? 3 : 4;
            // Like Chromium: no release whose press went elsewhere, and a release repeats its press's click count
            int &pressClicks = _sideButtonClicks[button - 3];
            if (!down && pressClicks == 0) {
                break;
            }
            const int detail    = down ? (msg == WM_XBUTTONDBLCLK ? 2 : 1) : pressClicks;
            pressClicks         = down ? detail : 0;
            const int buttons   = DomMouseButtons(GET_KEYSTATE_WPARAM(wParam));
            const bool ctrlKey  = (cefEvent.modifiers & EVENTFLAG_CONTROL_DOWN) != 0;
            const bool shiftKey = (cefEvent.modifiers & EVENTFLAG_SHIFT_DOWN) != 0;
            const bool altKey   = (cefEvent.modifiers & EVENTFLAG_ALT_DOWN) != 0;
            EvaluateScript(fmt::format("{}({},{},{},{},{},{},{},{},{});", kSideButtonScript, cefEvent.x, cefEvent.y, button, buttons, down, detail, ctrlKey, shiftKey, altKey));
        } break;
        }
    }

    void View::ProcessKeyboardEvent(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!_browser || !_shouldDisplay || !_hasFocus) {
            return;
        }

        CefKeyEvent cefEvent;

        switch (msg) {
        case WM_SYSKEYDOWN: cefEvent.is_system_key = true; [[fallthrough]];
        case WM_KEYDOWN: {
            cefEvent.type             = KEYEVENT_RAWKEYDOWN;
            cefEvent.windows_key_code = static_cast<int>(wParam);
        } break;
        case WM_SYSKEYUP: cefEvent.is_system_key = true; [[fallthrough]];
        case WM_KEYUP: {
            cefEvent.type             = KEYEVENT_KEYUP;
            cefEvent.windows_key_code = static_cast<int>(wParam);
        } break;
        case WM_CHAR: {
            // Enter included: Blink submits a form and breaks a line on the character, not the key down.
            cefEvent.type = KEYEVENT_CHAR;

            // ANSI window: widen the codepage byte to UTF-16 for CEF.
            wchar_t wide = static_cast<wchar_t>(wParam);
            if (!IsWindowUnicode(hWnd)) {
                const HKL layout = GetKeyboardLayout(0);
                UINT codePage    = CP_ACP;
                GetLocaleInfoA(MAKELCID(HIWORD(layout), SORT_DEFAULT), LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, reinterpret_cast<LPSTR>(&codePage), sizeof(codePage));
                wide = 0;
                MultiByteToWideChar(codePage, MB_PRECOMPOSED, reinterpret_cast<const char *>(&wParam), 2, &wide, 1);
            }

            cefEvent.windows_key_code     = wide;
            cefEvent.character            = static_cast<char16_t>(wide);
            cefEvent.unmodified_character = static_cast<char16_t>(wide);
        } break;
        default: return;
        }

        cefEvent.native_key_code = static_cast<int>(lParam);
        cefEvent.modifiers       = CefKeyboardModifiers();

        _browser->GetHost()->SendKeyEvent(cefEvent);
    }

    void View::SetZIndex(int z) {
        _z = z;
    }
} // namespace Framework::GUI
