/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/safe_win32.h>

#include <array>
#include <d3d12.h>
#include <memory>
#include <vector>
#include <wrl/client.h>

#include "graphics/renderer.h"
#include "gui/backend/shared_copy_d3d12.h"
#include "gui/backend/view_texture_d3d12.h"
#include "gui/view.h"

namespace Framework::GUI {
    // D3D12 view. CPU path: uploads CEF's OnPaint buffer to the picture on the render
    // thread. GPU path: copies CEF's shared texture out on the pump thread, then
    // into the picture on the render thread. Either way it is blitted via the
    // ImGui background draw list.
    class ViewD3D12 final: public View {
      private:
        std::unique_ptr<ViewTextureD3D12> _picture;
        // GPU path, null on a view that is not accelerated
        std::unique_ptr<SharedCopyD3D12> _sharedCopy;

      public:
        ViewD3D12(int id, Graphics::Renderer *graphicsRenderer, Manager *manager);
        ~ViewD3D12() override;

        [[nodiscard]] Utils::Result<void, Framework::Error> Init(const std::string &url, int width, int height, int offsetX, int offsetY, bool gpuAccelerated = false) override;

        void RequestBeginFrame() override;
        void Update() override;
        [[nodiscard]] bool IsUnused() override;
        void Render() override;
        void SubmitImGuiDraw() override;

        // The view's ID3D12Resource, null until it holds a full frame of the view's size. Render thread: after Manager::Render on the
        // backend's list it is in PIXEL_SHADER_RESOURCE, and a reader that copies out of it transitions it back.
        [[nodiscard]] void *GetNativeTexture() const override {
            return _picture->Is(static_cast<UINT>(_width), static_cast<UINT>(_height)) ? _picture->Get() : nullptr;
        }
    };
} // namespace Framework::GUI
