/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "view_d3d12.h"
#include "gui/cef/render_handler.h"
#include "logging/logger.h"

#include "graphics/backend/d3d12.h"
#include "graphics/backend/d3d12_ui_compositor.h"

#include <algorithm>
#include <imgui.h>
#ifdef FW_IMGUI_DX12
#include <imgui_impl_dx12.h>
#endif

namespace Framework::GUI {
    namespace {
#ifdef FW_IMGUI_DX12
        struct ImageDraw {
            Graphics::D3D12Backend *backend;
            D3D12_GPU_DESCRIPTOR_HANDLE texture;
            float x, y, width, height;
        };

        void DrawPremultipliedImage(const ImDrawList *, const ImDrawCmd *command) {
            // ImGui owns a copy of this data; it never points back into the view.
            const auto &image = *static_cast<const ImageDraw *>(command->UserCallbackData);
            const auto *data  = ImGui::GetDrawData();
            auto *state       = static_cast<ImGui_ImplDX12_RenderState *>(ImGui::GetPlatformIO().Renderer_RenderState);
            const D3D12_RECT scissor {static_cast<LONG>(std::max(0.0f, (command->ClipRect.x - data->DisplayPos.x) * data->FramebufferScale.x)), static_cast<LONG>(std::max(0.0f, (command->ClipRect.y - data->DisplayPos.y) * data->FramebufferScale.y)),
                static_cast<LONG>((command->ClipRect.z - data->DisplayPos.x) * data->FramebufferScale.x), static_cast<LONG>((command->ClipRect.w - data->DisplayPos.y) * data->FramebufferScale.y)};
            if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) {
                return;
            }
            state->CommandList->RSSetScissorRects(1, &scissor);
            const float rect[4] {(image.x - data->DisplayPos.x) * 2 / data->DisplaySize.x - 1, 1 - (image.y - data->DisplayPos.y) * 2 / data->DisplaySize.y, image.width * 2 / data->DisplaySize.x, -image.height * 2 / data->DisplaySize.y};
            const auto format    = Graphics::D3D12UICompositor::RenderFormat(image.backend->GetUIOutput(), image.backend->GetCurrentBackBuffer()->GetDesc().Format);
            const HRESULT result = image.backend->GetPremultipliedImage().Draw(state->Device, state->CommandList, format, image.texture, rect);
            if (FAILED(result)) {
                Framework::Logging::GetLogger("Web")->error("DX12 premultiplied image pipeline failed: {:#x}", static_cast<unsigned>(result));
            }
        }
#endif
    } // namespace

    ViewD3D12::ViewD3D12(int id, Graphics::Renderer *graphicsRenderer, Manager *manager): View(id, graphicsRenderer, manager) {}

    ViewD3D12::~ViewD3D12() {
        if (auto *renderHandler = GetRenderHandler()) {
            renderHandler->SetAcceleratedPaintCallback(nullptr);
        }
        if (_picture) {
            ViewTextureD3D12::Release(std::move(_picture));
        }
        if (_sharedCopy) {
            SharedCopyD3D12::Release(std::move(_sharedCopy));
        }
    }

    Utils::Result<void, Framework::Error> ViewD3D12::Init(const std::string &url, int width, int height, int offsetX, int offsetY, bool gpuAccelerated) {
        auto &backend = *_graphicsRenderer->GetD3D12Backend();
        _picture      = std::make_unique<ViewTextureD3D12>(backend);
        if (gpuAccelerated) {
            _sharedCopy = SharedCopyD3D12::Create(backend);
            if (!_sharedCopy) {
                Framework::Logging::GetLogger("Web")->warn("ViewD3D12: shared texture copy unavailable, falling back to CPU path");
                gpuAccelerated = false;
            }
        }

        if (auto result = View::Init(url, width, height, offsetX, offsetY, gpuAccelerated); !result) {
            return result;
        }

        if (gpuAccelerated) {
            GetRenderHandler()->SetAcceleratedPaintCallback([this](CefRenderHandler::PaintElementType type, HANDLE handle) {
                _sharedCopy->Paint(handle, type == PET_POPUP, GetRenderHandler()->GetPopupGeneration());
            });
        }
        return {};
    }

    void ViewD3D12::RequestBeginFrame() {
        if (!_sharedCopy || !_sharedCopy->IsBehind()) {
            View::RequestBeginFrame();
        }
    }

    void ViewD3D12::Update() {
        View::Update();
        if (!_sharedCopy) {
            return;
        }
        CefRect popup;
        const bool popupOpen = GetRenderHandler()->GetPopupRect(popup);
        const POINT popupAt {popup.x, popup.y};
        _sharedCopy->Update(popupOpen ? &popupAt : nullptr, GetRenderHandler()->GetPopupGeneration());

        for (const auto element : {PET_VIEW, PET_POPUP}) {
            if (_browser && _sharedCopy->NeedsPaint(element == PET_POPUP)) {
                _browser->GetHost()->Invalidate(element);
            }
        }
    }

    bool ViewD3D12::IsUnused() {
        return _picture->IsUnused() && (!_sharedCopy || _sharedCopy->IsUnused());
    }

    void ViewD3D12::Render() {
        // An offscreen view keeps its texture current for whoever samples it; SubmitImGuiDraw still skips the blit.
        if (!_browser || (!IsOnScreen() && !_offscreen)) {
            return;
        }

        std::scoped_lock lock(_renderMutex);

        // Begin() handed out no frame: the list is closed, so record nothing and keep the dirty flag for the next one.
        if (!_graphicsRenderer->GetD3D12Backend()->GetCurrentBackBuffer()) {
            return;
        }

        auto *renderHandler = GetRenderHandler();
        if (!renderHandler) {
            return;
        }

        // held for the whole read; OnPaint reallocates the buffer on resize
        const auto pixelLock = renderHandler->LockPixels();

        // Either way a paint of another size than the view's is the old layout: the old picture stays up until one matches.
        const auto width  = static_cast<UINT>(_width);
        const auto height = static_cast<UINT>(_height);

        // Chromium without GPU compositing (a blocklisted driver, a GPU process that
        // cannot start) paints through OnPaint even with shared textures enabled
        const auto &pixels = renderHandler->GetPixelData();
        if (_gpuAccelerated && (pixels.empty() || !renderHandler->IsPixelDataDirty())) {
            const auto frame = _sharedCopy->Acquire(!_picture->Is(width, height));
            if (frame.texture && frame.width == width && frame.height == height) {
                _picture->Copy(frame);
            }
            return;
        }

        if ((renderHandler->IsPixelDataDirty() || !_picture->Is(width, height)) && renderHandler->GetPixelWidth() == _width && renderHandler->GetPixelHeight() == _height && pixels.size() >= static_cast<size_t>(_width) * _height * 4) {
            if (_picture->Upload(pixels.data(), width, height)) {
                renderHandler->ClearPixelDataDirty();
            }
        }
    }

    void ViewD3D12::SubmitImGuiDraw() {
        std::scoped_lock lock(_renderMutex);

        _picture->OnImGuiFrame();
        if (!IsOnScreen() || !_picture->Get()) {
            return;
        }

        // Keep the web draw in the background list's ordering, then restore
        // ImGui's straight-alpha pipeline for the following widgets.
#ifdef FW_IMGUI_DX12
        auto *drawList = ImGui::GetBackgroundDrawList();
        ImageDraw image {_graphicsRenderer->GetD3D12Backend(), _picture->GetHandle(), static_cast<float>(_x), static_cast<float>(_y), static_cast<float>(_width), static_cast<float>(_height)};
        drawList->AddCallback(DrawPremultipliedImage, &image, sizeof(image));
        drawList->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState);
#endif
    }
} // namespace Framework::GUI
