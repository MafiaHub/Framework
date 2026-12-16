/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "gui/backend/shared_copy_d3d12.h"

#include <array>
#include <cstdint>
#include <optional>

namespace Framework::GUI {
    // The picture a D3D12 view is drawn from: a texture with its SRV slot, and the upload buffers of a view that paints
    // in memory. A new size gets a texture and slot of its own, filled on the list that makes it, so the old picture is
    // drawn until then and nothing waits for the GPU. Free of CEF, like the shared copy. The view locks it.
    class ViewTextureD3D12 final {
      private:
        // The texture is in PIXEL_SHADER_RESOURCE between uses
        struct Picture {
            Microsoft::WRL::ComPtr<ID3D12Resource> texture;
            int srvSlot = -1;
            UINT width  = 0;
            UINT height = 0;
        };

        // Free to write once the frame that read it has run, i.e. the backend's frame fence reached readFence.
        struct UploadBuffer {
            Microsoft::WRL::ComPtr<ID3D12Resource> resource;
            uint8_t *mapped  = nullptr;
            UINT64 size      = 0;
            UINT64 readFence = 0;
        };

        Graphics::D3D12Backend &_backend;
        Picture _current;

        // What the last resize replaced. ImGui's last frame still draws it, on every present until the next one is
        // built; _replacedFence is the last list that could, 0 until then.
        Picture _replaced;
        UINT64 _replacedFence = 0;

        // Created on first use: a GPU that keeps up needs one or two, a view painting through shared textures none
        std::array<UploadBuffer, 3> _uploadBuffers;

        AllocationRetry _retry;
        std::optional<UINT64> _lastUse;

        // False, with the old picture kept, while there is no texture of this size to be had.
        bool EnsureSize(UINT width, UINT height);
        void Record(const D3D12_TEXTURE_COPY_LOCATION &source);
        void Free(Picture &picture);

      public:
        explicit ViewTextureD3D12(Graphics::D3D12Backend &backend): _backend(backend) {}
        ~ViewTextureD3D12();

        // Frees a picture the GPU is done with. Otherwise (a shutdown) waits for it, bounded, and leaks the picture when
        // that does not help: freeing what the GPU reads removes the device.
        static void Release(std::unique_ptr<ViewTextureD3D12> picture);

        // Render thread, between the backend's Begin and End: records the frame or the pixels as the new picture. False
        // when memory, SRV slots or upload buffers are not free yet; the old picture stays, and the caller tries again
        // on a later frame.
        bool Copy(const SharedCopyD3D12::Frame &frame);
        bool Upload(const uint8_t *pixels, UINT width, UINT height);

        // While an ImGui frame is built, before the view draws into it: from here on no new draw uses a replaced picture.
        void OnImGuiFrame();

        // Once no ImGui frame draws the view anymore: whether every list submitted before the first call has run.
        [[nodiscard]] bool IsUnused();

        [[nodiscard]] bool Is(UINT width, UINT height) const {
            return _current.texture && _current.width == width && _current.height == height;
        }
        [[nodiscard]] ID3D12Resource *Get() const {
            return _current.texture.Get();
        }
        [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GetHandle() const;
    };
} // namespace Framework::GUI
